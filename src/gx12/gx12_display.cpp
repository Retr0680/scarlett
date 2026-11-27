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

bool ScarlettDisplayEngine::DispatchWave64ComputeShader(
    VkShaderModule compute_module,
    const char* entry_point,
    const std::vector<uint32_t>& sgpr_init,
    std::vector<uint32_t>& vgpr_inout) const {
    if (vk_device_ == VK_NULL_HANDLE || vk_physical_device_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        compute_module == VK_NULL_HANDLE || sgpr_init.empty() || vgpr_inout.empty()) {
        return false;
    }

    auto find_host_mem_type = [&](uint32_t type_bits) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        const VkMemoryPropertyFlags req =
            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };

    auto create_host_ssbo = [&](VkDeviceSize byte_size, VkBuffer& out_buf, VkDeviceMemory& out_mem) -> bool {
        VkBufferCreateInfo bi{};
        bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size        = byte_size;
        bi.usage       = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk_device_, &bi, nullptr, &out_buf) != VK_SUCCESS) return false;

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(vk_device_, out_buf, &mr);
        uint32_t mem_idx = find_host_mem_type(mr.memoryTypeBits);
        if (mem_idx == UINT32_MAX) {
            vkDestroyBuffer(vk_device_, out_buf, nullptr);
            out_buf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo ai{};
        ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        ai.allocationSize  = mr.size;
        ai.memoryTypeIndex = mem_idx;
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &out_mem) != VK_SUCCESS) {
            vkDestroyBuffer(vk_device_, out_buf, nullptr);
            out_buf = VK_NULL_HANDLE;
            return false;
        }
        vkBindBufferMemory(vk_device_, out_buf, out_mem, 0);
        return true;
    };

    const VkDeviceSize sgpr_bytes = sgpr_init.size() * sizeof(uint32_t);
    const VkDeviceSize vgpr_bytes = vgpr_inout.size() * sizeof(uint32_t);

    VkBuffer sgpr_buf = VK_NULL_HANDLE, vgpr_buf = VK_NULL_HANDLE;
    VkDeviceMemory sgpr_mem = VK_NULL_HANDLE, vgpr_mem = VK_NULL_HANDLE;
    if (!create_host_ssbo(sgpr_bytes, sgpr_buf, sgpr_mem)) return false;
    if (!create_host_ssbo(vgpr_bytes, vgpr_buf, vgpr_mem)) {
        vkDestroyBuffer(vk_device_, sgpr_buf, nullptr);
        vkFreeMemory(vk_device_, sgpr_mem, nullptr);
        return false;
    }

    void* mapped = nullptr;
    vkMapMemory(vk_device_, sgpr_mem, 0, sgpr_bytes, 0, &mapped);
    std::memcpy(mapped, sgpr_init.data(), sgpr_bytes);
    vkUnmapMemory(vk_device_, sgpr_mem);

    vkMapMemory(vk_device_, vgpr_mem, 0, vgpr_bytes, 0, &mapped);
    std::memcpy(mapped, vgpr_inout.data(), vgpr_bytes);
    vkUnmapMemory(vk_device_, vgpr_mem);

    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding         = 0;
    bindings[0].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[0].descriptorCount = 1;
    bindings[0].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;

    bindings[1].binding         = 1;
    bindings[1].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    bindings[1].descriptorCount = 1;
    bindings[1].stageFlags      = VK_SHADER_STAGE_COMPUTE_BIT;

    VkDescriptorSetLayoutCreateInfo dsl_ci{};
    dsl_ci.sType        = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    dsl_ci.bindingCount = 2;
    dsl_ci.pBindings    = bindings;

    VkDescriptorSetLayout dsl = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl_ci, nullptr, &dsl);

    VkPipelineLayoutCreateInfo pl_ci{};
    pl_ci.sType          = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    pl_ci.setLayoutCount = 1;
    pl_ci.pSetLayouts    = &dsl;

    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &pipe_layout);

    VkComputePipelineCreateInfo cp_ci{};
    cp_ci.sType              = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType        = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage        = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module       = compute_module;
    cp_ci.stage.pName        = entry_point;
    cp_ci.layout             = pipe_layout;

    VkPipeline compute_pipe = VK_NULL_HANDLE;
    VkResult pipe_res = vkCreateComputePipelines(vk_device_, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &compute_pipe);
    if (pipe_res != VK_SUCCESS) std::fprintf(stderr, "[GX12_COMPUTE] vkCreateComputePipelines failed: %d\n", static_cast<int>(pipe_res));
    bool ok = (pipe_res == VK_SUCCESS);

    VkDescriptorPoolSize pool_size{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2};
    VkDescriptorPoolCreateInfo dp_ci{};
    dp_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    dp_ci.maxSets       = 1;
    dp_ci.poolSizeCount = 1;
    dp_ci.pPoolSizes    = &pool_size;

    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSetAllocateInfo ds_ai{};
    ds_ai.sType              = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    ds_ai.descriptorPool     = desc_pool;
    ds_ai.descriptorSetCount = 1;
    ds_ai.pSetLayouts        = &dsl;

    VkDescriptorSet desc_set = VK_NULL_HANDLE;
    vkAllocateDescriptorSets(vk_device_, &ds_ai, &desc_set);

    VkDescriptorBufferInfo buf_infos[2]{};
    buf_infos[0] = {sgpr_buf, 0, sgpr_bytes};
    buf_infos[1] = {vgpr_buf, 0, vgpr_bytes};

    VkWriteDescriptorSet writes[2]{};
    for (uint32_t i = 0; i < 2; ++i) {
        writes[i].sType           = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        writes[i].dstSet          = desc_set;
        writes[i].dstBinding      = i;
        writes[i].descriptorCount = 1;
        writes[i].descriptorType  = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        writes[i].pBufferInfo     = &buf_infos[i];
    }
    vkUpdateDescriptorSets(vk_device_, 2, writes, 0, nullptr);

    if (ok) {
        VkCommandBufferAllocateInfo cb_ai{};
        cb_ai.sType              = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cb_ai.commandPool        = vk_cmd_pool_;
        cb_ai.level              = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cb_ai.commandBufferCount = 1;

        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);

        VkCommandBufferBeginInfo begin_info{};
        begin_info.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        begin_info.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer(cmd, &begin_info);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 1, &desc_set, 0, nullptr);
        vkCmdDispatch(cmd, 1, 1, 1);

        VkMemoryBarrier barrier{};
        barrier.sType         = VK_STRUCTURE_TYPE_MEMORY_BARRIER;
        barrier.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            VK_PIPELINE_STAGE_HOST_BIT,
            0, 1, &barrier, 0, nullptr, 0, nullptr);

        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);

        VkSubmitInfo submit{};
        submit.sType              = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        submit.commandBufferCount = 1;
        submit.pCommandBuffers    = &cmd;
        vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence);
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);

        vkDestroyFence(vk_device_, fence, nullptr);
        vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);

        vkMapMemory(vk_device_, vgpr_mem, 0, vgpr_bytes, 0, &mapped);
        std::memcpy(vgpr_inout.data(), mapped, vgpr_bytes);
        vkUnmapMemory(vk_device_, vgpr_mem);
    }

    if (compute_pipe != VK_NULL_HANDLE) vkDestroyPipeline(vk_device_, compute_pipe, nullptr);
    vkDestroyDescriptorPool(vk_device_, desc_pool, nullptr);
    vkDestroyPipelineLayout(vk_device_, pipe_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl, nullptr);
    vkDestroyBuffer(vk_device_, vgpr_buf, nullptr);
    vkFreeMemory(vk_device_, vgpr_mem, nullptr);
    vkDestroyBuffer(vk_device_, sgpr_buf, nullptr);
    vkFreeMemory(vk_device_, sgpr_mem, nullptr);

    return ok;
}

} // namespace scarlett::gx12
