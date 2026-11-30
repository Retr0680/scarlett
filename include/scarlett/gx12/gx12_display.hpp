#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/vram_budget.hpp"
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <vulkan/vulkan.hpp>
#include <atomic>
#include <memory>
#include <vector>
#include <span>
#include <unordered_map>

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

struct BindlessBufferResource {
    VkBuffer       buffer     = VK_NULL_HANDLE;
    VkDeviceMemory memory     = VK_NULL_HANDLE;
    VkDeviceSize   byte_size  = 0;
};

struct GuestVulkanBuffer {
    VkBuffer       buffer      = VK_NULL_HANDLE;
    VkDeviceMemory memory      = VK_NULL_HANDLE;
    void*          mapped_ptr  = nullptr;
    VkDeviceSize   capacity    = 0;
    size_t         guest_bytes = 0;
};

struct GuestVulkanTexture2D {
    VkImage            image      = VK_NULL_HANDLE;
    VkDeviceMemory     memory     = VK_NULL_HANDLE;
    VkImageView        view       = VK_NULL_HANDLE;
    uint32_t           width      = 0;
    uint32_t           height     = 0;
    uint32_t           mip_levels = 1;
    VkFormat           format     = VK_FORMAT_R8G8B8A8_UNORM;
    VkImageAspectFlags aspect     = VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageLayout      layout     = VK_IMAGE_LAYOUT_UNDEFINED;
    bool               initialized = false;
};

struct GuestVulkanSampler {
    VkSampler sampler   = VK_NULL_HANDLE;
    uint32_t  filter    = 0;
    uint32_t  address_u = 3;
    uint32_t  address_v = 3;
};

struct BindlessTextureResource {
    VkImage        image      = VK_NULL_HANDLE;
    VkDeviceMemory memory     = VK_NULL_HANDLE;
    VkImageView    view       = VK_NULL_HANDLE;
    uint32_t       width      = 0;
    uint32_t       height     = 0;
    VkFormat       format     = VK_FORMAT_R8G8B8A8_UNORM;
    size_t         vram_bytes = 0;
};

struct CachedGraphicsPipeline {
    VkShaderModule vs_module = VK_NULL_HANDLE;
    VkShaderModule ps_module = VK_NULL_HANDLE;
    VkPipeline     pipeline  = VK_NULL_HANDLE;
};

