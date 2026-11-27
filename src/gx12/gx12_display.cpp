#include "scarlett/gx12/gx12_display.hpp"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

namespace scarlett::gx12 {

ScarlettDisplayEngine::~ScarlettDisplayEngine() {
    if (frame_latency_waitable_) {
        CloseHandle(frame_latency_waitable_);
    }
    ShutdownVulkanBackend();
    if (sdl_window_) {
        SDL_DestroyWindow(sdl_window_);
        sdl_window_ = nullptr;
    }
    if (sdl_initialized_) {
        SDL_QuitSubSystem(SDL_INIT_VIDEO);
    }
}

void ScarlettDisplayEngine::ShutdownVulkanBackend() {
    if (vk_device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(vk_device_);
    }
    vk_vram_budget_.reset();

    if (vk_device_ != VK_NULL_HANDLE) {
        if (vk_in_flight_fence_ != VK_NULL_HANDLE) vkDestroyFence(vk_device_, vk_in_flight_fence_, nullptr);
        if (vk_render_finished_sem_ != VK_NULL_HANDLE) vkDestroySemaphore(vk_device_, vk_render_finished_sem_, nullptr);
        if (vk_image_available_sem_ != VK_NULL_HANDLE) vkDestroySemaphore(vk_device_, vk_image_available_sem_, nullptr);
        if (vk_cmd_pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(vk_device_, vk_cmd_pool_, nullptr);
        if (vk_swapchain_ != VK_NULL_HANDLE) vkDestroySwapchainKHR(vk_device_, vk_swapchain_, nullptr);
        vkDestroyDevice(vk_device_, nullptr);
        vk_device_ = VK_NULL_HANDLE;
    }
    if (vk_instance_ != VK_NULL_HANDLE) {
        if (vk_surface_ != VK_NULL_HANDLE) {
            SDL_Vulkan_DestroySurface(vk_instance_, vk_surface_, nullptr);
            vk_surface_ = VK_NULL_HANDLE;
        }
        vkDestroyInstance(vk_instance_, nullptr);
        vk_instance_ = VK_NULL_HANDLE;
    }
}

bool ScarlettDisplayEngine::InitVulkanBackend(uint32_t width, uint32_t height) {
    Uint32 ext_count = 0;
    const char* const* sdl_exts = SDL_Vulkan_GetInstanceExtensions(&ext_count);
    if (!sdl_exts || ext_count == 0) return false;

    VkApplicationInfo app_info{};
    app_info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName   = "ScarlettHLE";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName        = "ScarlettGX12";
    app_info.engineVersion      = VK_MAKE_VERSION(1, 0, 0);
    app_info.apiVersion         = VK_API_VERSION_1_3;

    VkInstanceCreateInfo inst_info{};
    inst_info.sType                   = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_info.pApplicationInfo        = &app_info;
    inst_info.enabledExtensionCount   = ext_count;
    inst_info.ppEnabledExtensionNames = sdl_exts;

    if (vkCreateInstance(&inst_info, nullptr, &vk_instance_) != VK_SUCCESS) {
        return false;
    }

    if (!SDL_Vulkan_CreateSurface(sdl_window_, vk_instance_, nullptr, &vk_surface_)) {
        ShutdownVulkanBackend();
        return false;
    }

    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(vk_instance_, &gpu_count, nullptr);
    if (gpu_count == 0) {
        ShutdownVulkanBackend();
        return false;
    }
    std::vector<VkPhysicalDevice> gpus(gpu_count);
    vkEnumeratePhysicalDevices(vk_instance_, &gpu_count, gpus.data());

    // Prefer discrete GPU (e.g., NVIDIA RTX 3060) over integrated graphics
    VkPhysicalDevice chosen_gpu = VK_NULL_HANDLE;
    uint32_t chosen_family = UINT32_MAX;
    bool chosen_is_discrete = false;

    for (VkPhysicalDevice gpu : gpus) {
        VkPhysicalDeviceProperties props{};
        vkGetPhysicalDeviceProperties(gpu, &props);

        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_count, qfs.data());

        for (uint32_t i = 0; i < qf_count; ++i) {
            VkBool32 present_support = VK_FALSE;
            vkGetPhysicalDeviceSurfaceSupportKHR(gpu, i, vk_surface_, &present_support);
            if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && present_support) {
                const bool is_discrete = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU);
                if (chosen_gpu == VK_NULL_HANDLE || (is_discrete && !chosen_is_discrete)) {
                    chosen_gpu         = gpu;
                    chosen_family      = i;
                    chosen_is_discrete = is_discrete;
                }
                break;
            }
        }
    }

    if (chosen_gpu == VK_NULL_HANDLE) {
        ShutdownVulkanBackend();
        return false;
    }

    vk_physical_device_ = chosen_gpu;
    vk_graphics_family_ = chosen_family;

    VkPhysicalDeviceProperties chosen_props{};
    vkGetPhysicalDeviceProperties(vk_physical_device_, &chosen_props);

    const float queue_priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info{};
    queue_info.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queue_info.queueFamilyIndex = vk_graphics_family_;
    queue_info.queueCount       = 1;
    queue_info.pQueuePriorities = &queue_priority;

    const char* device_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dev_info{};
    dev_info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_info.queueCreateInfoCount    = 1;
    dev_info.pQueueCreateInfos       = &queue_info;
    dev_info.enabledExtensionCount   = 1;
    dev_info.ppEnabledExtensionNames = device_exts;

    if (vkCreateDevice(vk_physical_device_, &dev_info, nullptr, &vk_device_) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return false;
    }
    vkGetDeviceQueue(vk_device_, vk_graphics_family_, 0, &vk_graphics_queue_);

    vk_vram_budget_ = std::make_unique<VramBudgetManager>(
        vk::Instance(vk_instance_),
        vk::PhysicalDevice(vk_physical_device_),
        vk::Device(vk_device_));

    VkSurfaceCapabilitiesKHR caps{};
    vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk_physical_device_, vk_surface_, &caps);
    vk_swapchain_extent_ = (caps.currentExtent.width != UINT32_MAX)
        ? caps.currentExtent
        : VkExtent2D{
            std::clamp(width, caps.minImageExtent.width, caps.maxImageExtent.width),
            std::clamp(height, caps.minImageExtent.height, caps.maxImageExtent.height)
        };

    uint32_t fmt_count = 0;
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_physical_device_, vk_surface_, &fmt_count, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(fmt_count);
    vkGetPhysicalDeviceSurfaceFormatsKHR(vk_physical_device_, vk_surface_, &fmt_count, formats.data());
    vk_swapchain_format_ = formats.empty() ? VK_FORMAT_B8G8R8A8_UNORM : formats[0].format;
    const VkColorSpaceKHR color_space = formats.empty() ? VK_COLOR_SPACE_SRGB_NONLINEAR_KHR : formats[0].colorSpace;

    uint32_t image_count = std::max(kSwapChainBufferCount, caps.minImageCount);
    if (caps.maxImageCount > 0 && image_count > caps.maxImageCount) {
        image_count = caps.maxImageCount;
    }

    VkSwapchainCreateInfoKHR sc_info{};
    sc_info.sType            = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sc_info.surface          = vk_surface_;
    sc_info.minImageCount    = image_count;
    sc_info.imageFormat      = vk_swapchain_format_;
    sc_info.imageColorSpace  = color_space;
    sc_info.imageExtent      = vk_swapchain_extent_;
    sc_info.imageArrayLayers = 1;
    sc_info.imageUsage       = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sc_info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sc_info.preTransform     = caps.currentTransform;
    sc_info.compositeAlpha   = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sc_info.presentMode      = VK_PRESENT_MODE_FIFO_KHR; // Avoids NVIDIA Wayland present_wait spin
    sc_info.clipped          = VK_TRUE;

    if (vkCreateSwapchainKHR(vk_device_, &sc_info, nullptr, &vk_swapchain_) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return false;
    }

    uint32_t sc_img_count = 0;
    vkGetSwapchainImagesKHR(vk_device_, vk_swapchain_, &sc_img_count, nullptr);
    vk_swapchain_images_.resize(sc_img_count);
    vkGetSwapchainImagesKHR(vk_device_, vk_swapchain_, &sc_img_count, vk_swapchain_images_.data());

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = vk_graphics_family_;
    if (vkCreateCommandPool(vk_device_, &pool_info, nullptr, &vk_cmd_pool_) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return false;
    }

    vk_cmd_buffers_.resize(sc_img_count);
    VkCommandBufferAllocateInfo alloc_info{};
    alloc_info.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc_info.commandPool        = vk_cmd_pool_;
    alloc_info.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    alloc_info.commandBufferCount = sc_img_count;
    if (vkAllocateCommandBuffers(vk_device_, &alloc_info, vk_cmd_buffers_.data()) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return false;
    }

    VkSemaphoreCreateInfo sem_info{};
    sem_info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    VkFenceCreateInfo fence_info{};
    fence_info.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence_info.flags = VK_FENCE_CREATE_SIGNALED_BIT;

    if (vkCreateSemaphore(vk_device_, &sem_info, nullptr, &vk_image_available_sem_) != VK_SUCCESS ||
        vkCreateSemaphore(vk_device_, &sem_info, nullptr, &vk_render_finished_sem_) != VK_SUCCESS ||
        vkCreateFence(vk_device_, &fence_info, nullptr, &vk_in_flight_fence_) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return false;
    }

    std::fprintf(stdout,
        "[GX12_DISPLAY] Initialized Vulkan 1.3 + SDL3 SwapChain (%ux%u) on GPU: %s (5.0 GB VRAM Cap Active)\n",
        vk_swapchain_extent_.width, vk_swapchain_extent_.height, chosen_props.deviceName);
    return true;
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

    if (SDL_InitSubSystem(SDL_INIT_VIDEO)) {
        sdl_initialized_ = true;
        sdl_window_ = SDL_CreateWindow(
            "ScarlettHLE - Xbox Series X|S (Gen9) Vulkan 1.3 Viewport",
            static_cast<int>(width),
            static_cast<int>(height),
            SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE);

        if (sdl_window_ && InitVulkanBackend(width, height)) {
            // Submit an immediate initial frame so Wayland/KWin maps the surface right away
            PresentX(0, nullptr, nullptr);
            return S_OK;
        }
    }

    if (!factory || !device_ || !direct_queue_) {
        std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u Headless Frame-Token Pacer.\n", width, height);
        return S_OK;
    }

    return S_OK;
}

