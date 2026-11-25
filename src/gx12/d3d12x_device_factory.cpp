#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/gx12/gx12_queue.hpp"
#include <cstdio>

namespace scarlett::gx12 {

static HRESULT __stdcall Dev_CreateCommandQueue(
    XboxDeviceImpl* This, const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID /*riid*/, void** ppCommandQueue) {
    return CreateCommandQueueXbox(This->gx12_ctx->GetHostDevice(), pDesc, This->display_eng, ppCommandQueue);
}

static const ID3D12DeviceXboxVtbl kDeviceVtbl = {
    &Dev_QueryInterface,
    &Dev_AddRef,
    &Dev_Release,
    nullptr, nullptr, nullptr, nullptr, // ID3D12Object placeholders
    nullptr, // GetNodeCount
    &Dev_CreateCommandQueue,
    nullptr, // CreateCommandAllocator
    nullptr, // CreateGraphicsPipelineState
    nullptr, // CreateComputePipelineState
    nullptr, // CreateCommandList
    nullptr, // CheckFeatureSupport
    nullptr, // CreateDescriptorHeap
    nullptr, // GetDescriptorHandleIncrementSize
    nullptr, // CreateRootSignature
    nullptr, // CreateConstantBufferView
    &Dev_CreateShaderResourceView,
    nullptr, // CreateUnorderedAccessView
    nullptr, // CreateRenderTargetView
    nullptr, // CreateDepthStencilView
    nullptr, // CreateSampler
    nullptr, // CopyDescriptors
    nullptr, // CopyDescriptorsSimple
    nullptr, // GetResourceAllocationInfo
    nullptr, // GetCustomHeapProperties
    nullptr, // CreateCommittedResource
    nullptr, // CreateHeap
    nullptr, // CreatePlacedResource
    &Dev_CreatePlacementResourceX,
    &Dev_SetFrameIntervalX,
    &Dev_ScheduleFrameEventX,
    &Dev_WaitFrameEventX
};

HRESULT __stdcall HLE_D3D12XboxCreateDevice(
    IUnknown* pAdapter,
    const D3D12XBOX_CREATE_DEVICE_PARAMETERS* pCreateParams,
    REFIID /*riid*/,
    void** ppDevice) {
    
    if (!ppDevice) return E_POINTER;

    auto* impl         = new XboxDeviceImpl();
    impl->vtbl         = &kDeviceVtbl;
    impl->gx12_ctx     = new Gx12Context();
    impl->display_eng  = new ScarlettDisplayEngine();
    impl->desc_mat     = new Rdna2DescriptorMaterializer(impl->gx12_ctx);

    // Initialize host graphics device and low-latency swapchain
    HRESULT hr = impl->gx12_ctx->Initialize(0x0000020000000000ULL, pCreateParams);
    if (FAILED(hr)) {
        delete impl;
        return hr;
    }

    // Connect display engine for direct swapchain presentation on the graphics queue
    impl->display_eng->Initialize(
        nullptr, // DXGI factory initialized inside gx12_ctx
        impl->gx12_ctx->GetHostDevice(),
        nullptr  // Direct Queue initialized dynamically
    );

    *ppDevice = impl;
    std::fprintf(stdout, "[D3D12.X] Successfully created monolithic Xbox Device wrapper.\n");
    return S_OK;
}

}