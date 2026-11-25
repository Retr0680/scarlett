#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <atomic>

namespace scarlett::gx12 {

using D3D12XBOX_FRAME_PIPELINE_TOKEN = uint64_t;
constexpr D3D12XBOX_FRAME_PIPELINE_TOKEN kFrameTokenNull = 0ULL;

enum D3D12XBOX_FRAME_INTERVAL_FLAGS : uint32_t {
    D3D12XBOX_FRAME_INTERVAL_FLAG_NONE            = 0,
    D3D12XBOX_FRAME_INTERVAL_FLAG_VARIABLE_TIMING = 1 << 0 // VRR / FreeSync 40-120Hz
};

enum D3D12XBOX_WAIT_FRAME_EVENT_FLAGS : uint32_t {
    D3D12XBOX_WAIT_FRAME_EVENT_FLAG_NONE = 0
};

// Clean-room ABI layout of D3D12XBOX_PRESENT_PLANE_PARAMETERS
struct D3D12XBOX_PRESENT_PLANE_PARAMETERS {
    D3D12XBOX_FRAME_PIPELINE_TOKEN Token;             // +0x00: Token obtained from WaitFrameEventX
    uint32_t                       ResourceCount;     // +0x08: Usually 1 (or 2 for dynamic resolution)
    uint32_t                       ReservedPad;       // +0x0C
    ID3D12Resource* const*         ppResources;       // +0x10: Guest Backbuffer ID3D12Resource* array
    const RECT*                    pSourceRect;       // +0x18: Optional dynamic resolution scaling rect
    const RECT*                    pDestRect;         // +0x20: Optional output display rect
    uint32_t                       ColorSpace;        // +0x28: DXGI_COLOR_SPACE_TYPE (RGB_FULL_G2084_NONE_P2020 for HDR10)
    uint32_t                       Flags;             // +0x2C
};
static_assert(sizeof(D3D12XBOX_PRESENT_PLANE_PARAMETERS) == 0x30,
              "D3D12XBOX_PRESENT_PLANE_PARAMETERS ABI layout mismatch");

// Clean-room ABI layout of D3D12XBOX_PRESENT_PARAMETERS
struct D3D12XBOX_PRESENT_PARAMETERS {
    uint32_t          Flags;                 // +0x00
    uint32_t          ImmediateThresholdPercent; // +0x04
    void*            pCustomPresentTarget;  // +0x08
};
static_assert(sizeof(D3D12XBOX_PRESENT_PARAMETERS) == 0x10,
              "D3D12XBOX_PRESENT_PARAMETERS ABI layout mismatch");

class ScarlettDisplayEngine {
public:
    ScarlettDisplayEngine() = default;
    ~ScarlettDisplayEngine();

    HRESULT Initialize(
        IDXGIFactory7* factory,
        ID3D12Device10* device,
        ID3D12CommandQueue* direct_queue,
        uint32_t width  = 3840,
        uint32_t height = 2160);

    // Emulates ID3D12Device::SetFrameIntervalX
    HRESULT SetFrameIntervalX(
        ID3D12Resource* const* ppResources,
        uint32_t NumResources,
        uint32_t FrameIntervalMicroSeconds, // e.g., 16667 us (60 FPS) or 8333 us (120 FPS)
        uint32_t Flags);

    // Emulates ID3D12Device::ScheduleFrameEventX
    HRESULT ScheduleFrameEventX(
        uint32_t Type,
        uint64_t MicrosecondsOffset,
        HANDLE hEventToSignal,
        uint32_t Flags);

    // Emulates ID3D12Device::WaitFrameEventX (Blocks until VBlank/SwapChain Latency Object is ready)
    HRESULT WaitFrameEventX(
        uint32_t Type,
        uint32_t TimeoutInMs,
        const void* pReserved,
        uint32_t Flags,
        D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken);

    // Emulates ID3D12CommandQueue::PresentX
    HRESULT PresentX(
        uint32_t PlaneCount,
        const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParameters,
        const D3D12XBOX_PRESENT_PARAMETERS* pPresentParameters);

    // Pumps host Win32 window messages so the OS never marks the window "Not Responding"
    void PumpHostWindowMessages();

private:
    static constexpr uint32_t kSwapChainBufferCount = 3;

    HWND                                hwnd_                     = nullptr;
    ID3D12Device10*                     device_                   = nullptr;
    ID3D12CommandQueue*                 direct_queue_             = nullptr;
    ComPtr<IDXGISwapChain4>             swap_chain_;
    HANDLE                              frame_latency_waitable_   = nullptr;
    ComPtr<ID3D12Resource>              back_buffers_[kSwapChainBufferCount];
    ComPtr<ID3D12CommandAllocator>      present_allocators_[kSwapChainBufferCount];
    ComPtr<ID3D12GraphicsCommandList6>  present_cmd_list_;

    std::atomic<uint64_t>               frame_counter_{1};
    uint32_t                            target_interval_us_       = 16667; // Default 60 Hz
    LARGE_INTEGER                       qpc_freq_{};
    LARGE_INTEGER                       last_frame_qpc_{};
};

}