HRESULT ScarlettDisplayEngine::SetFrameIntervalX(
    ID3D12Resource* const* /*ppResources*/,
    uint32_t /*NumResources*/,
    uint32_t FrameIntervalMicroSeconds,
    uint32_t /*Flags*/) {
    target_interval_us_ = (FrameIntervalMicroSeconds > 0) ? FrameIntervalMicroSeconds : 16667;
    std::fprintf(stdout, "[GX12_DISPLAY] SetFrameIntervalX -> %u us (~%.1f Hz)\n",
                 target_interval_us_, 1000000.0 / target_interval_us_);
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
    uint32_t /*PlaneCount*/,
    const D3D12XBOX_PRESENT_PLANE_PARAMETERS* /*pPlaneParameters*/,
    const D3D12XBOX_PRESENT_PARAMETERS* /*pPresentParameters*/) {

    PumpHostWindowMessages();

    if (vk_swapchain_ == VK_NULL_HANDLE || vk_device_ == VK_NULL_HANDLE) {
        return S_OK;
    }

    vkWaitForFences(vk_device_, 1, &vk_in_flight_fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk_device_, 1, &vk_in_flight_fence_);

    uint32_t image_index = 0;
    VkResult res = vkAcquireNextImageKHR(
        vk_device_, vk_swapchain_, UINT64_MAX, vk_image_available_sem_, VK_NULL_HANDLE, &image_index);
    if (res != VK_SUCCESS && res != VK_SUBOPTIMAL_KHR) {
        return E_FAIL;
    }

    VkCommandBuffer cmd = vk_cmd_buffers_[image_index];
    vkResetCommandBuffer(cmd, 0);

    VkCommandBufferBeginInfo begin_info{};
    begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    vkBeginCommandBuffer(cmd, &begin_info);

    VkImageMemoryBarrier to_dst{};
    to_dst.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_dst.oldLayout           = VK_IMAGE_LAYOUT_UNDEFINED;
    to_dst.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_dst.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_dst.image               = vk_swapchain_images_[image_index];
    to_dst.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    to_dst.dstAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;

    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_dst);

    // Xbox Series X|S signature emerald-black clear pulse
    const float t = static_cast<float>(frame_counter_.load(std::memory_order_relaxed) % 120) / 120.0f;
    const float pulse = 0.08f + 0.14f * std::sin(t * 3.14159265f);
    VkClearColorValue clear_color{};
    clear_color.float32[0] = 0.03f;
    clear_color.float32[1] = pulse;
    clear_color.float32[2] = 0.06f;
    clear_color.float32[3] = 1.0f;

    VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkCmdClearColorImage(cmd, vk_swapchain_images_[image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &clear_color, 1, &range);

    VkImageMemoryBarrier to_present{};
    to_present.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    to_present.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    to_present.newLayout           = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    to_present.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_present.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    to_present.image               = vk_swapchain_images_[image_index];
    to_present.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    to_present.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;

    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_present);

    vkEndCommandBuffer(cmd);

    VkPipelineStageFlags wait_stages[] = { VK_PIPELINE_STAGE_TRANSFER_BIT };
    VkSubmitInfo submit_info{};
    submit_info.sType                = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit_info.waitSemaphoreCount   = 1;
    submit_info.pWaitSemaphores      = &vk_image_available_sem_;
    submit_info.pWaitDstStageMask    = wait_stages;
    submit_info.commandBufferCount   = 1;
    submit_info.pCommandBuffers      = &cmd;
    submit_info.signalSemaphoreCount = 1;
    submit_info.pSignalSemaphores    = &vk_render_finished_sem_;

    if (vkQueueSubmit(vk_graphics_queue_, 1, &submit_info, vk_in_flight_fence_) != VK_SUCCESS) {
        return E_FAIL;
    }

    VkPresentInfoKHR present_info{};
    present_info.sType              = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    present_info.waitSemaphoreCount = 1;
    present_info.pWaitSemaphores    = &vk_render_finished_sem_;
    present_info.swapchainCount     = 1;
    present_info.pSwapchains        = &vk_swapchain_;
    present_info.pImageIndices      = &image_index;

    vkQueuePresentKHR(vk_graphics_queue_, &present_info);
    return S_OK;
}

void ScarlettDisplayEngine::PumpHostWindowMessages() {
    if (!sdl_initialized_) return;
    SDL_Event event{};
    while (SDL_PollEvent(&event)) {
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
            quit_requested_.store(true, std::memory_order_relaxed);
        }
    }
}


VkShaderModule ScarlettDisplayEngine::CreateShaderModuleFromSpirv(
    const std::vector<uint32_t>& spirv_words) const {
    if (vk_device_ == VK_NULL_HANDLE || spirv_words.empty()) {
        return VK_NULL_HANDLE;
    }
    VkShaderModuleCreateInfo create_info{};
    create_info.sType    = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    create_info.codeSize = spirv_words.size() * sizeof(uint32_t);
    create_info.pCode    = spirv_words.data();

    VkShaderModule shader_module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(vk_device_, &create_info, nullptr, &shader_module) != VK_SUCCESS) {
        return VK_NULL_HANDLE;
    }
    return shader_module;
}

} // namespace scarlett::gx12
