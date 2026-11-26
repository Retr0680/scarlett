#include "scarlett/gx12/gx12_display.hpp"
#include <cstdio>
#include <memory>
#include <utility>

namespace scarlett::gx12 {

static LRESULT SCARLETT_MS_ABI ScarlettHostWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (msg == WM_DESTROY) {
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

ScarlettDisplayEngine::~ScarlettDisplayEngine() {
    if (frame_latency_waitable_) {
        CloseHandle(frame_latency_waitable_);
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
    }
}

HRESULT ScarlettDisplayEngine::Initialize(
    IDXGIFactory7* factory,
    ID3D12Device10* device,
    ID3D12CommandQueue* direct_queue,
    uint32_t width,
    uint32_t height) {

    device_       = device;
    direct_queue_ = direct_queue;
    QueryPerformanceFrequency(&qpc_freq_);
    QueryPerformanceCounter(&last_frame_qpc_);

    // 1. Create Host Window (using 2-byte UTF-16 u"..." literals)
    WNDCLASSEXW wc{};
    wc.cbSize        = sizeof(WNDCLASSEXW);
    wc.style         = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc   = &ScarlettHostWndProc;
    wc.hInstance     = GetModuleHandleW(nullptr);
    wc.hCursor       = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = u"ScarlettHleViewportClass";
    RegisterClassExW(&wc);

    RECT wr{0, 0, static_cast<LONG>(width), static_cast<LONG>(height)};
    AdjustWindowRect(&wr, WS_OVERLAPPEDWINDOW, FALSE);

    hwnd_ = CreateWindowExW(
        0,
        wc.lpszClassName,
        u"ScarlettHLE - Xbox Series X (Anaconda) Compatibility Runtime",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        CW_USEDEFAULT, CW_USEDEFAULT,
        wr.right - wr.left, wr.bottom - wr.top,
        nullptr, nullptr, wc.hInstance, nullptr);

    // If running in headless/unit-test mode without an active DXGI factory or D3D12 device, succeed cleanly
    if (!factory || !device_ || !direct_queue_) {
        std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u Headless Frame-Token Pacer.\n", width, height);
        return S_OK;
    }

    // 2. Create Low-Latency Flip-Model SwapChain with Waitable Frame Latency Object & VRR Tearing
    DXGI_SWAP_CHAIN_DESC1 sc_desc{};
    sc_desc.Width       = width;
    sc_desc.Height      = height;
    sc_desc.Format      = DXGI_FORMAT_R10G10B10A2_UNORM;
    sc_desc.Stereo      = FALSE;
    sc_desc.SampleDesc  = {1, 0};
    sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sc_desc.BufferCount = kSwapChainBufferCount;
    sc_desc.Scaling     = DXGI_SCALING_STRETCH;
    sc_desc.SwapEffect  = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sc_desc.AlphaMode   = DXGI_ALPHA_MODE_IGNORE;
    sc_desc.Flags       = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT |
                          DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;

    ComPtr<IDXGISwapChain1> sc1;
    HRESULT hr = factory->CreateSwapChainForHwnd(
        direct_queue_, hwnd_, &sc_desc, nullptr, nullptr, sc1.GetAddressOf());
    if (FAILED(hr)) return hr;

    factory->MakeWindowAssociation(hwnd_, DXGI_MWA_NO_ALT_ENTER);

    // Use std::addressof to bypass ComPtr::operator& returning IDXGISwapChain4**
    hr = sc1.As(std::addressof(swap_chain_));
    if (FAILED(hr) || !swap_chain_) return hr;

    swap_chain_->SetMaximumFrameLatency(2);
    frame_latency_waitable_ = swap_chain_->GetFrameLatencyWaitableObject();

    // 3. Acquire Backbuffers & Command Allocators for PresentX Blit/Copy
    for (uint32_t i = 0; i < kSwapChainBufferCount; ++i) {
        hr = swap_chain_->GetBuffer(i, IID_PPV_ARGS(&back_buffers_[i]));
        if (FAILED(hr)) return hr;
        hr = device_->CreateCommandAllocator(
            D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&present_allocators_[i]));
        if (FAILED(hr)) return hr;
    }

    hr = device_->CreateCommandList(
        0, D3D12_COMMAND_LIST_TYPE_DIRECT, present_allocators_[0].Get(),
        nullptr, IID_PPV_ARGS(&present_cmd_list_));
    if (SUCCEEDED(hr) && present_cmd_list_) {
        present_cmd_list_->Close();
    }

    std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u HDR10/Flip SwapChain + Frame-Token Pacer.\n",
                 width, height);
    return hr;
}