struct CachedComputePipeline {
    VkShaderModule shader_module = VK_NULL_HANDLE;
    VkPipeline     pipeline      = VK_NULL_HANDLE;
};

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

    HRESULT InitializeOffscreenVulkan(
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

    [[nodiscard]] bool RegisterBindlessBuffer(
        uint32_t slot,
        const void* data,
        size_t byte_size);

    [[nodiscard]] bool RegisterGuestVmemBuffer(
        uint64_t guest_va,
        const void* data,
        size_t byte_size);

    [[nodiscard]] bool ReadbackGuestVmemBuffer(
        uint64_t guest_va,
        void* dst_data,
        size_t byte_size);

    [[nodiscard]] bool ReadbackOffscreenColorPixel(
        uint32_t x,
        uint32_t y,
        uint8_t out_rgba[4]) const;

    [[nodiscard]] bool ReadbackRenderTargetPixel(
        uint64_t rtv_va,
        uint32_t x,
        uint32_t y,
        uint8_t out_rgba[4]) const;

    [[nodiscard]] bool RegisterGuestTexture2D(
        uint64_t guest_va,
        uint32_t width,
        uint32_t height,
        uint32_t mip_levels,
        DXGI_FORMAT format,
        const void* pixel_data,
        size_t byte_size,
        bool is_render_target = false,
        bool is_depth_stencil = false);

    [[nodiscard]] bool RegisterGuestSampler(
        uint64_t sampler_key,
        const D3D12_SAMPLER_DESC& desc);

    [[nodiscard]] bool ClearRenderTarget(
        uint64_t rtv_va,
        const float color_rgba[4]);

    [[nodiscard]] bool ClearDepthTarget(
        uint64_t dsv_va,
        float depth,
        uint8_t stencil = 0);

    [[nodiscard]] size_t GetRegisteredTextureCount() const noexcept {
        return guest_textures_.size();
    }
    [[nodiscard]] size_t GetRegisteredSamplerCount() const noexcept {
        return guest_samplers_.size();
    }

    [[nodiscard]] uint64_t GetSubmittedDrawCount() const noexcept {
        return submitted_draw_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t GetSubmittedDispatchCount() const noexcept {
        return submitted_dispatch_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t GetPresentSubmittedCount() const noexcept {
        return present_submitted_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] size_t GetRegisteredVmemBufferCount() const noexcept {
        return guest_vmem_buffers_.size();
    }

    [[nodiscard]] bool RegisterBindlessTexture2D(
        uint32_t slot,
        uint32_t width,
        uint32_t height,
        VkFormat format,
        const void* pixel_data,
        size_t byte_size);

    [[nodiscard]] bool RenderBindlessTexturedQuad(
        uint32_t texture_slot,
        uint32_t sampler_slot = 1);

    [[nodiscard]] bool ExecuteGuestGraphicsDrawIndexed(
        std::span<const uint32_t> vs_microcode,
        std::span<const uint32_t> ps_microcode,
        const void* index_data,
        size_t index_byte_size,
        bool is_32bit_index,
        uint32_t index_count_per_instance,
        uint32_t instance_count,
        uint32_t start_index_location,
        int32_t base_vertex_location,
        uint32_t start_instance_location,
        const std::vector<uint32_t>& sgpr_state,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] bool ExecuteGuestGraphicsDraw(
        std::span<const uint32_t> vs_microcode,
        std::span<const uint32_t> ps_microcode,
        uint32_t vertex_count_per_instance,
        uint32_t instance_count,
        uint32_t start_vertex_location,
        uint32_t start_instance_location,
        const std::vector<uint32_t>& sgpr_state,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] bool ExecuteGuestComputeDispatch(
        std::span<const uint32_t> rdna2_microcode,
        uint32_t group_x,
        uint32_t group_y,
        uint32_t group_z,
        const std::vector<uint32_t>& sgpr_state,
        std::vector<uint32_t>& vgpr_inout,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] bool ExecuteGuestComputeDispatchSpirv(
        std::span<const uint32_t> cs_spirv_words,
        const char* entry_point,
        uint32_t group_x,
        uint32_t group_y,
        uint32_t group_z,
        const std::vector<uint32_t>& sgpr_state,
        std::vector<uint32_t>& vgpr_inout,
        bool* out_cache_hit = nullptr,
        GuestBufferBinding uav0 = {},
        GuestBufferBinding cbv0 = {},
        GuestBufferBinding srv0 = {},
        GuestTextureBinding srv_tex = {},
        GuestSamplerBinding srv_sampler = {});

    [[nodiscard]] bool ExecuteGuestGraphicsDrawIndexedSpirv(
        std::span<const uint32_t> vs_spirv_words,
        const char* vs_entry,
        std::span<const uint32_t> ps_spirv_words,
        const char* ps_entry,
        const void* index_data,
        size_t index_byte_size,
        bool is_32bit_index,
        uint32_t index_count_per_instance,
        uint32_t instance_count,
        uint32_t start_index_location,
        int32_t base_vertex_location,
        uint32_t start_instance_location,
        const std::vector<uint32_t>& sgpr_state,
        bool* out_cache_hit = nullptr,
        std::span<const GuestBufferBinding> vertex_buffers = {},
        GuestBufferBinding cbv0 = {},
        GuestTextureBinding srv_tex = {},
        GuestSamplerBinding srv_sampler = {},
        uint64_t rtv_va = 0,
        uint64_t dsv_va = 0);

private:
    bool InitVulkanBackend(uint32_t width, uint32_t height);
    bool EnsureOffscreenTargets(uint32_t width, uint32_t height);
    bool EnsureDummyResources();
    bool EnsureBindlessComputeLayout();
    bool EnsureBindlessGraphicsLayout();
    uint32_t FindMemoryType(uint32_t type_bits, VkMemoryPropertyFlags req) const;
    GuestVulkanBuffer* SyncGuestBufferInternal(
        uint64_t guest_va,
        const void* data,
        size_t byte_size);
    GuestVulkanTexture2D* FindOrCreateGuestTextureInternal(
        uint64_t guest_va,
        uint32_t width,
        uint32_t height,
        uint32_t mip_levels,
        DXGI_FORMAT format,
        const void* pixel_data,
        size_t byte_size,
        bool is_render_target,
        bool is_depth_stencil);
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
    VkPipelineLayout                    vk_bindless_pipe_layout_  = VK_NULL_HANDLE;
    VkDescriptorSetLayout               vk_bindless_dsl_[3]       = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    VkSampler                           vk_default_bindless_sampler_ = VK_NULL_HANDLE;
    std::unordered_map<uint32_t, BindlessBufferResource> bindless_buffers_;
    std::unordered_map<uint32_t, BindlessTextureResource> bindless_textures_;
    std::unordered_map<uint64_t, GuestVulkanBuffer>      guest_vmem_buffers_;
    std::unordered_map<uint64_t, GuestVulkanTexture2D>   guest_textures_;
    std::unordered_map<uint64_t, GuestVulkanSampler>     guest_samplers_;
    VkBuffer                            vk_dummy_buffer_              = VK_NULL_HANDLE;
    VkDeviceMemory                      vk_dummy_memory_              = VK_NULL_HANDLE;
    VkImage                             vk_dummy_image_               = VK_NULL_HANDLE;
    VkDeviceMemory                      vk_dummy_image_mem_           = VK_NULL_HANDLE;
    VkImageView                         vk_dummy_image_view_          = VK_NULL_HANDLE;
    VkSampler                           vk_dummy_sampler_             = VK_NULL_HANDLE;
    VkImage                             vk_offscreen_image_           = VK_NULL_HANDLE;
    VkDeviceMemory                      vk_offscreen_memory_          = VK_NULL_HANDLE;
    VkImageView                         vk_offscreen_view_            = VK_NULL_HANDLE;
    VkImageLayout                       offscreen_layout_             = VK_IMAGE_LAYOUT_UNDEFINED;
    bool                                offscreen_initialized_        = false;
    bool                                offscreen_has_draw_           = false;
    VkImage                             last_drawn_color_image_       = VK_NULL_HANDLE;
    VkFormat                            last_drawn_color_format_      = VK_FORMAT_B8G8R8A8_UNORM;
    VkExtent2D                          last_drawn_color_extent_      {1280, 720};
    VkImage                             vk_depth_image_               = VK_NULL_HANDLE;
    VkDeviceMemory                      vk_depth_memory_              = VK_NULL_HANDLE;
    VkImageView                         vk_depth_view_                = VK_NULL_HANDLE;
    VkImageLayout                       depth_layout_                 = VK_IMAGE_LAYOUT_UNDEFINED;
    bool                                depth_initialized_            = false;
    VkPipelineLayout                    vk_gfx_bindless_pipe_layout_  = VK_NULL_HANDLE;
    VkDescriptorSetLayout               vk_gfx_bindless_dsl_[3]       = {VK_NULL_HANDLE, VK_NULL_HANDLE, VK_NULL_HANDLE};
    std::unordered_map<uint64_t, CachedGraphicsPipeline> graphics_pipeline_cache_;
    std::unordered_map<uint64_t, CachedComputePipeline> compute_pipeline_cache_;
    std::unique_ptr<VramBudgetManager>  vk_vram_budget_;
    std::atomic<uint64_t>               submitted_draw_count_{0};
    std::atomic<uint64_t>               submitted_dispatch_count_{0};
    std::atomic<uint64_t>               present_submitted_count_{0};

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

