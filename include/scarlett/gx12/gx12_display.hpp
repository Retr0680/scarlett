#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/vram_budget.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.hpp>
#include <atomic>
#include <memory>
#include <vector>

namespace scarlett::gx12 {

using D3D12XBOX_FRAME_PIPELINE_TOKEN = uint64_t;
constexpr D3D12XBOX_FRAME_PIPELINE_TOKEN kFrameTokenNull = 0ULL;

enum D3D12XBOX_FRAME_INTERVAL_FLAGS : uint32_t {
    D3D12XBOX_FRAME_INTERVAL_FLAG_NONE            = 0,
    D3D12XBOX_FRAME_INTERVAL_FLAG_VARIABLE_TIMING = 1 << 0
};

enum D3D12XBOX_WAIT_FRAME_EVENT_FLAGS : uint32_t {
    D3D12XBOX_WAIT_FRAME_EVENT_FLAG_NONE = 0
};

struct D3D12XBOX_PRESENT_PLANE_PARAMETERS {
    D3D12XBOX_FRAME_PIPELINE_TOKEN Token;
    uint32_t                       ResourceCount;
    uint32_t                       ReservedPad;
    ID3D12Resource* const*         ppResources;
    const RECT*                    pSourceRect;
    const RECT*                    pDestRect;
    uint32_t                       ColorSpace;
    uint32_t                       Flags;
};
static_assert(sizeof(D3D12XBOX_PRESENT_PLANE_PARAMETERS) == 0x30,
              "D3D12XBOX_PRESENT_PLANE_PARAMETERS ABI layout mismatch");

struct D3D12XBOX_PRESENT_PARAMETERS {
    uint32_t          Flags;
    uint32_t          ImmediateThresholdPercent;
    void*             pCustomPresentTarget;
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
        uint32_t width  = 1280,
        uint32_t height = 720);

    HRESULT SetFrameIntervalX(
        ID3D12Resource* const* ppResources,
        uint32_t NumResources,
        uint32_t FrameIntervalMicroSeconds,
        uint32_t Flags);

    HRESULT ScheduleFrameEventX(
        uint32_t Type,
        uint64_t MicrosecondsOffset,
        HANDLE hEventToSignal,
        uint32_t Flags);

    HRESULT WaitFrameEventX(
        uint32_t Type,
        uint32_t TimeoutInMs,
        const void* pReserved,
        uint32_t Flags,
        D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken);

    HRESULT PresentX(
        uint32_t PlaneCount,
        const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParameters,
        const D3D12XBOX_PRESENT_PARAMETERS* pPresentParameters);

    void PumpHostWindowMessages();

    [[nodiscard]] bool IsWindowOpen() const noexcept { return !quit_requested_.load(std::memory_order_relaxed); }
    [[nodiscard]] VramBudgetManager* VramBudget() noexcept { return vk_vram_budget_.get(); }
    [[nodiscard]] VkDevice Device() const noexcept { return vk_device_; }
    [[nodiscard]] VkShaderModule CreateShaderModuleFromSpirv(const std::vector<uint32_t>& spirv_words) const;
    [[nodiscard]] bool DispatchWave64ComputeShader(
        VkShaderModule compute_module,
        const char* entry_point,
        const std::vector<uint32_t>& sgpr_init,
        std::vector<uint32_t>& vgpr_inout) const;

private:
    bool InitVulkanBackend(uint32_t width, uint32_t height);
    void ShutdownVulkanBackend();

    static constexpr uint32_t kSwapChainBufferCount = 3;

    SDL_Window*                         sdl_window_               = nullptr;
    bool                                sdl_initialized_          = false;
    std::atomic<bool>                   quit_requested_{false};

    VkInstance                          vk_instance_              = VK_NULL_HANDLE;
    VkSurfaceKHR                        vk_surface_               = VK_NULL_HANDLE;
    VkPhysicalDevice                    vk_physical_device_       = VK_NULL_HANDLE;
    VkDevice                            vk_device_                = VK_NULL_HANDLE;
    VkQueue                             vk_graphics_queue_        = VK_NULL_HANDLE;
    uint32_t                            vk_graphics_family_       = 0;
    VkSwapchainKHR                      vk_swapchain_             = VK_NULL_HANDLE;
    VkFormat                            vk_swapchain_format_      = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D                          vk_swapchain_extent_      {1280, 720};
    std::vector<VkImage>                vk_swapchain_images_;
    VkCommandPool                       vk_cmd_pool_              = VK_NULL_HANDLE;
    std::vector<VkCommandBuffer>        vk_cmd_buffers_;
    VkSemaphore                         vk_image_available_sem_   = VK_NULL_HANDLE;
    VkSemaphore                         vk_render_finished_sem_   = VK_NULL_HANDLE;
    VkFence                             vk_in_flight_fence_       = VK_NULL_HANDLE;
    std::unique_ptr<VramBudgetManager>  vk_vram_budget_;

    ID3D12Device10*                     device_                   = nullptr;
    ID3D12CommandQueue*                 direct_queue_             = nullptr;
    ComPtr<IDXGISwapChain4>             swap_chain_;
    HANDLE                              frame_latency_waitable_   = nullptr;
    ComPtr<ID3D12Resource>              back_buffers_[kSwapChainBufferCount];
    ComPtr<ID3D12CommandAllocator>      present_allocators_[kSwapChainBufferCount];
    ComPtr<ID3D12GraphicsCommandList6>  present_cmd_list_;

    std::atomic<uint64_t>               frame_counter_{1};
    uint32_t                            target_interval_us_       = 16667;
    LARGE_INTEGER                       qpc_freq_{};
    LARGE_INTEGER                       last_frame_qpc_{};
};

} // namespace scarlett::gx12