HRESULT ScarlettDisplayEngine::SetFrameIntervalX(
    ID3D12Resource* const* /*ppResources*/,
    uint32_t /*NumResources*/,
    uint32_t FrameIntervalMicroSeconds,
    uint32_t /*Flags*/) {
    target_interval_us_ = (FrameIntervalMicroSeconds > 0) ? FrameIntervalMicroSeconds : 16667;
    std::fprintf(stdout, "[GX12_DISPLAY] SetFrameIntervalX -> %u us (~%.1f Hz)\n",
                 target_interval_us_, 1'000'000.0 / target_interval_us_);
    return S_OK;
}

HRESULT ScarlettDisplayEngine::ScheduleFrameEventX(
    uint32_t /*Type*/,
    uint64_t /*MicrosecondsOffset*/,
    HANDLE hEventToSignal,
    uint32_t /*Flags*/) {
    if (hEventToSignal) {
        SetEvent(hEventToSignal);
    }
    return S_OK;
}

HRESULT ScarlettDisplayEngine::WaitFrameEventX(
    uint32_t /*Type*/,
    uint32_t TimeoutInMs,
    const void* /*pReserved*/,
    uint32_t /*Flags*/,
    D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken) {
    if (!pFramePipelineToken) return E_INVALIDARG;

    PumpHostWindowMessages();

    if (frame_latency_waitable_) {
        WaitForSingleObjectEx(frame_latency_waitable_, TimeoutInMs ? TimeoutInMs : 16, TRUE);
    }

    const uint64_t frame_id = frame_counter_.fetch_add(1, std::memory_order_relaxed);
    *pFramePipelineToken = (frame_id << 16) | 0x0001ULL;
    return S_OK;
}

HRESULT ScarlettDisplayEngine::PresentX(
    uint32_t PlaneCount,
    const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParameters,
    const D3D12XBOX_PRESENT_PARAMETERS* /*pPresentParameters*/) {

    if (!swap_chain_) return S_OK;

    const uint32_t bb_idx   = swap_chain_->GetCurrentBackBufferIndex();
    ID3D12Resource* host_bb = back_buffers_[bb_idx].Get();

    if (PlaneCount > 0 && pPlaneParameters && pPlaneParameters[0].ResourceCount > 0 &&
        pPlaneParameters[0].ppResources && pPlaneParameters[0].ppResources[0] &&
        host_bb && present_allocators_[bb_idx] && present_cmd_list_ && direct_queue_) {

        ID3D12Resource* guest_bb = pPlaneParameters[0].ppResources[0];
        present_allocators_[bb_idx]->Reset();
        present_cmd_list_->Reset(present_allocators_[bb_idx].Get(), nullptr);

        D3D12_RESOURCE_BARRIER pre_barriers[2]{};
        pre_barriers[0].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        pre_barriers[0].Transition.pResource   = guest_bb;
        pre_barriers[0].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        pre_barriers[0].Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        pre_barriers[0].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;

        pre_barriers[1].Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        pre_barriers[1].Transition.pResource   = host_bb;
        pre_barriers[1].Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
        pre_barriers[1].Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
        pre_barriers[1].Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_DEST;

        present_cmd_list_->ResourceBarrier(2, pre_barriers);
        present_cmd_list_->CopyResource(host_bb, guest_bb);

        D3D12_RESOURCE_BARRIER post_barriers[2] = { pre_barriers[0], pre_barriers[1] };
        std::swap(post_barriers[0].Transition.StateBefore, post_barriers[0].Transition.StateAfter);
        std::swap(post_barriers[1].Transition.StateBefore, post_barriers[1].Transition.StateAfter);
        present_cmd_list_->ResourceBarrier(2, post_barriers);

        present_cmd_list_->Close();
        ID3D12CommandList* lists[] = { present_cmd_list_.Get() };
        direct_queue_->ExecuteCommandLists(1, lists);
    }

    DXGI_PRESENT_PARAMETERS dxgi_params{};
    return swap_chain_->Present1(0, DXGI_PRESENT_ALLOW_TEARING, &dxgi_params);
}

void ScarlettDisplayEngine::PumpHostWindowMessages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}

}