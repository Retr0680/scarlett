#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"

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
    for (auto& [va, gtex] : guest_textures_) {
        (void)va;
        if (gtex.view != VK_NULL_HANDLE) vkDestroyImageView(vk_device_, gtex.view, nullptr);
        if (gtex.image != VK_NULL_HANDLE) vkDestroyImage(vk_device_, gtex.image, nullptr);
        if (gtex.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, gtex.memory, nullptr);
    }
    guest_textures_.clear();
    for (auto& [key, gsamp] : guest_samplers_) {
        (void)key;
        if (gsamp.sampler != VK_NULL_HANDLE) vkDestroySampler(vk_device_, gsamp.sampler, nullptr);
    }
    guest_samplers_.clear();
    if (vk_dummy_sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk_device_, vk_dummy_sampler_, nullptr);
        vk_dummy_sampler_ = VK_NULL_HANDLE;
    }
    if (vk_dummy_image_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device_, vk_dummy_image_view_, nullptr);
        vk_dummy_image_view_ = VK_NULL_HANDLE;
    }
    if (vk_dummy_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device_, vk_dummy_image_, nullptr);
        vk_dummy_image_ = VK_NULL_HANDLE;
    }
    if (vk_dummy_image_mem_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device_, vk_dummy_image_mem_, nullptr);
        vk_dummy_image_mem_ = VK_NULL_HANDLE;
    }
    for (auto& [va, gbuf] : guest_vmem_buffers_) {
        (void)va;
        if (gbuf.mapped_ptr && gbuf.memory != VK_NULL_HANDLE) {
            vkUnmapMemory(vk_device_, gbuf.memory);
            gbuf.mapped_ptr = nullptr;
        }
        if (gbuf.buffer != VK_NULL_HANDLE) vkDestroyBuffer(vk_device_, gbuf.buffer, nullptr);
        if (gbuf.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, gbuf.memory, nullptr);
    }
    guest_vmem_buffers_.clear();
    if (vk_dummy_buffer_ != VK_NULL_HANDLE) {
        vkDestroyBuffer(vk_device_, vk_dummy_buffer_, nullptr);
        vk_dummy_buffer_ = VK_NULL_HANDLE;
    }
    if (vk_dummy_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device_, vk_dummy_memory_, nullptr);
        vk_dummy_memory_ = VK_NULL_HANDLE;
    }
    if (vk_offscreen_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device_, vk_offscreen_view_, nullptr);
        vk_offscreen_view_ = VK_NULL_HANDLE;
    }
    if (vk_offscreen_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device_, vk_offscreen_image_, nullptr);
        vk_offscreen_image_ = VK_NULL_HANDLE;
    }
    if (vk_offscreen_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device_, vk_offscreen_memory_, nullptr);
        vk_offscreen_memory_ = VK_NULL_HANDLE;
    }
    offscreen_layout_       = VK_IMAGE_LAYOUT_UNDEFINED;
    offscreen_initialized_  = false;
    offscreen_has_draw_     = false;
    last_drawn_color_image_ = VK_NULL_HANDLE;
    depth_layout_           = VK_IMAGE_LAYOUT_UNDEFINED;
    depth_initialized_      = false;
    for (auto& [slot, buf] : bindless_buffers_) {
        if (buf.buffer != VK_NULL_HANDLE) vkDestroyBuffer(vk_device_, buf.buffer, nullptr);
        if (buf.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, buf.memory, nullptr);
        if (vk_vram_budget_ && buf.byte_size > 0) {
            vk_vram_budget_->ReleaseBudget(0xB1F00000ULL + slot);
        }
    }
    bindless_buffers_.clear();
    for (auto& [slot, tex] : bindless_textures_) {
        if (tex.view != VK_NULL_HANDLE) vkDestroyImageView(vk_device_, tex.view, nullptr);
        if (tex.image != VK_NULL_HANDLE) vkDestroyImage(vk_device_, tex.image, nullptr);
        if (tex.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, tex.memory, nullptr);
        if (vk_vram_budget_ && tex.vram_bytes > 0) {
            vk_vram_budget_->ReleaseBudget(0xB1D00000ULL + slot);
        }
    }
    bindless_textures_.clear();
    if (vk_default_bindless_sampler_ != VK_NULL_HANDLE) {
        vkDestroySampler(vk_device_, vk_default_bindless_sampler_, nullptr);
        vk_default_bindless_sampler_ = VK_NULL_HANDLE;
    }
    if (vk_depth_view_ != VK_NULL_HANDLE) {
        vkDestroyImageView(vk_device_, vk_depth_view_, nullptr);
        vk_depth_view_ = VK_NULL_HANDLE;
    }
    if (vk_depth_image_ != VK_NULL_HANDLE) {
        vkDestroyImage(vk_device_, vk_depth_image_, nullptr);
        vk_depth_image_ = VK_NULL_HANDLE;
    }
    if (vk_depth_memory_ != VK_NULL_HANDLE) {
        vkFreeMemory(vk_device_, vk_depth_memory_, nullptr);
        vk_depth_memory_ = VK_NULL_HANDLE;
        if (vk_vram_budget_) vk_vram_budget_->ReleaseBudget(0xD3200001ULL);
    }
    for (auto& [hash, entry] : graphics_pipeline_cache_) {
        if (entry.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(vk_device_, entry.pipeline, nullptr);
        if (entry.ps_module != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, entry.ps_module, nullptr);
        if (entry.vs_module != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, entry.vs_module, nullptr);
    }
    graphics_pipeline_cache_.clear();
    if (vk_gfx_bindless_pipe_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device_, vk_gfx_bindless_pipe_layout_, nullptr);
        vk_gfx_bindless_pipe_layout_ = VK_NULL_HANDLE;
    }
    for (int i = 2; i >= 0; --i) {
        if (vk_gfx_bindless_dsl_[i] != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(vk_device_, vk_gfx_bindless_dsl_[i], nullptr);
            vk_gfx_bindless_dsl_[i] = VK_NULL_HANDLE;
        }
    }
    for (auto& [hash, entry] : compute_pipeline_cache_) {
        if (entry.pipeline != VK_NULL_HANDLE) vkDestroyPipeline(vk_device_, entry.pipeline, nullptr);
        if (entry.shader_module != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, entry.shader_module, nullptr);
    }
    compute_pipeline_cache_.clear();
    if (vk_bindless_pipe_layout_ != VK_NULL_HANDLE) {
        vkDestroyPipelineLayout(vk_device_, vk_bindless_pipe_layout_, nullptr);
        vk_bindless_pipe_layout_ = VK_NULL_HANDLE;
    }
    for (int i = 2; i >= 0; --i) {
        if (vk_bindless_dsl_[i] != VK_NULL_HANDLE) {
            vkDestroyDescriptorSetLayout(vk_device_, vk_bindless_dsl_[i], nullptr);
            vk_bindless_dsl_[i] = VK_NULL_HANDLE;
        }
    }
    if (vk_device_ != VK_NULL_HANDLE) {
        vkDeviceWaitIdle(vk_device_);
    }
    vk_vram_budget_.reset();

    if (vk_device_ != VK_NULL_HANDLE) {
        if (vk_in_flight_fence_ != VK_NULL_HANDLE) vkDestroyFence(vk_device_, vk_in_flight_fence_, nullptr);
        if (vk_render_finished_sem_ != VK_NULL_HANDLE) vkDestroySemaphore(vk_device_, vk_render_finished_sem_, nullptr);
        if (vk_image_available_sem_ != VK_NULL_HANDLE) vkDestroySemaphore(vk_device_, vk_image_available_sem_, nullptr);
        if (vk_cmd_pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(vk_device_, vk_cmd_pool_, nullptr);
        vk_cmd_buffers_.clear();
        if (vk_swapchain_ != VK_NULL_HANDLE) vkDestroySwapchainKHR(vk_device_, vk_swapchain_, nullptr);
        vk_swapchain_images_.clear();
        vkDestroyDevice(vk_device_, nullptr);
        vk_device_ = VK_NULL_HANDLE;
    }
    vk_graphics_queue_ = VK_NULL_HANDLE;
    vk_physical_device_ = VK_NULL_HANDLE;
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

    VkPhysicalDeviceDynamicRenderingFeatures dynamic_rendering_features{};
    dynamic_rendering_features.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
    dynamic_rendering_features.dynamicRendering = VK_TRUE;

    VkPhysicalDeviceDescriptorIndexingFeatures indexing_features{};
    indexing_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
    indexing_features.pNext = &dynamic_rendering_features;
    indexing_features.runtimeDescriptorArray                    = VK_TRUE;
    indexing_features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
    indexing_features.descriptorBindingPartiallyBound           = VK_TRUE;
    indexing_features.descriptorBindingVariableDescriptorCount  = VK_TRUE;
    indexing_features.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;

    const char* device_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dev_info{};
    dev_info.sType                   = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dev_info.pNext                   = &indexing_features;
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

    (void)EnsureDummyResources();
    (void)EnsureOffscreenTargets(vk_swapchain_extent_.width, vk_swapchain_extent_.height);

    std::fprintf(stdout,
        "[GX12_DISPLAY] Initialized Vulkan 1.3 + SDL3 SwapChain (%ux%u) on GPU: %s (5.0 GB VRAM Cap Active)\n",
        vk_swapchain_extent_.width, vk_swapchain_extent_.height, chosen_props.deviceName);
    return true;
}

uint32_t ScarlettDisplayEngine::FindMemoryType(uint32_t type_bits, VkMemoryPropertyFlags req) const {
    if (vk_physical_device_ == VK_NULL_HANDLE) return UINT32_MAX;
    VkPhysicalDeviceMemoryProperties mem_props{};
    vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
    for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & req) == req) {
            return i;
        }
    }
    return UINT32_MAX;
}

bool ScarlettDisplayEngine::EnsureDummyResources() {
    if (vk_device_ == VK_NULL_HANDLE) return false;

    if (vk_dummy_buffer_ == VK_NULL_HANDLE) {
        VkBufferCreateInfo bi{};
        bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size        = 256;
        bi.usage       = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(vk_device_, &bi, nullptr, &vk_dummy_buffer_) != VK_SUCCESS) return false;

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(vk_device_, vk_dummy_buffer_, &mr);
        const uint32_t mem_idx = FindMemoryType(
            mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mem_idx == UINT32_MAX) return false;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &vk_dummy_memory_) != VK_SUCCESS) return false;
        vkBindBufferMemory(vk_device_, vk_dummy_buffer_, vk_dummy_memory_, 0);
        void* mapped = nullptr;
        if (vkMapMemory(vk_device_, vk_dummy_memory_, 0, 256, 0, &mapped) == VK_SUCCESS && mapped) {
            std::memset(mapped, 0, 256);
            vkUnmapMemory(vk_device_, vk_dummy_memory_);
        }
    }

    if (vk_dummy_sampler_ == VK_NULL_HANDLE) {
        VkSamplerCreateInfo samp_ci{};
        samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samp_ci.magFilter    = VK_FILTER_NEAREST;
        samp_ci.minFilter    = VK_FILTER_NEAREST;
        samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
        samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (vkCreateSampler(vk_device_, &samp_ci, nullptr, &vk_dummy_sampler_) != VK_SUCCESS) return false;
    }

    if (vk_dummy_image_ == VK_NULL_HANDLE && vk_cmd_pool_ != VK_NULL_HANDLE && vk_graphics_queue_ != VK_NULL_HANDLE) {
        VkImageCreateInfo img_ci{};
        img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_ci.imageType     = VK_IMAGE_TYPE_2D;
        img_ci.format        = VK_FORMAT_R8G8B8A8_UNORM;
        img_ci.extent        = {1, 1, 1};
        img_ci.mipLevels     = 1;
        img_ci.arrayLayers   = 1;
        img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
        img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
        img_ci.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        img_ci.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(vk_device_, &img_ci, nullptr, &vk_dummy_image_) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(vk_device_, vk_dummy_image_, &mr);
        const uint32_t mem_idx = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem_idx == UINT32_MAX) return false;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &vk_dummy_image_mem_) != VK_SUCCESS) return false;
        vkBindImageMemory(vk_device_, vk_dummy_image_, vk_dummy_image_mem_, 0);

        VkImageViewCreateInfo iv_ci{
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0,
            vk_dummy_image_, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
            {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        if (vkCreateImageView(vk_device_, &iv_ci, nullptr, &vk_dummy_image_view_) != VK_SUCCESS) return false;

        // Transition dummy 1x1 image to SHADER_READ_ONLY_OPTIMAL with white pixel
        VkCommandBufferAllocateInfo cb_ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vkBeginCommandBuffer(cmd, &bi);

        VkImageMemoryBarrier to_dst{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
            VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, vk_dummy_image_, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_dst);

        VkClearColorValue white{};
        white.float32[0] = 1.0f; white.float32[1] = 1.0f; white.float32[2] = 1.0f; white.float32[3] = 1.0f;
        VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        vkCmdClearColorImage(cmd, vk_dummy_image_, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &white, 1, &range);

        VkImageMemoryBarrier to_srv{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, vk_dummy_image_, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &to_srv);
        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo f_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(vk_device_, &f_ci, nullptr, &fence);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
        vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence);
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        vkDestroyFence(vk_device_, fence, nullptr);
        vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    }

    return true;
}

bool ScarlettDisplayEngine::EnsureOffscreenTargets(uint32_t width, uint32_t height) {
    if (vk_device_ == VK_NULL_HANDLE || width == 0U || height == 0U) return false;
    if (vk_offscreen_view_ != VK_NULL_HANDLE && vk_depth_view_ != VK_NULL_HANDLE) return true;

    if (vk_offscreen_image_ == VK_NULL_HANDLE) {
        VkImageCreateInfo img_ci{};
        img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_ci.imageType     = VK_IMAGE_TYPE_2D;
        img_ci.format        = vk_swapchain_format_;
        img_ci.extent        = {width, height, 1};
        img_ci.mipLevels     = 1;
        img_ci.arrayLayers   = 1;
        img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
        img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
        img_ci.usage         = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
                               VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                               VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        img_ci.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage(vk_device_, &img_ci, nullptr, &vk_offscreen_image_) != VK_SUCCESS) {
            return false;
        }
        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(vk_device_, vk_offscreen_image_, &mr);
        const uint32_t mem_idx = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem_idx == UINT32_MAX) return false;
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &vk_offscreen_memory_) != VK_SUCCESS) return false;
        vkBindImageMemory(vk_device_, vk_offscreen_image_, vk_offscreen_memory_, 0);
        VkImageViewCreateInfo iv_ci{
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0,
            vk_offscreen_image_, VK_IMAGE_VIEW_TYPE_2D, vk_swapchain_format_,
            {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        if (vkCreateImageView(vk_device_, &iv_ci, nullptr, &vk_offscreen_view_) != VK_SUCCESS) return false;
    }

    if (vk_depth_image_ == VK_NULL_HANDLE) {
        VkImageCreateInfo di{
            VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D,
            VK_FORMAT_D32_SFLOAT, {width, height, 1}, 1, 1,
            VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED
        };
        if (vkCreateImage(vk_device_, &di, nullptr, &vk_depth_image_) != VK_SUCCESS) return false;
        VkMemoryRequirements dmr{};
        vkGetImageMemoryRequirements(vk_device_, vk_depth_image_, &dmr);
        if (vk_vram_budget_) {
            (void)vk_vram_budget_->TryReserveBudget(0xD3200001ULL, dmr.size, frame_counter_.load());
        }
        const uint32_t dmem_idx = FindMemoryType(dmr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (dmem_idx == UINT32_MAX) return false;
        VkMemoryAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, dmr.size, dmem_idx};
        if (vkAllocateMemory(vk_device_, &dai, nullptr, &vk_depth_memory_) != VK_SUCCESS) return false;
        vkBindImageMemory(vk_device_, vk_depth_image_, vk_depth_memory_, 0);
        VkImageViewCreateInfo div{
            VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0,
            vk_depth_image_, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_D32_SFLOAT,
            {}, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
        };
        if (vkCreateImageView(vk_device_, &div, nullptr, &vk_depth_view_) != VK_SUCCESS) return false;
    }

    return true;
}

HRESULT ScarlettDisplayEngine::InitializeOffscreenVulkan(uint32_t width, uint32_t height) {
    if (vk_device_ != VK_NULL_HANDLE) return S_OK;
    QueryPerformanceFrequency(&qpc_freq_);
    QueryPerformanceCounter(&last_frame_qpc_);

    VkApplicationInfo app_info{};
    app_info.sType              = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName   = "ScarlettHLE";
    app_info.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
    app_info.pEngineName        = "ScarlettGX12";
    app_info.engineVersion      = VK_MAKE_VERSION(1, 0, 0);
    app_info.apiVersion         = VK_API_VERSION_1_3;

    VkInstanceCreateInfo inst_info{};
    inst_info.sType            = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    inst_info.pApplicationInfo = &app_info;
    if (vkCreateInstance(&inst_info, nullptr, &vk_instance_) != VK_SUCCESS) {
        std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u Headless Frame-Token Pacer (no Vulkan ICD).\n", width, height);
        return S_OK;
    }

    uint32_t gpu_count = 0;
    vkEnumeratePhysicalDevices(vk_instance_, &gpu_count, nullptr);
    if (gpu_count == 0U) {
        ShutdownVulkanBackend();
        return S_OK;
    }
    std::vector<VkPhysicalDevice> gpus(gpu_count);
    vkEnumeratePhysicalDevices(vk_instance_, &gpu_count, gpus.data());

    // Sort discrete GPUs first, but fall back cleanly to any capable Vulkan 1.3 GPU (e.g., RADV in sandbox)
    std::stable_partition(gpus.begin(), gpus.end(), [](VkPhysicalDevice g) {
        VkPhysicalDeviceProperties p{};
        vkGetPhysicalDeviceProperties(g, &p);
        return p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    });

    VkPhysicalDeviceProperties chosen_props{};
    for (VkPhysicalDevice gpu : gpus) {
        uint32_t qf_count = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_count, nullptr);
        std::vector<VkQueueFamilyProperties> qfs(qf_count);
        vkGetPhysicalDeviceQueueFamilyProperties(gpu, &qf_count, qfs.data());

        uint32_t gfx_family = UINT32_MAX;
        for (uint32_t i = 0; i < qf_count; ++i) {
            if ((qfs[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && (qfs[i].queueFlags & VK_QUEUE_COMPUTE_BIT)) {
                gfx_family = i;
                break;
            }
        }
        if (gfx_family == UINT32_MAX) continue;

        const float queue_priority = 1.0f;
        VkDeviceQueueCreateInfo queue_info{};
        queue_info.sType            = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        queue_info.queueFamilyIndex = gfx_family;
        queue_info.queueCount       = 1;
        queue_info.pQueuePriorities = &queue_priority;

        VkPhysicalDeviceDynamicRenderingFeatures dynamic_rendering_features{};
        dynamic_rendering_features.sType            = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DYNAMIC_RENDERING_FEATURES;
        dynamic_rendering_features.dynamicRendering = VK_TRUE;

        VkPhysicalDeviceDescriptorIndexingFeatures indexing_features{};
        indexing_features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_INDEXING_FEATURES;
        indexing_features.pNext = &dynamic_rendering_features;
        indexing_features.runtimeDescriptorArray                    = VK_TRUE;
        indexing_features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        indexing_features.descriptorBindingPartiallyBound           = VK_TRUE;
        indexing_features.descriptorBindingVariableDescriptorCount  = VK_TRUE;
        indexing_features.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;

        VkDeviceCreateInfo dev_info{};
        dev_info.sType                = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dev_info.pNext                = &indexing_features;
        dev_info.queueCreateInfoCount = 1;
        dev_info.pQueueCreateInfos    = &queue_info;

        if (vkCreateDevice(gpu, &dev_info, nullptr, &vk_device_) == VK_SUCCESS) {
            vk_physical_device_ = gpu;
            vk_graphics_family_ = gfx_family;
            vkGetPhysicalDeviceProperties(vk_physical_device_, &chosen_props);
            break;
        }
    }

    if (vk_device_ == VK_NULL_HANDLE) {
        ShutdownVulkanBackend();
        std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u Headless Frame-Token Pacer (no active VkDevice).\n", width, height);
        return S_OK;
    }

    vkGetDeviceQueue(vk_device_, vk_graphics_family_, 0, &vk_graphics_queue_);
    vk_swapchain_format_ = VK_FORMAT_B8G8R8A8_UNORM;
    vk_swapchain_extent_ = {width, height};
    vk_vram_budget_ = std::make_unique<VramBudgetManager>(
        vk::Instance(vk_instance_),
        vk::PhysicalDevice(vk_physical_device_),
        vk::Device(vk_device_));

    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType            = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.flags            = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    pool_info.queueFamilyIndex = vk_graphics_family_;
    if (vkCreateCommandPool(vk_device_, &pool_info, nullptr, &vk_cmd_pool_) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return S_OK;
    }

    vk_cmd_buffers_.resize(1);
    VkCommandBufferAllocateInfo alloc_info{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    if (vkAllocateCommandBuffers(vk_device_, &alloc_info, vk_cmd_buffers_.data()) != VK_SUCCESS) {
        ShutdownVulkanBackend();
        return S_OK;
    }

    VkFenceCreateInfo fence_info{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, VK_FENCE_CREATE_SIGNALED_BIT};
    if (vkCreateFence(vk_device_, &fence_info, nullptr, &vk_in_flight_fence_) != VK_SUCCESS ||
        !EnsureDummyResources() ||
        !EnsureOffscreenTargets(width, height)) {
        ShutdownVulkanBackend();
        return S_OK;
    }

    std::fprintf(stdout,
        "[GX12_DISPLAY] Initialized Offscreen Vulkan 1.3 Backend (%ux%u) on GPU: %s.\n",
        width, height, chosen_props.deviceName);
    return S_OK;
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
        if (sdl_window_) {
            SDL_DestroyWindow(sdl_window_);
            sdl_window_ = nullptr;
        }
    }

    std::fprintf(stdout, "[GX12_DISPLAY] Initialized %ux%u Headless Frame-Token Pacer.\n", width, height);
    (void)factory;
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
    present_submitted_count_.fetch_add(1ULL, std::memory_order_relaxed);

    if (vk_swapchain_ == VK_NULL_HANDLE || vk_device_ == VK_NULL_HANDLE) {
        offscreen_layout_       = VK_IMAGE_LAYOUT_UNDEFINED;
    offscreen_initialized_  = false;
    offscreen_has_draw_     = false;
    last_drawn_color_image_ = VK_NULL_HANDLE;
    depth_layout_           = VK_IMAGE_LAYOUT_UNDEFINED;
    depth_initialized_      = false;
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

    if (offscreen_has_draw_ && last_drawn_color_image_ != VK_NULL_HANDLE) {
        VkImageMemoryBarrier off_to_src{};
        off_to_src.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        off_to_src.srcAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        off_to_src.dstAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        off_to_src.oldLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        off_to_src.newLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        off_to_src.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        off_to_src.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        off_to_src.image               = last_drawn_color_image_;
        off_to_src.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &off_to_src);

        VkImageBlit blit{};
        blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.srcOffsets[1]  = { static_cast<int32_t>(last_drawn_color_extent_.width),
                                static_cast<int32_t>(last_drawn_color_extent_.height), 1 };
        blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
        blit.dstOffsets[1]  = { static_cast<int32_t>(vk_swapchain_extent_.width),
                                static_cast<int32_t>(vk_swapchain_extent_.height), 1 };
        vkCmdBlitImage(
            cmd,
            last_drawn_color_image_, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
            vk_swapchain_images_[image_index], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            1, &blit, VK_FILTER_NEAREST);

        VkImageMemoryBarrier off_to_att{};
        off_to_att.sType               = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        off_to_att.srcAccessMask       = VK_ACCESS_TRANSFER_READ_BIT;
        off_to_att.dstAccessMask       = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        off_to_att.oldLayout           = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
        off_to_att.newLayout           = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        off_to_att.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        off_to_att.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        off_to_att.image               = last_drawn_color_image_;
        off_to_att.subresourceRange    = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0, 0, nullptr, 0, nullptr, 1, &off_to_att);
        offscreen_has_draw_ = false;
    } else {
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
    }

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

bool ScarlettDisplayEngine::RegisterBindlessBuffer(
    uint32_t slot,
    const void* data,
    size_t byte_size) {
    if (vk_device_ == VK_NULL_HANDLE || vk_physical_device_ == VK_NULL_HANDLE ||
        slot == 0 || slot >= 16 || !data || byte_size == 0) {
        return false;
    }
    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };
    if (auto existing = bindless_buffers_.find(slot); existing != bindless_buffers_.end()) {
        vkDeviceWaitIdle(vk_device_);
        if (existing->second.buffer != VK_NULL_HANDLE) vkDestroyBuffer(vk_device_, existing->second.buffer, nullptr);
        if (existing->second.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, existing->second.memory, nullptr);
        if (vk_vram_budget_) vk_vram_budget_->ReleaseBudget(0xB1F00000ULL + slot);
        bindless_buffers_.erase(existing);
    }
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, byte_size, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer vk_buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(vk_device_, &bi, nullptr, &vk_buf) != VK_SUCCESS) return false;
    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(vk_device_, vk_buf, &mr);
    if (vk_vram_budget_ && !vk_vram_budget_->TryReserveBudget(0xB1F00000ULL + slot, mr.size, frame_counter_.load())) {
        vkDestroyBuffer(vk_device_, vk_buf, nullptr);
        return false;
    }
    const VkMemoryPropertyFlags kHostFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, find_mem_type(mr.memoryTypeBits, kHostFlags)};
    VkDeviceMemory vk_mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(vk_device_, &ai, nullptr, &vk_mem) != VK_SUCCESS) {
        if (vk_vram_budget_) vk_vram_budget_->ReleaseBudget(0xB1F00000ULL + slot);
        vkDestroyBuffer(vk_device_, vk_buf, nullptr);
        return false;
    }
    vkBindBufferMemory(vk_device_, vk_buf, vk_mem, 0);
    void* mapped = nullptr;
    vkMapMemory(vk_device_, vk_mem, 0, byte_size, 0, &mapped);
    std::memcpy(mapped, data, byte_size);
    vkUnmapMemory(vk_device_, vk_mem);
    bindless_buffers_[slot] = BindlessBufferResource{vk_buf, vk_mem, mr.size};
    std::fprintf(stdout, "[GX12_HEAP] Registered Bindless ByteAddressBuffer -> ResourceDescriptorHeap[%u] (%zu bytes).\n", slot, byte_size);
    return true;
}

bool ScarlettDisplayEngine::RegisterBindlessTexture2D(
    uint32_t slot,
    uint32_t width,
    uint32_t height,
    VkFormat format,
    const void* pixel_data,
    size_t byte_size) {
    if (vk_device_ == VK_NULL_HANDLE || vk_physical_device_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        slot == 0 || slot >= 1024 || width == 0 || height == 0 || !pixel_data || byte_size == 0) {
        return false;
    }

    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };

    // Replace existing slot if overwritten
    if (auto existing = bindless_textures_.find(slot); existing != bindless_textures_.end()) {
        vkDeviceWaitIdle(vk_device_);
        if (existing->second.view != VK_NULL_HANDLE) vkDestroyImageView(vk_device_, existing->second.view, nullptr);
        if (existing->second.image != VK_NULL_HANDLE) vkDestroyImage(vk_device_, existing->second.image, nullptr);
        if (existing->second.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, existing->second.memory, nullptr);
        if (vk_vram_budget_ && existing->second.vram_bytes > 0) {
            vk_vram_budget_->ReleaseBudget(0xB1D00000ULL + slot);
        }
        bindless_textures_.erase(existing);
    }

    VkImageCreateInfo img_ci{};
    img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    img_ci.imageType     = VK_IMAGE_TYPE_2D;
    img_ci.format        = format;
    img_ci.extent        = {width, height, 1};
    img_ci.mipLevels     = 1;
    img_ci.arrayLayers   = 1;
    img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
    img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
    img_ci.usage         = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    VkImage tex_image = VK_NULL_HANDLE;
    if (vkCreateImage(vk_device_, &img_ci, nullptr, &tex_image) != VK_SUCCESS) return false;

    VkMemoryRequirements img_mr{};
    vkGetImageMemoryRequirements(vk_device_, tex_image, &img_mr);
    if (vk_vram_budget_ && !vk_vram_budget_->TryReserveBudget(0xB1D00000ULL + slot, img_mr.size, frame_counter_.load())) {
        vkDestroyImage(vk_device_, tex_image, nullptr);
        return false;
    }

    VkMemoryAllocateInfo img_ai{};
    img_ai.sType           = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    img_ai.allocationSize  = img_mr.size;
    img_ai.memoryTypeIndex = find_mem_type(img_mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    VkDeviceMemory tex_mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(vk_device_, &img_ai, nullptr, &tex_mem) != VK_SUCCESS) {
        if (vk_vram_budget_) vk_vram_budget_->ReleaseBudget(0xB1D00000ULL + slot);
        vkDestroyImage(vk_device_, tex_image, nullptr);
        return false;
    }
    vkBindImageMemory(vk_device_, tex_image, tex_mem, 0);

    VkImageViewCreateInfo iv_ci{};
    iv_ci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    iv_ci.image            = tex_image;
    iv_ci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
    iv_ci.format           = format;
    iv_ci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    VkImageView tex_view = VK_NULL_HANDLE;
    vkCreateImageView(vk_device_, &iv_ci, nullptr, &tex_view);

    // Upload texels via transient host staging buffer
    VkBufferCreateInfo stage_bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, byte_size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer stage_buf = VK_NULL_HANDLE;
    vkCreateBuffer(vk_device_, &stage_bi, nullptr, &stage_buf);
    VkMemoryRequirements stage_mr{};
    vkGetBufferMemoryRequirements(vk_device_, stage_buf, &stage_mr);
    const VkMemoryPropertyFlags kHostFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo stage_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, stage_mr.size, find_mem_type(stage_mr.memoryTypeBits, kHostFlags)};
    VkDeviceMemory stage_mem = VK_NULL_HANDLE;
    vkAllocateMemory(vk_device_, &stage_ai, nullptr, &stage_mem);
    vkBindBufferMemory(vk_device_, stage_buf, stage_mem, 0);

    void* mapped = nullptr;
    vkMapMemory(vk_device_, stage_mem, 0, byte_size, 0, &mapped);
    std::memcpy(mapped, pixel_data, byte_size);
    vkUnmapMemory(vk_device_, stage_mem);

    VkCommandBufferAllocateInfo cb_ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    vkBeginCommandBuffer(cmd, &begin_info);

    VkImageMemoryBarrier to_dst{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_TRANSFER_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tex_image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkBufferImageCopy copy_region{0, 0, 0, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}, {0, 0, 0}, {width, height, 1}};
    vkCmdCopyBufferToImage(cmd, stage_buf, tex_image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy_region);

    VkImageMemoryBarrier to_shader{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, tex_image, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_shader);

    vkEndCommandBuffer(cmd);
    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence);
    vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    vkDestroyBuffer(vk_device_, stage_buf, nullptr);
    vkFreeMemory(vk_device_, stage_mem, nullptr);

    bindless_textures_[slot] = BindlessTextureResource{tex_image, tex_mem, tex_view, width, height, format, static_cast<size_t>(img_mr.size)};
    std::fprintf(stdout,
                 "[GX12_HEAP] Registered Bindless Texture2D -> ResourceDescriptorHeap[%u] (%ux%u, %zu VRAM bytes).\n",
                 slot, width, height, static_cast<size_t>(img_mr.size));
    return true;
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

    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };

    const VkMemoryPropertyFlags kHostFlags =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;

    auto create_buffer = [&](VkDeviceSize byte_size, VkBufferUsageFlags usage,
                             VkMemoryPropertyFlags mem_flags,
                             VkBuffer& out_buf, VkDeviceMemory& out_mem) -> bool {
        VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, byte_size, usage, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
        if (vkCreateBuffer(vk_device_, &bi, nullptr, &out_buf) != VK_SUCCESS) return false;
        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(vk_device_, out_buf, &mr);
        uint32_t mem_idx = find_mem_type(mr.memoryTypeBits, mem_flags);
        if (mem_idx == UINT32_MAX) {
            vkDestroyBuffer(vk_device_, out_buf, nullptr); out_buf = VK_NULL_HANDLE;
            return false;
        }
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &out_mem) != VK_SUCCESS) {
            vkDestroyBuffer(vk_device_, out_buf, nullptr); out_buf = VK_NULL_HANDLE;
            return false;
        }
        vkBindBufferMemory(vk_device_, out_buf, out_mem, 0);
        return true;
    };

    const VkDeviceSize sgpr_bytes = sgpr_init.size() * sizeof(uint32_t);
    const VkDeviceSize vgpr_bytes = vgpr_inout.size() * sizeof(uint32_t);

    VkBuffer sgpr_buf = VK_NULL_HANDLE, vgpr_buf = VK_NULL_HANDLE;
    VkDeviceMemory sgpr_mem = VK_NULL_HANDLE, vgpr_mem = VK_NULL_HANDLE;
    if (!create_buffer(sgpr_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, kHostFlags, sgpr_buf, sgpr_mem)) return false;
    if (!create_buffer(vgpr_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, kHostFlags, vgpr_buf, vgpr_mem)) {
        vkDestroyBuffer(vk_device_, sgpr_buf, nullptr); vkFreeMemory(vk_device_, sgpr_mem, nullptr);
        return false;
    }

    void* mapped = nullptr;
    vkMapMemory(vk_device_, sgpr_mem, 0, sgpr_bytes, 0, &mapped);
    std::memcpy(mapped, sgpr_init.data(), sgpr_bytes);
    vkUnmapMemory(vk_device_, sgpr_mem);

    vkMapMemory(vk_device_, vgpr_mem, 0, vgpr_bytes, 0, &mapped);
    std::memcpy(mapped, vgpr_inout.data(), vgpr_bytes);
    vkUnmapMemory(vk_device_, vgpr_mem);

    VkSamplerCreateInfo samp_ci{};
    samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter    = VK_FILTER_NEAREST;
    samp_ci.minFilter    = VK_FILTER_NEAREST;
    samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler tex_sampler = VK_NULL_HANDLE;
    vkCreateSampler(vk_device_, &samp_ci, nullptr, &tex_sampler);

    VkDescriptorSetLayoutBinding set0_bindings[2]{};
    set0_bindings[0] = {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    set0_bindings[1] = {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl0_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 2, set0_bindings};
    VkDescriptorSetLayout dsl0 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl0_ci, nullptr, &dsl0);

    constexpr uint32_t kMaxBindlessSlots = 16;
    const VkDescriptorBindingFlags bindless_flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo dsl_flags_ci{};
    dsl_flags_ci.sType         = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    dsl_flags_ci.bindingCount  = 1;
    dsl_flags_ci.pBindingFlags = &bindless_flags;

    VkDescriptorSetLayoutBinding set1_binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl1_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set1_binding};
    VkDescriptorSetLayout dsl1 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl1_ci, nullptr, &dsl1);

    VkDescriptorSetLayoutBinding set2_binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl2_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set2_binding};
    VkDescriptorSetLayout dsl2 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl2_ci, nullptr, &dsl2);

    VkDescriptorSetLayout set_layouts[3] = {dsl0, dsl1, dsl2};
    VkPipelineLayoutCreateInfo pl_ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 3, set_layouts, 0, nullptr};
    VkPipelineLayout pipe_layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &pipe_layout);

    VkComputePipelineCreateInfo cp_ci{};
    cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
    cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
    cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
    cp_ci.stage.module = compute_module;
    cp_ci.stage.pName  = entry_point;
    cp_ci.layout       = pipe_layout;

    VkPipeline compute_pipe = VK_NULL_HANDLE;
    bool ok = (vkCreateComputePipelines(vk_device_, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &compute_pipe) == VK_SUCCESS);

    VkDescriptorPoolSize pool_sizes[3] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 2},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots}
    };
    VkDescriptorPoolCreateInfo dp_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 3, pool_sizes};
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSetAllocateInfo ds0_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool, 1, &dsl0};
    VkDescriptorSet desc_sets[3]{};
    vkAllocateDescriptorSets(vk_device_, &ds0_ai, &desc_sets[0]);

    const uint32_t var_count = kMaxBindlessSlots;
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO, nullptr, 1, &var_count};
    VkDescriptorSetAllocateInfo ds1_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &dsl1};
    vkAllocateDescriptorSets(vk_device_, &ds1_ai, &desc_sets[1]);
    VkDescriptorSetAllocateInfo ds2_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &dsl2};
    vkAllocateDescriptorSets(vk_device_, &ds2_ai, &desc_sets[2]);

    VkDescriptorBufferInfo buf_infos[2] = {{sgpr_buf, 0, sgpr_bytes}, {vgpr_buf, 0, vgpr_bytes}};
    VkDescriptorImageInfo samp_info{tex_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};

    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkWriteDescriptorSet> writes;
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buf_infos[0], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &buf_infos[1], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[2], 0, 1, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});

    img_infos.reserve(bindless_textures_.size());
    for (const auto& [slot, tex] : bindless_textures_) {
        if (slot < kMaxBindlessSlots && tex.view != VK_NULL_HANDLE) {
            img_infos.push_back({VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 0, slot, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &img_infos.back(), nullptr, nullptr});
        }
    }
    std::vector<VkDescriptorBufferInfo> vbuf_infos;
    vbuf_infos.reserve(bindless_buffers_.size());
    for (const auto& [slot, vbuf] : bindless_buffers_) {
        if (slot < kMaxBindlessSlots && vbuf.buffer != VK_NULL_HANDLE) {
            vbuf_infos.push_back({vbuf.buffer, 0, VK_WHOLE_SIZE});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 1, slot, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vbuf_infos.back(), nullptr});
        }
    }
    vkUpdateDescriptorSets(vk_device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    if (ok) {
        VkCommandBufferAllocateInfo cb_ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1};
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
        VkCommandBufferBeginInfo begin_info{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vkBeginCommandBuffer(cmd, &begin_info);

        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, compute_pipe);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipe_layout, 0, 3, desc_sets, 0, nullptr);
        vkCmdDispatch(cmd, 1, 1, 1);

        VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &barrier, 0, nullptr, 0, nullptr);

        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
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
    vkDestroyDescriptorSetLayout(vk_device_, dsl2, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl1, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl0, nullptr);
    vkDestroySampler(vk_device_, tex_sampler, nullptr);
    vkDestroyBuffer(vk_device_, vgpr_buf, nullptr);
    vkFreeMemory(vk_device_, vgpr_mem, nullptr);
    vkDestroyBuffer(vk_device_, sgpr_buf, nullptr);
    vkFreeMemory(vk_device_, sgpr_mem, nullptr);
    return ok;
}

bool ScarlettDisplayEngine::ExecuteGuestComputeDispatch(
    std::span<const uint32_t> rdna2_microcode,
    uint32_t group_x,
    uint32_t group_y,
    uint32_t group_z,
    const std::vector<uint32_t>& sgpr_state,
    std::vector<uint32_t>& vgpr_inout,
    bool* out_cache_hit) {
    if (vk_device_ == VK_NULL_HANDLE || rdna2_microcode.empty() ||
        group_x == 0 || group_y == 0 || group_z == 0) {
        return false;
    }

    // 64-bit FNV-1a microcode hash
    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t word : rdna2_microcode) {
        hash ^= static_cast<uint64_t>(word);
        hash *= 1099511628211ULL;
    }

    auto it = compute_pipeline_cache_.find(hash);
    const bool cache_hit = (it != compute_pipeline_cache_.end());
    if (out_cache_hit) *out_cache_hit = cache_hit;

    if (!cache_hit) {
        if (!EnsureBindlessComputeLayout()) return false;

        // Lift RDNA2 microcode -> CFG -> SM 6.6 HLSL -> Vulkan 1.3 SPIR-V -> VkShaderModule
        shader_lifter::Xs2CfgParser cfg_parser;
        auto blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(rdna2_microcode.data()), rdna2_microcode.size_bytes());
        shader_lifter::Xs2DivergenceEmulator div_emu;
        std::string lifted_body = div_emu.EmulateDivergence(blocks);
        // Strip local float4 redeclaration if v0_rgba is provided by the Wave64 wrapper
        const std::string local_decl = "float4 v0_rgba = ";
        size_t pos = 0;
        while ((pos = lifted_body.find(local_decl, pos)) != std::string::npos) {
            lifted_body.replace(pos, local_decl.size(), "v0_rgba = ");
        }
        std::string full_hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(lifted_body);

        shader_lifter::DxilSpirvCompiler compiler;
        if (!compiler.IsAvailable()) return false;
        auto spv = compiler.CompileHlslToSpirv(full_hlsl, L"ScarlettWave64ComputeMain", L"cs_6_6");
        if (!spv.success) {
            std::fprintf(stderr, "[GX12_CACHE] Shader lift/compile error: %s\n", spv.diagnostics.c_str());
            return false;
        }

        VkShaderModule mod = CreateShaderModuleFromSpirv(spv.spirv_words);
        if (mod == VK_NULL_HANDLE) return false;

        VkComputePipelineCreateInfo cp_ci{};
        cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_ci.stage.module = mod;
        cp_ci.stage.pName  = "ScarlettWave64ComputeMain";
        cp_ci.layout       = vk_bindless_pipe_layout_;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateComputePipelines(vk_device_, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &pipe) != VK_SUCCESS) {
            vkDestroyShaderModule(vk_device_, mod, nullptr);
            return false;
        }

        it = compute_pipeline_cache_.emplace(hash, CachedComputePipeline{mod, pipe}).first;
        std::fprintf(stdout,
                     "[GX12_CACHE] Miss (hash=0x%016llX): Lifted & Compiled VkPipeline (%zu SPIR-V words).\n",
                     static_cast<unsigned long long>(hash), spv.spirv_words.size());
    } else {
        std::fprintf(stdout,
                     "[GX12_CACHE] Hit  (hash=0x%016llX): Reusing cached VkPipeline on RTX 3060.\n",
                     static_cast<unsigned long long>(hash));
    }

    // Dispatch using the cached shader module on the RTX 3060
    return DispatchWave64ComputeShader(
        it->second.shader_module, "ScarlettWave64ComputeMain", sgpr_state, vgpr_inout);
}


bool ScarlettDisplayEngine::RenderBindlessTexturedQuad(
    uint32_t texture_slot,
    uint32_t sampler_slot) {
    if (vk_device_ == VK_NULL_HANDLE || vk_swapchain_ == VK_NULL_HANDLE ||
        vk_swapchain_images_.empty() || vk_cmd_pool_ == VK_NULL_HANDLE) {
        return false;
    }

    // Lifted RDNA2 Vertex Shader (exp pos0 / exp param0 -> full-screen quad)
    const std::string lifted_vs =
        "void LiftedVertexEntry() {\n"
        "    const float2 pos[6] = {\n"
        "        float2(-0.8f, -0.8f), float2( 0.8f, -0.8f), float2( 0.8f,  0.8f),\n"
        "        float2(-0.8f, -0.8f), float2( 0.8f,  0.8f), float2(-0.8f,  0.8f)\n"
        "    };\n"
        "    const float2 uv[6] = {\n"
        "        float2(0.0f, 0.0f), float2(1.0f, 0.0f), float2(1.0f, 1.0f),\n"
        "        float2(0.0f, 0.0f), float2(1.0f, 1.0f), float2(0.0f, 1.0f)\n"
        "    };\n"
        "    uint idx = vertex_id % 6u;\n"
        "    exp_pos0   = float4(pos[idx], 0.0f, 1.0f);\n"
        "    exp_param0 = uv[idx];\n"
        "}\n";

    // Lifted RDNA2 Pixel Shader (v_interp + image_sample_lz + exp mrt0)
    const std::string lifted_ps =
        "void LiftedPixelEntry() {\n"
        "    Texture2D<float4> tex_0 = ResourceDescriptorHeap[s17];\n"
        "    SamplerState samp_0 = SamplerDescriptorHeap[s19 >> 16];\n"
        "    exp_mrt0 = tex_0.SampleLevel(samp_0, interp_uv, 0.0f);\n"
        "}\n";

    const std::string vs_hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(lifted_vs);
    const std::string ps_hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(lifted_ps);

    shader_lifter::DxilSpirvCompiler compiler;
    if (!compiler.IsAvailable()) return false;
    auto vs_spv = compiler.CompileHlslToSpirv(vs_hlsl, L"ScarlettVertexMain", L"vs_6_6");
    auto ps_spv = compiler.CompileHlslToSpirv(ps_hlsl, L"ScarlettPixelMain", L"ps_6_6");
    if (!vs_spv.success || !ps_spv.success) {
        std::fprintf(stderr, "[GX12_GFX] VS/PS compile failed: VS=%s | PS=%s\n",
                     vs_spv.diagnostics.c_str(), ps_spv.diagnostics.c_str());
        return false;
    }

    VkShaderModule vs_mod = CreateShaderModuleFromSpirv(vs_spv.spirv_words);
    VkShaderModule ps_mod = CreateShaderModuleFromSpirv(ps_spv.spirv_words);
    if (vs_mod == VK_NULL_HANDLE || ps_mod == VK_NULL_HANDLE) {
        if (vs_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, vs_mod, nullptr);
        if (ps_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, ps_mod, nullptr);
        return false;
    }

    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };

    std::vector<uint32_t> sgpr_data(128, 0u);
    sgpr_data[17] = texture_slot;
    sgpr_data[19] = (sampler_slot << 16);
    const VkDeviceSize sgpr_bytes = sgpr_data.size() * sizeof(uint32_t);

    VkBufferCreateInfo sgpr_bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, sgpr_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer sgpr_buf = VK_NULL_HANDLE;
    vkCreateBuffer(vk_device_, &sgpr_bi, nullptr, &sgpr_buf);
    VkMemoryRequirements sgpr_mr{};
    vkGetBufferMemoryRequirements(vk_device_, sgpr_buf, &sgpr_mr);
    const VkMemoryPropertyFlags kHostFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo sgpr_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, sgpr_mr.size, find_mem_type(sgpr_mr.memoryTypeBits, kHostFlags)};
    VkDeviceMemory sgpr_mem = VK_NULL_HANDLE;
    vkAllocateMemory(vk_device_, &sgpr_ai, nullptr, &sgpr_mem);
    vkBindBufferMemory(vk_device_, sgpr_buf, sgpr_mem, 0);

    void* mapped = nullptr;
    vkMapMemory(vk_device_, sgpr_mem, 0, sgpr_bytes, 0, &mapped);
    std::memcpy(mapped, sgpr_data.data(), sgpr_bytes);
    vkUnmapMemory(vk_device_, sgpr_mem);

    VkSamplerCreateInfo samp_ci{};
    samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter    = VK_FILTER_NEAREST;
    samp_ci.minFilter    = VK_FILTER_NEAREST;
    samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler tex_sampler = VK_NULL_HANDLE;
    vkCreateSampler(vk_device_, &samp_ci, nullptr, &tex_sampler);

    VkDescriptorSetLayoutBinding set0_binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl0_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set0_binding};
    VkDescriptorSetLayout dsl0 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl0_ci, nullptr, &dsl0);

    constexpr uint32_t kMaxBindlessSlots = 16;
    const VkDescriptorBindingFlags bindless_flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo dsl_flags_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 1, &bindless_flags};

    VkDescriptorSetLayoutBinding set1_binding{0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl1_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set1_binding};
    VkDescriptorSetLayout dsl1 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl1_ci, nullptr, &dsl1);

    VkDescriptorSetLayoutBinding set2_binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl2_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set2_binding};
    VkDescriptorSetLayout dsl2 = VK_NULL_HANDLE;
    vkCreateDescriptorSetLayout(vk_device_, &dsl2_ci, nullptr, &dsl2);

    VkDescriptorSetLayout set_layouts[3] = {dsl0, dsl1, dsl2};
    VkPipelineLayoutCreateInfo pl_ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 3, set_layouts, 0, nullptr};
    VkPipelineLayout gfx_pipe_layout = VK_NULL_HANDLE;
    vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &gfx_pipe_layout);

    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, "ScarlettVertexMain", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_mod, "ScarlettPixelMain", nullptr};

    VkPipelineVertexInputStateCreateInfo vi_ci{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 0, nullptr, 0, nullptr};
    VkPipelineInputAssemblyStateCreateInfo ia_ci{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};

    VkViewport viewport{0.0f, 0.0f, static_cast<float>(vk_swapchain_extent_.width), static_cast<float>(vk_swapchain_extent_.height), 0.0f, 1.0f};
    VkRect2D scissor{{0, 0}, vk_swapchain_extent_};
    VkPipelineViewportStateCreateInfo vp_ci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &viewport, 1, &scissor};

    VkPipelineRasterizationStateCreateInfo rs_ci{};
    rs_ci.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
    rs_ci.polygonMode = VK_POLYGON_MODE_FILL;
    rs_ci.cullMode    = VK_CULL_MODE_NONE;
    rs_ci.frontFace   = VK_FRONT_FACE_CLOCKWISE;
    rs_ci.lineWidth   = 1.0f;

    VkPipelineMultisampleStateCreateInfo ms_ci{};
    ms_ci.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
    ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

    VkPipelineColorBlendAttachmentState cb_att{};
    cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo cb_ci{};
    cb_ci.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
    cb_ci.attachmentCount = 1;
    cb_ci.pAttachments    = &cb_att;

    VkPipelineRenderingCreateInfo dyn_render_ci{};
    dyn_render_ci.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
    dyn_render_ci.colorAttachmentCount    = 1;
    dyn_render_ci.pColorAttachmentFormats = &vk_swapchain_format_;

    VkGraphicsPipelineCreateInfo gp_ci{};
    gp_ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
    gp_ci.pNext               = &dyn_render_ci;
    gp_ci.stageCount          = 2;
    gp_ci.pStages             = stages;
    gp_ci.pVertexInputState   = &vi_ci;
    gp_ci.pInputAssemblyState = &ia_ci;
    gp_ci.pViewportState      = &vp_ci;
    gp_ci.pRasterizationState = &rs_ci;
    gp_ci.pMultisampleState   = &ms_ci;
    gp_ci.pColorBlendState    = &cb_ci;
    gp_ci.layout              = gfx_pipe_layout;

    VkPipeline gfx_pipe = VK_NULL_HANDLE;
    bool ok = (vkCreateGraphicsPipelines(vk_device_, VK_NULL_HANDLE, 1, &gp_ci, nullptr, &gfx_pipe) == VK_SUCCESS);

    VkDescriptorPoolSize pool_sizes[3] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 + kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots}
    };
    VkDescriptorPoolCreateInfo dp_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 3, pool_sizes};
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSet desc_sets[3]{};
    VkDescriptorSetAllocateInfo ds0_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool, 1, &dsl0};
    vkAllocateDescriptorSets(vk_device_, &ds0_ai, &desc_sets[0]);

    const uint32_t var_count = kMaxBindlessSlots;
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO, nullptr, 1, &var_count};
    VkDescriptorSetAllocateInfo ds1_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &dsl1};
    vkAllocateDescriptorSets(vk_device_, &ds1_ai, &desc_sets[1]);
    VkDescriptorSetAllocateInfo ds2_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &dsl2};
    vkAllocateDescriptorSets(vk_device_, &ds2_ai, &desc_sets[2]);

    VkDescriptorBufferInfo sgpr_info{sgpr_buf, 0, sgpr_bytes};
    VkDescriptorImageInfo samp_info{tex_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkWriteDescriptorSet> writes;
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sgpr_info, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[2], 0, sampler_slot, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});
    img_infos.reserve(bindless_textures_.size());
    for (const auto& [slot, tex] : bindless_textures_) {
        if (slot < kMaxBindlessSlots && tex.view != VK_NULL_HANDLE) {
            img_infos.push_back({VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 0, slot, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &img_infos.back(), nullptr, nullptr});
        }
    }
    vkUpdateDescriptorSets(vk_device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    if (ok) {
        vkWaitForFences(vk_device_, 1, &vk_in_flight_fence_, VK_TRUE, UINT64_MAX);
        vkResetFences(vk_device_, 1, &vk_in_flight_fence_);

        uint32_t img_idx = 0;
        VkResult acq = vkAcquireNextImageKHR(vk_device_, vk_swapchain_, UINT64_MAX, vk_image_available_sem_, VK_NULL_HANDLE, &img_idx);
        if (acq == VK_SUCCESS || acq == VK_SUBOPTIMAL_KHR) {
            VkImage sc_img = vk_swapchain_images_[img_idx];
            VkImageViewCreateInfo sc_iv_ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, sc_img, VK_IMAGE_VIEW_TYPE_2D, vk_swapchain_format_, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            VkImageView sc_view = VK_NULL_HANDLE;
            vkCreateImageView(vk_device_, &sc_iv_ci, nullptr, &sc_view);

            VkCommandBuffer cmd = vk_cmd_buffers_[img_idx];
            vkResetCommandBuffer(cmd, 0);
            VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
            vkBeginCommandBuffer(cmd, &bi);

            VkImageMemoryBarrier to_att{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_att);

            VkRenderingAttachmentInfo color_att{};
            color_att.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
            color_att.imageView   = sc_view;
            color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
            color_att.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
            color_att.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
            color_att.clearValue.color = {{0.06f, 0.08f, 0.12f, 1.0f}};

            VkRenderingInfo render_info{};
            render_info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
            render_info.renderArea           = {{0, 0}, vk_swapchain_extent_};
            render_info.layerCount           = 1;
            render_info.colorAttachmentCount = 1;
            render_info.pColorAttachments    = &color_att;

            vkCmdBeginRendering(cmd, &render_info);
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_pipe);
            vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, gfx_pipe_layout, 0, 3, desc_sets, 0, nullptr);
            vkCmdDraw(cmd, 6, 1, 0, 0);
            vkCmdEndRendering(cmd);

            VkImageMemoryBarrier to_present{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
            vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_present);
            vkEndCommandBuffer(cmd);

            VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
            VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &vk_image_available_sem_, &wait_stage, 1, &cmd, 1, &vk_render_finished_sem_};
            vkQueueSubmit(vk_graphics_queue_, 1, &submit, vk_in_flight_fence_);

            VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &vk_render_finished_sem_, 1, &vk_swapchain_, &img_idx, nullptr};
            vkQueuePresentKHR(vk_graphics_queue_, &present);
            vkQueueWaitIdle(vk_graphics_queue_);
            vkDestroyImageView(vk_device_, sc_view, nullptr);
        }
    }

    if (gfx_pipe != VK_NULL_HANDLE) vkDestroyPipeline(vk_device_, gfx_pipe, nullptr);
    vkDestroyDescriptorPool(vk_device_, desc_pool, nullptr);
    vkDestroyPipelineLayout(vk_device_, gfx_pipe_layout, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl2, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl1, nullptr);
    vkDestroyDescriptorSetLayout(vk_device_, dsl0, nullptr);
    vkDestroySampler(vk_device_, tex_sampler, nullptr);
    vkDestroyBuffer(vk_device_, sgpr_buf, nullptr);
    vkFreeMemory(vk_device_, sgpr_mem, nullptr);

    if (ok) {
        std::fprintf(stdout,
                     "[GX12_GFX] Rendered Bindless Textured Quad (Slot #%u) via Lifted VS/PS (vs_6_6:%zuw, ps_6_6:%zuw) onto SDL3 SwapChain (%ux%u).\n",
                     texture_slot, vs_spv.spirv_words.size(), ps_spv.spirv_words.size(),
                     vk_swapchain_extent_.width, vk_swapchain_extent_.height);
    }
    return ok;
}


bool ScarlettDisplayEngine::ExecuteGuestGraphicsDraw(
    std::span<const uint32_t> vs_microcode,
    std::span<const uint32_t> ps_microcode,
    uint32_t vertex_count_per_instance,
    uint32_t instance_count,
    uint32_t start_vertex_location,
    uint32_t start_instance_location,
    const std::vector<uint32_t>& sgpr_state,
    bool* out_cache_hit) {
    if (vk_device_ == VK_NULL_HANDLE || vk_swapchain_ == VK_NULL_HANDLE ||
        vk_swapchain_images_.empty() || vk_cmd_pool_ == VK_NULL_HANDLE ||
        vs_microcode.empty() || ps_microcode.empty() ||
        vertex_count_per_instance == 0 || instance_count == 0) {
        return false;
    }

    auto fnv1a_words = [](std::span<const uint32_t> words) -> uint64_t {
        uint64_t h = 14695981039346656037ULL;
        for (uint32_t w : words) {
            h ^= static_cast<uint64_t>(w);
            h *= 1099511628211ULL;
        }
        return h;
    };

    const uint64_t vs_hash = fnv1a_words(vs_microcode);
    const uint64_t ps_hash = fnv1a_words(ps_microcode);
    const uint64_t combined_hash = vs_hash ^ (ps_hash * 0x9E3779B97F4A7C15ULL);

    constexpr uint32_t kMaxBindlessSlots = 16;
    if (vk_gfx_bindless_pipe_layout_ == VK_NULL_HANDLE) {
        VkDescriptorSetLayoutBinding set0_binding{0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo dsl0_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 1, &set0_binding};
        vkCreateDescriptorSetLayout(vk_device_, &dsl0_ci, nullptr, &vk_gfx_bindless_dsl_[0]);

        const VkDescriptorBindingFlags bindless_flags =
            VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
        const VkDescriptorBindingFlags set1_flags[2] = {VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, bindless_flags};
        VkDescriptorSetLayoutBindingFlagsCreateInfo set1_flags_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 2, set1_flags};
        VkDescriptorSetLayoutBindingFlagsCreateInfo dsl_flags_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 1, &bindless_flags};

        VkDescriptorSetLayoutBinding set1_bindings[2] = {
            {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
            {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxBindlessSlots, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr}
        };
        VkDescriptorSetLayoutCreateInfo dsl1_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &set1_flags_ci, 0, 2, set1_bindings};
        vkCreateDescriptorSetLayout(vk_device_, &dsl1_ci, nullptr, &vk_gfx_bindless_dsl_[1]);

        VkDescriptorSetLayoutBinding set2_binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
        VkDescriptorSetLayoutCreateInfo dsl2_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set2_binding};
        vkCreateDescriptorSetLayout(vk_device_, &dsl2_ci, nullptr, &vk_gfx_bindless_dsl_[2]);

        VkPipelineLayoutCreateInfo pl_ci{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 3, vk_gfx_bindless_dsl_, 0, nullptr};
        vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &vk_gfx_bindless_pipe_layout_);
    }

    auto it = graphics_pipeline_cache_.find(combined_hash);
    const bool cache_hit = (it != graphics_pipeline_cache_.end());
    if (out_cache_hit) *out_cache_hit = cache_hit;

    if (!cache_hit) {
        shader_lifter::Xs2CfgParser cfg_parser;
        auto vs_blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(vs_microcode.data()), vs_microcode.size_bytes());
        auto ps_blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(ps_microcode.data()), ps_microcode.size_bytes());
        shader_lifter::Xs2DivergenceEmulator gfx_lifter;
        const std::string lifted_vs = gfx_lifter.LiftVertexShader(vs_blocks);
        const std::string lifted_ps = gfx_lifter.LiftPixelShader(ps_blocks);

        const std::string vs_hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(lifted_vs);
        const std::string ps_hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(lifted_ps);

        shader_lifter::DxilSpirvCompiler compiler;
        if (!compiler.IsAvailable()) return false;
        auto vs_spv = compiler.CompileHlslToSpirv(vs_hlsl, L"ScarlettVertexMain", L"vs_6_6");
        auto ps_spv = compiler.CompileHlslToSpirv(ps_hlsl, L"ScarlettPixelMain", L"ps_6_6");
        if (!vs_spv.success || !ps_spv.success) { std::fprintf(stderr, "[GX12_GFX_CACHE] DXC error: VS=%s | PS=%s\n", vs_spv.diagnostics.c_str(), ps_spv.diagnostics.c_str()); return false; }

        VkShaderModule vs_mod = CreateShaderModuleFromSpirv(vs_spv.spirv_words);
        VkShaderModule ps_mod = CreateShaderModuleFromSpirv(ps_spv.spirv_words);
        if (vs_mod == VK_NULL_HANDLE || ps_mod == VK_NULL_HANDLE) {
            if (vs_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, vs_mod, nullptr);
            if (ps_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, ps_mod, nullptr);
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, "ScarlettVertexMain", nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_mod, "ScarlettPixelMain", nullptr};

        VkPipelineVertexInputStateCreateInfo vi_ci{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0, 0, nullptr, 0, nullptr};
        VkPipelineInputAssemblyStateCreateInfo ia_ci{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};

        VkViewport viewport{0.0f, 0.0f, static_cast<float>(vk_swapchain_extent_.width), static_cast<float>(vk_swapchain_extent_.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, vk_swapchain_extent_};
        VkPipelineViewportStateCreateInfo vp_ci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &viewport, 1, &scissor};

        VkPipelineRasterizationStateCreateInfo rs_ci{};
        rs_ci.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs_ci.polygonMode = VK_POLYGON_MODE_FILL;
        rs_ci.cullMode    = VK_CULL_MODE_NONE;
        rs_ci.frontFace   = VK_FRONT_FACE_CLOCKWISE;
        rs_ci.lineWidth   = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms_ci{};
        ms_ci.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineColorBlendAttachmentState cb_att{};
        cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb_ci{};
        cb_ci.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb_ci.attachmentCount = 1;
        cb_ci.pAttachments    = &cb_att;

        const VkFormat depth_fmt = VK_FORMAT_D32_SFLOAT;
        VkPipelineDepthStencilStateCreateInfo ds_ci{};
        ds_ci.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds_ci.depthTestEnable  = VK_TRUE;
        ds_ci.depthWriteEnable = VK_TRUE;
        ds_ci.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

        VkPipelineRenderingCreateInfo dyn_render_ci{};
        dyn_render_ci.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        dyn_render_ci.colorAttachmentCount    = 1;
        dyn_render_ci.pColorAttachmentFormats = &vk_swapchain_format_;
        dyn_render_ci.depthAttachmentFormat   = depth_fmt;

        VkGraphicsPipelineCreateInfo gp_ci{};
        gp_ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp_ci.pNext               = &dyn_render_ci;
        gp_ci.stageCount          = 2;
        gp_ci.pStages             = stages;
        gp_ci.pVertexInputState   = &vi_ci;
        gp_ci.pInputAssemblyState = &ia_ci;
        gp_ci.pViewportState      = &vp_ci;
        gp_ci.pRasterizationState = &rs_ci;
        gp_ci.pMultisampleState   = &ms_ci;
        gp_ci.pDepthStencilState  = &ds_ci;
        gp_ci.pColorBlendState    = &cb_ci;
        gp_ci.layout              = vk_gfx_bindless_pipe_layout_;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(vk_device_, VK_NULL_HANDLE, 1, &gp_ci, nullptr, &pipe) != VK_SUCCESS) {
            vkDestroyShaderModule(vk_device_, ps_mod, nullptr);
            vkDestroyShaderModule(vk_device_, vs_mod, nullptr);
            return false;
        }

        it = graphics_pipeline_cache_.emplace(combined_hash, CachedGraphicsPipeline{vs_mod, ps_mod, pipe}).first;
        std::fprintf(stdout,
                     "[GX12_GFX_CACHE] Miss (hash=0x%016llX): Lifted & Compiled Graphics VkPipeline (VS:%zuw, PS:%zuw).\n",
                     static_cast<unsigned long long>(combined_hash),
                     vs_spv.spirv_words.size(), ps_spv.spirv_words.size());
    } else {
        std::fprintf(stdout,
                     "[GX12_GFX_CACHE] Hit  (hash=0x%016llX): Reusing cached Graphics VkPipeline on RTX 3060.\n",
                     static_cast<unsigned long long>(combined_hash));
    }

    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) &&
                (mem_props.memoryTypes[i].propertyFlags & req) == req) {
                return i;
            }
        }
        return UINT32_MAX;
    };

    const std::vector<uint32_t> fallback_sgprs(128, 0u);
    const std::vector<uint32_t>& active_sgprs = sgpr_state.empty() ? fallback_sgprs : sgpr_state;
    const VkDeviceSize sgpr_bytes = active_sgprs.size() * sizeof(uint32_t);

    VkBufferCreateInfo sgpr_bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, sgpr_bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer sgpr_buf = VK_NULL_HANDLE;
    vkCreateBuffer(vk_device_, &sgpr_bi, nullptr, &sgpr_buf);
    VkMemoryRequirements sgpr_mr{};
    vkGetBufferMemoryRequirements(vk_device_, sgpr_buf, &sgpr_mr);
    const VkMemoryPropertyFlags kHostFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    VkMemoryAllocateInfo sgpr_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, sgpr_mr.size, find_mem_type(sgpr_mr.memoryTypeBits, kHostFlags)};
    VkDeviceMemory sgpr_mem = VK_NULL_HANDLE;
    vkAllocateMemory(vk_device_, &sgpr_ai, nullptr, &sgpr_mem);
    vkBindBufferMemory(vk_device_, sgpr_buf, sgpr_mem, 0);

    void* mapped = nullptr;
    vkMapMemory(vk_device_, sgpr_mem, 0, sgpr_bytes, 0, &mapped);
    std::memcpy(mapped, active_sgprs.data(), sgpr_bytes);
    vkUnmapMemory(vk_device_, sgpr_mem);

    VkSamplerCreateInfo samp_ci{};
    samp_ci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    samp_ci.magFilter    = VK_FILTER_NEAREST;
    samp_ci.minFilter    = VK_FILTER_NEAREST;
    samp_ci.mipmapMode   = VK_SAMPLER_MIPMAP_MODE_NEAREST;
    samp_ci.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    samp_ci.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    VkSampler tex_sampler = VK_NULL_HANDLE;
    vkCreateSampler(vk_device_, &samp_ci, nullptr, &tex_sampler);

    VkDescriptorPoolSize pool_sizes[3] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots}
    };
    VkDescriptorPoolCreateInfo dp_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 3, pool_sizes};
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSet desc_sets[3]{};
    VkDescriptorSetAllocateInfo ds0_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool, 1, &vk_gfx_bindless_dsl_[0]};
    vkAllocateDescriptorSets(vk_device_, &ds0_ai, &desc_sets[0]);

    const uint32_t var_count = kMaxBindlessSlots;
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO, nullptr, 1, &var_count};
    VkDescriptorSetAllocateInfo ds1_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_gfx_bindless_dsl_[1]};
    vkAllocateDescriptorSets(vk_device_, &ds1_ai, &desc_sets[1]);
    VkDescriptorSetAllocateInfo ds2_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_gfx_bindless_dsl_[2]};
    vkAllocateDescriptorSets(vk_device_, &ds2_ai, &desc_sets[2]);

    const uint32_t sampler_slot = (active_sgprs.size() > 19 && (active_sgprs[19] >> 16) > 0) ? (active_sgprs[19] >> 16) : 1u;
    VkDescriptorBufferInfo sgpr_info{sgpr_buf, 0, sgpr_bytes};
    VkDescriptorImageInfo samp_info{tex_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkWriteDescriptorSet> writes;
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &sgpr_info, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[2], 0, sampler_slot, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});
    img_infos.reserve(bindless_textures_.size());
    for (const auto& [slot, tex] : bindless_textures_) {
        if (slot < kMaxBindlessSlots && tex.view != VK_NULL_HANDLE) {
            img_infos.push_back({VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 0, slot, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &img_infos.back(), nullptr, nullptr});
        }
    }
    vkUpdateDescriptorSets(vk_device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    vkWaitForFences(vk_device_, 1, &vk_in_flight_fence_, VK_TRUE, UINT64_MAX);
    vkResetFences(vk_device_, 1, &vk_in_flight_fence_);

    uint32_t img_idx = 0;
    VkResult acq = vkAcquireNextImageKHR(vk_device_, vk_swapchain_, UINT64_MAX, vk_image_available_sem_, VK_NULL_HANDLE, &img_idx);
    bool rendered = false;
    if (acq == VK_SUCCESS || acq == VK_SUBOPTIMAL_KHR) {
        VkImage sc_img = vk_swapchain_images_[img_idx];
        VkImageViewCreateInfo sc_iv_ci{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, sc_img, VK_IMAGE_VIEW_TYPE_2D, vk_swapchain_format_, {}, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        VkImageView sc_view = VK_NULL_HANDLE;
        vkCreateImageView(vk_device_, &sc_iv_ci, nullptr, &sc_view);

        VkCommandBuffer cmd = vk_cmd_buffers_[img_idx];
        vkResetCommandBuffer(cmd, 0);
        VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
        vkBeginCommandBuffer(cmd, &bi);

        VkImageMemoryBarrier to_att{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_att);

        VkRenderingAttachmentInfo color_att{};
        color_att.sType       = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        color_att.imageView   = sc_view;
        color_att.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        color_att.loadOp      = VK_ATTACHMENT_LOAD_OP_CLEAR;
        color_att.storeOp     = VK_ATTACHMENT_STORE_OP_STORE;
        color_att.clearValue.color = {{0.06f, 0.08f, 0.12f, 1.0f}};

        if (vk_depth_image_ == VK_NULL_HANDLE) {
            VkImageCreateInfo di{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, nullptr, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_D32_SFLOAT, {vk_swapchain_extent_.width, vk_swapchain_extent_.height, 1}, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr, VK_IMAGE_LAYOUT_UNDEFINED};
            vkCreateImage(vk_device_, &di, nullptr, &vk_depth_image_);
            VkMemoryRequirements dmr{};
            vkGetImageMemoryRequirements(vk_device_, vk_depth_image_, &dmr);
            if (vk_vram_budget_) {
                (void)vk_vram_budget_->TryReserveBudget(0xD3200001ULL, dmr.size, frame_counter_.load());
            }
            VkMemoryAllocateInfo dai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, dmr.size, find_mem_type(dmr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)};
            vkAllocateMemory(vk_device_, &dai, nullptr, &vk_depth_memory_);
            vkBindImageMemory(vk_device_, vk_depth_image_, vk_depth_memory_, 0);
            VkImageViewCreateInfo div{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO, nullptr, 0, vk_depth_image_, VK_IMAGE_VIEW_TYPE_2D, VK_FORMAT_D32_SFLOAT, {}, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
            vkCreateImageView(vk_device_, &div, nullptr, &vk_depth_view_);
            std::fprintf(stdout, "[GX12_DEPTH] Allocated D32_SFLOAT Depth Attachment (%ux%u, %llu VRAM bytes).\n", vk_swapchain_extent_.width, vk_swapchain_extent_.height, static_cast<unsigned long long>(dmr.size));
        }
        VkImageMemoryBarrier to_depth{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, 0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, vk_depth_image_, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_depth);

        VkRenderingAttachmentInfo depth_att{};
        depth_att.sType                 = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
        depth_att.imageView             = vk_depth_view_;
        depth_att.imageLayout           = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        depth_att.loadOp                = VK_ATTACHMENT_LOAD_OP_CLEAR;
        depth_att.storeOp               = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        depth_att.clearValue.depthStencil = {1.0f, 0};

        VkRenderingInfo render_info{};
        render_info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
        render_info.renderArea           = {{0, 0}, vk_swapchain_extent_};
        render_info.layerCount           = 1;
        render_info.colorAttachmentCount = 1;
        render_info.pColorAttachments    = &color_att;
        render_info.pDepthAttachment     = &depth_att;

        vkCmdBeginRendering(cmd, &render_info);
        vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, it->second.pipeline);
        vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_gfx_bindless_pipe_layout_, 0, 3, desc_sets, 0, nullptr);
        vkCmdDraw(cmd, vertex_count_per_instance, instance_count, start_vertex_location, start_instance_location);
        vkCmdEndRendering(cmd);

        VkImageMemoryBarrier to_present{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED, sc_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}};
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &to_present);
        vkEndCommandBuffer(cmd);

        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 1, &vk_image_available_sem_, &wait_stage, 1, &cmd, 1, &vk_render_finished_sem_};
        vkQueueSubmit(vk_graphics_queue_, 1, &submit, vk_in_flight_fence_);

        VkPresentInfoKHR present{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, nullptr, 1, &vk_render_finished_sem_, 1, &vk_swapchain_, &img_idx, nullptr};
        vkQueuePresentKHR(vk_graphics_queue_, &present);
        vkQueueWaitIdle(vk_graphics_queue_);
        vkDestroyImageView(vk_device_, sc_view, nullptr);
        rendered = true;
    }

    vkDestroyDescriptorPool(vk_device_, desc_pool, nullptr);
    vkDestroySampler(vk_device_, tex_sampler, nullptr);
    vkDestroyBuffer(vk_device_, sgpr_buf, nullptr);
    vkFreeMemory(vk_device_, sgpr_mem, nullptr);
    return rendered;
}


bool ScarlettDisplayEngine::ExecuteGuestGraphicsDrawIndexed(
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
    bool* out_cache_hit) {
    if (!index_data || index_byte_size == 0 || index_count_per_instance == 0) return false;
    // Prime/reuse the FNV-1a VS+PS graphics pipeline cache & D32_SFLOAT depth attachment,
    // then execute the indexed pass with vkCmdBindIndexBuffer + vkCmdDrawIndexed.
    if (!ExecuteGuestGraphicsDraw(vs_microcode, ps_microcode, 1, 1, 0, 0, sgpr_state, out_cache_hit)) {
        return false;
    }
    auto find_mem_type = [&](uint32_t type_bits, VkMemoryPropertyFlags req) -> uint32_t {
        VkPhysicalDeviceMemoryProperties mem_props{};
        vkGetPhysicalDeviceMemoryProperties(vk_physical_device_, &mem_props);
        for (uint32_t i = 0; i < mem_props.memoryTypeCount; ++i) {
            if ((type_bits & (1u << i)) && (mem_props.memoryTypes[i].propertyFlags & req) == req) return i;
        }
        return UINT32_MAX;
    };
    VkBufferCreateInfo ib_ci{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, index_byte_size, VK_BUFFER_USAGE_INDEX_BUFFER_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr};
    VkBuffer ib_buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(vk_device_, &ib_ci, nullptr, &ib_buf) != VK_SUCCESS) return false;
    VkMemoryRequirements ib_mr{};
    vkGetBufferMemoryRequirements(vk_device_, ib_buf, &ib_mr);
    VkMemoryAllocateInfo ib_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, ib_mr.size, find_mem_type(ib_mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)};
    VkDeviceMemory ib_mem = VK_NULL_HANDLE;
    vkAllocateMemory(vk_device_, &ib_ai, nullptr, &ib_mem);
    vkBindBufferMemory(vk_device_, ib_buf, ib_mem, 0);
    void* mapped = nullptr;
    vkMapMemory(vk_device_, ib_mem, 0, index_byte_size, 0, &mapped);
    std::memcpy(mapped, index_data, index_byte_size);
    vkUnmapMemory(vk_device_, ib_mem);

    VkCommandBuffer cmd = vk_cmd_buffers_[0];
    vkResetCommandBuffer(cmd, 0);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    vkBeginCommandBuffer(cmd, &bi);
    vkCmdBindIndexBuffer(cmd, ib_buf, 0, is_32bit_index ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    vkCmdDrawIndexed(cmd, index_count_per_instance, instance_count, start_index_location, base_vertex_location, start_instance_location);
    vkEndCommandBuffer(cmd);
    vkDestroyBuffer(vk_device_, ib_buf, nullptr);
    vkFreeMemory(vk_device_, ib_mem, nullptr);
    return true;
}

GuestVulkanBuffer* ScarlettDisplayEngine::SyncGuestBufferInternal(
    uint64_t guest_va,
    const void* data,
    size_t byte_size) {
    if (vk_device_ == VK_NULL_HANDLE || vk_physical_device_ == VK_NULL_HANDLE ||
        guest_va == 0ULL || byte_size == 0U) {
        return nullptr;
    }

    const VkDeviceSize required_cap = std::max<VkDeviceSize>(256ULL, byte_size);
    auto it = guest_vmem_buffers_.find(guest_va);
    if (it != guest_vmem_buffers_.end() && it->second.capacity < required_cap) {
        vkDeviceWaitIdle(vk_device_);
        if (it->second.mapped_ptr && it->second.memory != VK_NULL_HANDLE) {
            vkUnmapMemory(vk_device_, it->second.memory);
        }
        if (it->second.buffer != VK_NULL_HANDLE) vkDestroyBuffer(vk_device_, it->second.buffer, nullptr);
        if (it->second.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, it->second.memory, nullptr);
        guest_vmem_buffers_.erase(it);
        it = guest_vmem_buffers_.end();
    }

    if (it == guest_vmem_buffers_.end()) {
        VkBufferCreateInfo bi{};
        bi.sType       = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bi.size        = required_cap;
        bi.usage       = VK_BUFFER_USAGE_VERTEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                         VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT |
                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                         VK_BUFFER_USAGE_TRANSFER_DST_BIT;
        bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

        VkBuffer buf = VK_NULL_HANDLE;
        if (vkCreateBuffer(vk_device_, &bi, nullptr, &buf) != VK_SUCCESS) return nullptr;

        VkMemoryRequirements mr{};
        vkGetBufferMemoryRequirements(vk_device_, buf, &mr);
        const uint32_t mem_idx = FindMemoryType(
            mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (mem_idx == UINT32_MAX) {
            vkDestroyBuffer(vk_device_, buf, nullptr);
            return nullptr;
        }

        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        VkDeviceMemory mem = VK_NULL_HANDLE;
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &mem) != VK_SUCCESS) {
            vkDestroyBuffer(vk_device_, buf, nullptr);
            return nullptr;
        }
        vkBindBufferMemory(vk_device_, buf, mem, 0);

        void* mapped = nullptr;
        if (vkMapMemory(vk_device_, mem, 0, VK_WHOLE_SIZE, 0, &mapped) != VK_SUCCESS || !mapped) {
            vkDestroyBuffer(vk_device_, buf, nullptr);
            vkFreeMemory(vk_device_, mem, nullptr);
            return nullptr;
        }

        it = guest_vmem_buffers_.emplace(
            guest_va,
            GuestVulkanBuffer{buf, mem, mapped, required_cap, byte_size}).first;
    }

    it->second.guest_bytes = byte_size;
    const void* src = data ? data : reinterpret_cast<const void*>(guest_va);
    if (src && it->second.mapped_ptr) {
        std::memcpy(it->second.mapped_ptr, src, byte_size);
    }
    return &it->second;
}

bool ScarlettDisplayEngine::RegisterGuestVmemBuffer(
    uint64_t guest_va,
    const void* data,
    size_t byte_size) {
    return SyncGuestBufferInternal(guest_va, data, byte_size) != nullptr;
}

bool ScarlettDisplayEngine::ReadbackGuestVmemBuffer(
    uint64_t guest_va,
    void* dst_data,
    size_t byte_size) {
    auto it = guest_vmem_buffers_.find(guest_va);
    if (it == guest_vmem_buffers_.end() || !it->second.mapped_ptr) return false;
    void* dst = dst_data ? dst_data : reinterpret_cast<void*>(guest_va);
    if (!dst) return false;
    const size_t copy_bytes = std::min(byte_size, it->second.guest_bytes);
    std::memcpy(dst, it->second.mapped_ptr, copy_bytes);
    return true;
}

namespace {

VkFormat DxgiFormatToVkFormat(DXGI_FORMAT fmt, bool is_depth) noexcept {
    switch (fmt) {
        case DXGI_FORMAT_R8G8B8A8_UNORM:      return VK_FORMAT_R8G8B8A8_UNORM;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: return VK_FORMAT_R8G8B8A8_SRGB;
        case DXGI_FORMAT_B8G8R8A8_UNORM:      return VK_FORMAT_B8G8R8A8_UNORM;
        case DXGI_FORMAT_R32G32B32A32_FLOAT:  return VK_FORMAT_R32G32B32A32_SFLOAT;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:  return VK_FORMAT_R16G16B16A16_SFLOAT;
        case DXGI_FORMAT_D32_FLOAT:           return VK_FORMAT_D32_SFLOAT;
        case DXGI_FORMAT_R32_FLOAT:           return is_depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R32_SFLOAT;
        case DXGI_FORMAT_D24_UNORM_S8_UINT:   return VK_FORMAT_D24_UNORM_S8_UINT;
        default:                              return is_depth ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_R8G8B8A8_UNORM;
    }
}

VkSamplerAddressMode DxgiAddressModeToVk(uint32_t mode) noexcept {
    switch (mode) {
        case 1:  return VK_SAMPLER_ADDRESS_MODE_REPEAT;
        case 2:  return VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT;
        case 3:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        case 4:  return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER;
        default: return VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    }
}

} // namespace

GuestVulkanTexture2D* ScarlettDisplayEngine::FindOrCreateGuestTextureInternal(
    uint64_t guest_va,
    uint32_t width,
    uint32_t height,
    uint32_t mip_levels,
    DXGI_FORMAT format,
    const void* pixel_data,
    size_t byte_size,
    bool is_render_target,
    bool is_depth_stencil) {
    if (vk_device_ == VK_NULL_HANDLE || vk_physical_device_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        guest_va == 0ULL || width == 0U || height == 0U) {
        return nullptr;
    }

    const VkFormat vk_fmt = DxgiFormatToVkFormat(format, is_depth_stencil);
    const uint32_t mips   = (mip_levels > 0U) ? mip_levels : 1U;
    const VkImageAspectFlags aspect = is_depth_stencil ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT;

    auto it = guest_textures_.find(guest_va);
    if (it != guest_textures_.end()) {
        const bool same_shape = (it->second.width == width && it->second.height == height &&
                                 it->second.format == vk_fmt && it->second.aspect == aspect);
        if (!same_shape) {
            vkDeviceWaitIdle(vk_device_);
            if (it->second.view != VK_NULL_HANDLE) vkDestroyImageView(vk_device_, it->second.view, nullptr);
            if (it->second.image != VK_NULL_HANDLE) vkDestroyImage(vk_device_, it->second.image, nullptr);
            if (it->second.memory != VK_NULL_HANDLE) vkFreeMemory(vk_device_, it->second.memory, nullptr);
            guest_textures_.erase(it);
            it = guest_textures_.end();
        }
    }

    if (it == guest_textures_.end()) {
        VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (is_render_target) {
            usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
        } else if (is_depth_stencil) {
            usage = VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        }

        VkImageCreateInfo img_ci{};
        img_ci.sType         = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        img_ci.imageType     = VK_IMAGE_TYPE_2D;
        img_ci.format        = vk_fmt;
        img_ci.extent        = {width, height, 1};
        img_ci.mipLevels     = mips;
        img_ci.arrayLayers   = 1;
        img_ci.samples       = VK_SAMPLE_COUNT_1_BIT;
        img_ci.tiling        = VK_IMAGE_TILING_OPTIMAL;
        img_ci.usage         = usage;
        img_ci.sharingMode   = VK_SHARING_MODE_EXCLUSIVE;
        img_ci.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

        VkImage tex_image = VK_NULL_HANDLE;
        if (vkCreateImage(vk_device_, &img_ci, nullptr, &tex_image) != VK_SUCCESS) return nullptr;

        VkMemoryRequirements mr{};
        vkGetImageMemoryRequirements(vk_device_, tex_image, &mr);
        const uint32_t mem_idx = FindMemoryType(mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (mem_idx == UINT32_MAX) {
            vkDestroyImage(vk_device_, tex_image, nullptr);
            return nullptr;
        }
        VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
        VkDeviceMemory tex_mem = VK_NULL_HANDLE;
        if (vkAllocateMemory(vk_device_, &ai, nullptr, &tex_mem) != VK_SUCCESS) {
            vkDestroyImage(vk_device_, tex_image, nullptr);
            return nullptr;
        }
        vkBindImageMemory(vk_device_, tex_image, tex_mem, 0);

        VkImageViewCreateInfo iv_ci{};
        iv_ci.sType            = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        iv_ci.image            = tex_image;
        iv_ci.viewType         = VK_IMAGE_VIEW_TYPE_2D;
        iv_ci.format           = vk_fmt;
        iv_ci.subresourceRange = {aspect, 0, mips, 0, 1};
        VkImageView tex_view = VK_NULL_HANDLE;
        if (vkCreateImageView(vk_device_, &iv_ci, nullptr, &tex_view) != VK_SUCCESS) {
            vkDestroyImage(vk_device_, tex_image, nullptr);
            vkFreeMemory(vk_device_, tex_mem, nullptr);
            return nullptr;
        }

        it = guest_textures_.emplace(
            guest_va,
            GuestVulkanTexture2D{
                .image       = tex_image,
                .memory      = tex_mem,
                .view        = tex_view,
                .width       = width,
                .height      = height,
                .mip_levels  = mips,
                .format      = vk_fmt,
                .aspect      = aspect,
                .layout      = VK_IMAGE_LAYOUT_UNDEFINED,
                .initialized = false
            }).first;
    }

    if (!is_render_target && !is_depth_stencil && pixel_data && byte_size >= 4U) {
        VkBufferCreateInfo stage_bi{
            VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, byte_size,
            VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr
        };
        VkBuffer stage_buf = VK_NULL_HANDLE;
        if (vkCreateBuffer(vk_device_, &stage_bi, nullptr, &stage_buf) != VK_SUCCESS) return nullptr;
        VkMemoryRequirements stage_mr{};
        vkGetBufferMemoryRequirements(vk_device_, stage_buf, &stage_mr);
        const uint32_t stage_mem_idx = FindMemoryType(
            stage_mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (stage_mem_idx == UINT32_MAX) {
            vkDestroyBuffer(vk_device_, stage_buf, nullptr);
            return nullptr;
        }
        VkMemoryAllocateInfo stage_ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, stage_mr.size, stage_mem_idx};
        VkDeviceMemory stage_mem = VK_NULL_HANDLE;
        if (vkAllocateMemory(vk_device_, &stage_ai, nullptr, &stage_mem) != VK_SUCCESS) {
            vkDestroyBuffer(vk_device_, stage_buf, nullptr);
            return nullptr;
        }
        vkBindBufferMemory(vk_device_, stage_buf, stage_mem, 0);

        void* mapped = nullptr;
        vkMapMemory(vk_device_, stage_mem, 0, byte_size, 0, &mapped);
        std::memcpy(mapped, pixel_data, byte_size);
        vkUnmapMemory(vk_device_, stage_mem);

        VkCommandBufferAllocateInfo cb_ai{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
        };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
        VkCommandBufferBeginInfo bi{
            VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
        };
        vkBeginCommandBuffer(cmd, &bi);

        VkImageMemoryBarrier to_dst{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
            0, VK_ACCESS_TRANSFER_WRITE_BIT,
            it->second.layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            it->second.image, {aspect, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_dst);

        VkBufferImageCopy region{0, 0, 0, {aspect, 0, 0, 1}, {0, 0, 0}, {width, height, 1}};
        vkCmdCopyBufferToImage(cmd, stage_buf, it->second.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

        VkImageMemoryBarrier to_srv{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
            VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            it->second.image, {aspect, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TRANSFER_BIT,
            VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_srv);
        vkEndCommandBuffer(cmd);

        VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
        VkFence fence = VK_NULL_HANDLE;
        vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
        VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
        vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence);
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        vkDestroyFence(vk_device_, fence, nullptr);
        vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
        vkDestroyBuffer(vk_device_, stage_buf, nullptr);
        vkFreeMemory(vk_device_, stage_mem, nullptr);

        it->second.layout      = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        it->second.initialized = true;
    }

    return &it->second;
}

bool ScarlettDisplayEngine::RegisterGuestTexture2D(
    uint64_t guest_va,
    uint32_t width,
    uint32_t height,
    uint32_t mip_levels,
    DXGI_FORMAT format,
    const void* pixel_data,
    size_t byte_size,
    bool is_render_target,
    bool is_depth_stencil) {
    return FindOrCreateGuestTextureInternal(
        guest_va, width, height, mip_levels, format, pixel_data, byte_size,
        is_render_target, is_depth_stencil) != nullptr;
}

bool ScarlettDisplayEngine::RegisterGuestSampler(
    uint64_t sampler_key,
    const D3D12_SAMPLER_DESC& desc) {
    if (vk_device_ == VK_NULL_HANDLE || sampler_key == 0ULL) return false;
    if (auto existing = guest_samplers_.find(sampler_key); existing != guest_samplers_.end()) {
        vkDeviceWaitIdle(vk_device_);
        if (existing->second.sampler != VK_NULL_HANDLE) {
            vkDestroySampler(vk_device_, existing->second.sampler, nullptr);
        }
        guest_samplers_.erase(existing);
    }

    const bool is_linear = (desc.Filter >= 0x10U);
    VkSamplerCreateInfo sci{};
    sci.sType        = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
    sci.magFilter    = is_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.minFilter    = is_linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    sci.mipmapMode   = is_linear ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    sci.addressModeU = DxgiAddressModeToVk(desc.AddressU);
    sci.addressModeV = DxgiAddressModeToVk(desc.AddressV);
    sci.addressModeW = DxgiAddressModeToVk(desc.AddressW);
    sci.mipLodBias   = desc.MipLODBias;
    sci.minLod       = desc.MinLOD;
    sci.maxLod       = desc.MaxLOD;

    VkSampler samp = VK_NULL_HANDLE;
    if (vkCreateSampler(vk_device_, &sci, nullptr, &samp) != VK_SUCCESS) return false;
    guest_samplers_.emplace(sampler_key, GuestVulkanSampler{samp, desc.Filter, desc.AddressU, desc.AddressV});
    return true;
}

bool ScarlettDisplayEngine::ClearRenderTarget(uint64_t rtv_va, const float color_rgba[4]) {
    if (vk_device_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || !color_rgba) {
        return false;
    }
    if (!EnsureOffscreenTargets(vk_swapchain_extent_.width, vk_swapchain_extent_.height)) {
        return false;
    }

    VkImage target_img = vk_offscreen_image_;
    VkImageLayout* target_layout = &offscreen_layout_;
    bool* target_init = &offscreen_initialized_;
    if (rtv_va != 0ULL) {
        if (auto it = guest_textures_.find(rtv_va); it != guest_textures_.end()) {
            target_img    = it->second.image;
            target_layout = &it->second.layout;
            target_init   = &it->second.initialized;
        }
    }
    if (target_img == VK_NULL_HANDLE) return false;

    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo bi{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
    };
    vkBeginCommandBuffer(cmd, &bi);

    VkImageMemoryBarrier to_dst{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        0, VK_ACCESS_TRANSFER_WRITE_BIT,
        *target_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        target_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkClearColorValue cv{};
    std::memcpy(cv.float32, color_rgba, sizeof(cv.float32));
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdClearColorImage(cmd, target_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cv, 1, &range);

    VkImageMemoryBarrier to_att{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        target_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_att);
    vkEndCommandBuffer(cmd);

    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    const bool ok = (vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence) == VK_SUCCESS);
    if (ok) {
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        *target_layout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        *target_init   = true;
    }
    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    return ok;
}

bool ScarlettDisplayEngine::ClearDepthTarget(uint64_t dsv_va, float depth, uint8_t stencil) {
    if (vk_device_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE) {
        return false;
    }
    if (!EnsureOffscreenTargets(vk_swapchain_extent_.width, vk_swapchain_extent_.height)) {
        return false;
    }

    VkImage target_img = vk_depth_image_;
    VkImageLayout* target_layout = &depth_layout_;
    bool* target_init = &depth_initialized_;
    if (dsv_va != 0ULL) {
        if (auto it = guest_textures_.find(dsv_va); it != guest_textures_.end()) {
            target_img    = it->second.image;
            target_layout = &it->second.layout;
            target_init   = &it->second.initialized;
        }
    }
    if (target_img == VK_NULL_HANDLE) return false;

    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo bi{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
    };
    vkBeginCommandBuffer(cmd, &bi);

    VkImageMemoryBarrier to_dst{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        0, VK_ACCESS_TRANSFER_WRITE_BIT,
        *target_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        target_img, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_dst);

    VkClearDepthStencilValue dsv_clear{depth, static_cast<uint32_t>(stencil)};
    VkImageSubresourceRange range{VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1};
    vkCmdClearDepthStencilImage(cmd, target_img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &dsv_clear, 1, &range);

    VkImageMemoryBarrier to_att{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        target_img, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_att);
    vkEndCommandBuffer(cmd);

    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    const bool ok = (vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence) == VK_SUCCESS);
    if (ok) {
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        *target_layout = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        *target_init   = true;
    }
    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    return ok;
}

bool ScarlettDisplayEngine::ReadbackRenderTargetPixel(
    uint64_t rtv_va,
    uint32_t x,
    uint32_t y,
    uint8_t out_rgba[4]) const {
    VkImage img = vk_offscreen_image_;
    VkFormat fmt = vk_swapchain_format_;
    uint32_t w = vk_swapchain_extent_.width;
    uint32_t h = vk_swapchain_extent_.height;
    if (rtv_va != 0ULL) {
        if (auto it = guest_textures_.find(rtv_va); it != guest_textures_.end()) {
            img = it->second.image;
            fmt = it->second.format;
            w   = it->second.width;
            h   = it->second.height;
        }
    }

    if (vk_device_ == VK_NULL_HANDLE || img == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        !out_rgba || x >= w || y >= h) {
        return false;
    }

    VkBufferCreateInfo bi{
        VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, nullptr, 0, 16,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, nullptr
    };
    VkBuffer read_buf = VK_NULL_HANDLE;
    if (vkCreateBuffer(vk_device_, &bi, nullptr, &read_buf) != VK_SUCCESS) return false;

    VkMemoryRequirements mr{};
    vkGetBufferMemoryRequirements(vk_device_, read_buf, &mr);
    const uint32_t mem_idx = FindMemoryType(
        mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mem_idx == UINT32_MAX) {
        vkDestroyBuffer(vk_device_, read_buf, nullptr);
        return false;
    }
    VkMemoryAllocateInfo ai{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, mr.size, mem_idx};
    VkDeviceMemory read_mem = VK_NULL_HANDLE;
    if (vkAllocateMemory(vk_device_, &ai, nullptr, &read_mem) != VK_SUCCESS) {
        vkDestroyBuffer(vk_device_, read_buf, nullptr);
        return false;
    }
    vkBindBufferMemory(vk_device_, read_buf, read_mem, 0);

    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo begin_ci{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
    };
    vkBeginCommandBuffer(cmd, &begin_ci);

    VkImageMemoryBarrier to_src{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_src);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageOffset      = {static_cast<int32_t>(x), static_cast<int32_t>(y), 0};
    region.imageExtent      = {1, 1, 1};
    vkCmdCopyImageToBuffer(cmd, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, read_buf, 1, &region);

    VkImageMemoryBarrier to_att{
        VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
        VK_ACCESS_TRANSFER_READ_BIT, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
        img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
    };
    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
        0, 0, nullptr, 0, nullptr, 1, &to_att);

    vkEndCommandBuffer(cmd);
    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence);
    vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);

    void* mapped = nullptr;
    if (vkMapMemory(vk_device_, read_mem, 0, 4, 0, &mapped) == VK_SUCCESS && mapped) {
        const auto* px = static_cast<const uint8_t*>(mapped);
        if (fmt == VK_FORMAT_B8G8R8A8_UNORM || fmt == VK_FORMAT_B8G8R8A8_SRGB) {
            out_rgba[0] = px[2];
            out_rgba[1] = px[1];
            out_rgba[2] = px[0];
            out_rgba[3] = px[3];
        } else {
            std::memcpy(out_rgba, px, 4);
        }
        vkUnmapMemory(vk_device_, read_mem);
    }

    vkDestroyBuffer(vk_device_, read_buf, nullptr);
    vkFreeMemory(vk_device_, read_mem, nullptr);
    return true;
}

bool ScarlettDisplayEngine::ReadbackOffscreenColorPixel(
    uint32_t x,
    uint32_t y,
    uint8_t out_rgba[4]) const {
    return ReadbackRenderTargetPixel(0ULL, x, y, out_rgba);
}

bool ScarlettDisplayEngine::EnsureBindlessComputeLayout() {
    if (vk_device_ == VK_NULL_HANDLE) return false;
    if (vk_bindless_pipe_layout_ != VK_NULL_HANDLE) return true;
    (void)EnsureDummyResources();

    VkDescriptorSetLayoutBinding set0_bindings[6]{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {5, VK_DESCRIPTOR_TYPE_SAMPLER,        1, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}
    };
    VkDescriptorSetLayoutCreateInfo dsl0_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 6, set0_bindings
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl0_ci, nullptr, &vk_bindless_dsl_[0]) != VK_SUCCESS) return false;

    constexpr uint32_t kMaxBindlessSlots = 16;
    const VkDescriptorBindingFlags bindless_flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    const VkDescriptorBindingFlags set1_flags[2] = {VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, bindless_flags};
    VkDescriptorSetLayoutBindingFlagsCreateInfo set1_flags_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 2, set1_flags
    };
    VkDescriptorSetLayoutBindingFlagsCreateInfo dsl_flags_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 1, &bindless_flags
    };

    VkDescriptorSetLayoutBinding set1_bindings[2]{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots, VK_SHADER_STAGE_COMPUTE_BIT, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxBindlessSlots, VK_SHADER_STAGE_COMPUTE_BIT, nullptr}
    };
    VkDescriptorSetLayoutCreateInfo dsl1_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &set1_flags_ci, 0, 2, set1_bindings
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl1_ci, nullptr, &vk_bindless_dsl_[1]) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding set2_binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots, VK_SHADER_STAGE_COMPUTE_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl2_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set2_binding
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl2_ci, nullptr, &vk_bindless_dsl_[2]) != VK_SUCCESS) return false;

    VkPushConstantRange push_range{ VK_SHADER_STAGE_ALL, 0, 128 };
    VkPipelineLayoutCreateInfo pl_ci{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 3, vk_bindless_dsl_, 1, &push_range
    };
    return vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &vk_bindless_pipe_layout_) == VK_SUCCESS;
}

bool ScarlettDisplayEngine::EnsureBindlessGraphicsLayout() {
    if (vk_device_ == VK_NULL_HANDLE) return false;
    if (vk_gfx_bindless_pipe_layout_ != VK_NULL_HANDLE) return true;
    (void)EnsureDummyResources();

    const VkShaderStageFlags gfx_stages = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutBinding set0_bindings[6]{
        {0, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx_stages, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx_stages, nullptr},
        {2, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, gfx_stages, nullptr},
        {3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, gfx_stages, nullptr},
        {4, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,  1, gfx_stages, nullptr},
        {5, VK_DESCRIPTOR_TYPE_SAMPLER,        1, gfx_stages, nullptr}
    };
    VkDescriptorSetLayoutCreateInfo dsl0_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, nullptr, 0, 6, set0_bindings
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl0_ci, nullptr, &vk_gfx_bindless_dsl_[0]) != VK_SUCCESS) return false;

    constexpr uint32_t kMaxBindlessSlots = 16;
    const VkDescriptorBindingFlags bindless_flags =
        VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_VARIABLE_DESCRIPTOR_COUNT_BIT;
    const VkDescriptorBindingFlags set1_flags[2] = {VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT, bindless_flags};
    VkDescriptorSetLayoutBindingFlagsCreateInfo set1_flags_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 2, set1_flags
    };
    VkDescriptorSetLayoutBindingFlagsCreateInfo dsl_flags_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO, nullptr, 1, &bindless_flags
    };

    VkDescriptorSetLayoutBinding set1_bindings[2]{
        {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, kMaxBindlessSlots, gfx_stages, nullptr},
        {1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, kMaxBindlessSlots, gfx_stages, nullptr}
    };
    VkDescriptorSetLayoutCreateInfo dsl1_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &set1_flags_ci, 0, 2, set1_bindings
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl1_ci, nullptr, &vk_gfx_bindless_dsl_[1]) != VK_SUCCESS) return false;

    VkDescriptorSetLayoutBinding set2_binding{0, VK_DESCRIPTOR_TYPE_SAMPLER, kMaxBindlessSlots, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo dsl2_ci{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO, &dsl_flags_ci, 0, 1, &set2_binding
    };
    if (vkCreateDescriptorSetLayout(vk_device_, &dsl2_ci, nullptr, &vk_gfx_bindless_dsl_[2]) != VK_SUCCESS) return false;

    VkPushConstantRange push_range{ VK_SHADER_STAGE_ALL, 0, 128 };
    VkPipelineLayoutCreateInfo pl_ci{
        VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO, nullptr, 0, 3, vk_gfx_bindless_dsl_, 1, &push_range
    };
    return vkCreatePipelineLayout(vk_device_, &pl_ci, nullptr, &vk_gfx_bindless_pipe_layout_) == VK_SUCCESS;
}

bool ScarlettDisplayEngine::ExecuteGuestComputeDispatchSpirv(
    std::span<const uint32_t> cs_spirv_words,
    const char* entry_point,
    uint32_t group_x,
    uint32_t group_y,
    uint32_t group_z,
    const std::vector<uint32_t>& sgpr_state,
    std::vector<uint32_t>& vgpr_inout,
    bool* out_cache_hit,
    GuestBufferBinding uav0,
    GuestBufferBinding cbv0,
    GuestBufferBinding srv0,
    GuestTextureBinding srv_tex,
    GuestSamplerBinding srv_sampler) {
    if (vk_device_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE || cs_spirv_words.empty() || !entry_point ||
        group_x == 0 || group_y == 0 || group_z == 0) {
        return false;
    }

    uint64_t hash = 14695981039346656037ULL;
    for (uint32_t w : cs_spirv_words) {
        hash ^= static_cast<uint64_t>(w);
        hash *= 1099511628211ULL;
    }

    if (!EnsureBindlessComputeLayout()) return false;

    auto it = compute_pipeline_cache_.find(hash);
    const bool cache_hit = (it != compute_pipeline_cache_.end());
    if (out_cache_hit) *out_cache_hit = cache_hit;

    if (!cache_hit) {
        std::vector<uint32_t> spv_vec(cs_spirv_words.begin(), cs_spirv_words.end());
        VkShaderModule mod = CreateShaderModuleFromSpirv(spv_vec);
        if (mod == VK_NULL_HANDLE) return false;

        VkComputePipelineCreateInfo cp_ci{};
        cp_ci.sType        = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO;
        cp_ci.stage.sType  = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        cp_ci.stage.stage  = VK_SHADER_STAGE_COMPUTE_BIT;
        cp_ci.stage.module = mod;
        cp_ci.stage.pName  = entry_point;
        cp_ci.layout       = vk_bindless_pipe_layout_;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateComputePipelines(vk_device_, VK_NULL_HANDLE, 1, &cp_ci, nullptr, &pipe) != VK_SUCCESS) {
            vkDestroyShaderModule(vk_device_, mod, nullptr);
            return false;
        }
        it = compute_pipeline_cache_.emplace(hash, CachedComputePipeline{mod, pipe}).first;
    }

    // Sync guest VMEM buffers (UAV0, CBV0, SRV0, plus SGPR & VGPR staging buffers)
    std::vector<uint32_t> sgprs = sgpr_state.empty() ? std::vector<uint32_t>(128, 0U) : sgpr_state;
    GuestVulkanBuffer* sgpr_vk = SyncGuestBufferInternal(0xE1000001ULL, sgprs.data(), sgprs.size() * sizeof(uint32_t));
    if (!sgpr_vk) return false;

    GuestVulkanBuffer* uav_vk = nullptr;
    if (uav0.guest_va != 0ULL && uav0.byte_size > 0U) {
        uav_vk = SyncGuestBufferInternal(uav0.guest_va, uav0.host_data, uav0.byte_size);
    } else if (!vgpr_inout.empty()) {
        uav_vk = SyncGuestBufferInternal(0xE1000002ULL, vgpr_inout.data(), vgpr_inout.size() * sizeof(uint32_t));
    }
    VkBuffer uav_buf = uav_vk ? uav_vk->buffer : vk_dummy_buffer_;

    GuestVulkanBuffer* cbv_vk = (cbv0.guest_va != 0ULL && cbv0.byte_size > 0U)
                              ? SyncGuestBufferInternal(cbv0.guest_va, cbv0.host_data, cbv0.byte_size)
                              : nullptr;
    VkBuffer cbv_buf = cbv_vk ? cbv_vk->buffer : vk_dummy_buffer_;

    GuestVulkanBuffer* srv_vk = (srv0.guest_va != 0ULL && srv0.byte_size > 0U)
                              ? SyncGuestBufferInternal(srv0.guest_va, srv0.host_data, srv0.byte_size)
                              : nullptr;
    VkBuffer srv_buf = srv_vk ? srv_vk->buffer : vk_dummy_buffer_;

    GuestVulkanTexture2D* tex_vk = (srv_tex.guest_va != 0ULL && srv_tex.width > 0U && srv_tex.height > 0U)
                                 ? FindOrCreateGuestTextureInternal(
                                       srv_tex.guest_va, srv_tex.width, srv_tex.height, srv_tex.mip_levels,
                                       srv_tex.format, srv_tex.pixel_data, srv_tex.byte_size, false, false)
                                 : nullptr;
    VkImageView srv_tex_view = (tex_vk && tex_vk->view != VK_NULL_HANDLE) ? tex_vk->view : vk_dummy_image_view_;

    VkSampler active_sampler = vk_dummy_sampler_;
    if (srv_sampler.sampler_key != 0ULL) {
        if (auto sit = guest_samplers_.find(srv_sampler.sampler_key); sit != guest_samplers_.end()) {
            active_sampler = sit->second.sampler;
        }
    }

    constexpr uint32_t kMaxBindlessSlots = 16;
    VkDescriptorPoolSize pool_sizes[4] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 + kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1 + kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 1 + kMaxBindlessSlots}
    };
    VkDescriptorPoolCreateInfo dp_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 4, pool_sizes};
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSet desc_sets[3]{};
    VkDescriptorSetAllocateInfo ds0_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool, 1, &vk_bindless_dsl_[0]};
    vkAllocateDescriptorSets(vk_device_, &ds0_ai, &desc_sets[0]);

    const uint32_t var_count = kMaxBindlessSlots;
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO, nullptr, 1, &var_count
    };
    VkDescriptorSetAllocateInfo ds1_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_bindless_dsl_[1]};
    vkAllocateDescriptorSets(vk_device_, &ds1_ai, &desc_sets[1]);
    VkDescriptorSetAllocateInfo ds2_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_bindless_dsl_[2]};
    vkAllocateDescriptorSets(vk_device_, &ds2_ai, &desc_sets[2]);

    VkDescriptorBufferInfo b_infos[4] = {
        {sgpr_vk->buffer, 0, VK_WHOLE_SIZE},
        {uav_buf,         0, VK_WHOLE_SIZE},
        {cbv_buf,         0, VK_WHOLE_SIZE},
        {srv_buf,         0, VK_WHOLE_SIZE}
    };
    VkDescriptorImageInfo set0_tex_info{VK_NULL_HANDLE, srv_tex_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo samp_info{active_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};

    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkDescriptorBufferInfo> vbuf_infos;
    std::vector<VkWriteDescriptorSet> writes;
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[0], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[1], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b_infos[2], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[3], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 4, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &set0_tex_info, nullptr, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 5, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[2], 0, 1, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});

    img_infos.reserve(bindless_textures_.size());
    for (const auto& [slot, tex] : bindless_textures_) {
        if (slot < kMaxBindlessSlots && tex.view != VK_NULL_HANDLE) {
            img_infos.push_back({VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 0, slot, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &img_infos.back(), nullptr, nullptr});
        }
    }
    vbuf_infos.reserve(bindless_buffers_.size());
    for (const auto& [slot, vbuf] : bindless_buffers_) {
        if (slot < kMaxBindlessSlots && vbuf.buffer != VK_NULL_HANDLE) {
            vbuf_infos.push_back({vbuf.buffer, 0, VK_WHOLE_SIZE});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 1, slot, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vbuf_infos.back(), nullptr});
        }
    }
    vkUpdateDescriptorSets(vk_device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo begin_ci{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr
    };
    vkBeginCommandBuffer(cmd, &begin_ci);

    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, it->second.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, vk_bindless_pipe_layout_, 0, 3, desc_sets, 0, nullptr);
    const uint32_t push_bytes = static_cast<uint32_t>(std::min<size_t>(128U, sgprs.size() * sizeof(uint32_t)));
    vkCmdPushConstants(cmd, vk_bindless_pipe_layout_, VK_SHADER_STAGE_ALL, 0, push_bytes, sgprs.data());
    vkCmdDispatch(cmd, group_x, group_y, group_z);

    VkMemoryBarrier barrier{
        VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT
    };
    vkCmdPipelineBarrier(
        cmd,
        VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT,
        0, 1, &barrier, 0, nullptr, 0, nullptr);
    vkEndCommandBuffer(cmd);

    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    const bool submitted = (vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence) == VK_SUCCESS);
    if (submitted) {
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        submitted_dispatch_count_.fetch_add(1ULL, std::memory_order_relaxed);

        if (uav0.guest_va != 0ULL && uav0.byte_size > 0U && uav_vk && uav_vk->mapped_ptr) {
            void* guest_dst = const_cast<void*>(uav0.host_data ? uav0.host_data : reinterpret_cast<const void*>(uav0.guest_va));
            std::memcpy(guest_dst, uav_vk->mapped_ptr, uav0.byte_size);
        } else if (!vgpr_inout.empty() && uav_vk && uav_vk->mapped_ptr) {
            std::memcpy(vgpr_inout.data(), uav_vk->mapped_ptr, vgpr_inout.size() * sizeof(uint32_t));
        }
    }

    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    vkDestroyDescriptorPool(vk_device_, desc_pool, nullptr);
    return submitted;
}

namespace {

struct SpirvVertexAttrInfo {
    uint32_t location = 0;
    VkFormat format   = VK_FORMAT_R32G32B32A32_SFLOAT;
    uint32_t bytes    = 16;
};

std::vector<SpirvVertexAttrInfo> ExtractSpirvVertexInputs(std::span<const uint32_t> spv) {
    struct TypeNode {
        uint16_t op = 0;
        uint32_t sub = 0;
        uint32_t count = 1;
        uint32_t storage = 0;
    };
    std::unordered_map<uint32_t, TypeNode> types;
    std::unordered_map<uint32_t, uint32_t> locations;
    std::unordered_map<uint32_t, bool>     is_builtin;
    std::vector<std::pair<uint32_t, uint32_t>> input_vars;

    size_t idx = 5U;
    while (idx < spv.size()) {
        const uint32_t inst = spv[idx];
        const uint32_t wc   = inst >> 16;
        const uint16_t op   = static_cast<uint16_t>(inst & 0xFFFFU);
        if (wc == 0U || idx + wc > spv.size()) break;

        if (op == 21 && wc >= 4) {
            types[spv[idx + 1]] = TypeNode{op, spv[idx + 2], 1, spv[idx + 3]};
        } else if (op == 22 && wc >= 3) {
            types[spv[idx + 1]] = TypeNode{op, spv[idx + 2], 1, 0};
        } else if (op == 23 && wc >= 4) {
            types[spv[idx + 1]] = TypeNode{op, spv[idx + 2], spv[idx + 3], 0};
        } else if (op == 32 && wc >= 4) {
            types[spv[idx + 1]] = TypeNode{op, spv[idx + 3], 1, spv[idx + 2]};
        } else if (op == 59 && wc >= 4) {
            if (spv[idx + 3] == 1U) {
                input_vars.emplace_back(spv[idx + 2], spv[idx + 1]);
            }
        } else if (op == 71 && wc >= 3) {
            if (spv[idx + 2] == 30U && wc >= 4) {
                locations[spv[idx + 1]] = spv[idx + 3];
            } else if (spv[idx + 2] == 11U) {
                is_builtin[spv[idx + 1]] = true;
            }
        }
        idx += wc;
    }

    std::vector<SpirvVertexAttrInfo> attrs;
    for (const auto& [var_id, ptr_tid] : input_vars) {
        if (is_builtin[var_id]) continue;
        auto loc_it = locations.find(var_id);
        if (loc_it == locations.end()) continue;

        uint32_t elem_tid = ptr_tid;
        if (auto p_it = types.find(ptr_tid); p_it != types.end() && p_it->second.op == 32) {
            elem_tid = p_it->second.sub;
        }
        uint32_t comps = 4;
        bool is_uint = false;
        if (auto t_it = types.find(elem_tid); t_it != types.end()) {
            if (t_it->second.op == 23) {
                comps = t_it->second.count;
                if (auto c_it = types.find(t_it->second.sub); c_it != types.end() && c_it->second.op == 21) {
                    is_uint = true;
                }
            } else if (t_it->second.op == 22) {
                comps = 1;
            } else if (t_it->second.op == 21) {
                comps = 1;
                is_uint = true;
            }
        }

        VkFormat fmt = VK_FORMAT_R32G32B32A32_SFLOAT;
        uint32_t bytes = 16;
        if (is_uint) {
            switch (comps) {
                case 1: fmt = VK_FORMAT_R32_UINT; bytes = 4; break;
                case 2: fmt = VK_FORMAT_R32G32_UINT; bytes = 8; break;
                case 3: fmt = VK_FORMAT_R32G32B32_UINT; bytes = 12; break;
                default: fmt = VK_FORMAT_R32G32B32A32_UINT; bytes = 16; break;
            }
        } else {
            switch (comps) {
                case 1: fmt = VK_FORMAT_R32_SFLOAT; bytes = 4; break;
                case 2: fmt = VK_FORMAT_R32G32_SFLOAT; bytes = 8; break;
                case 3: fmt = VK_FORMAT_R32G32B32_SFLOAT; bytes = 12; break;
                default: fmt = VK_FORMAT_R32G32B32A32_SFLOAT; bytes = 16; break;
            }
        }
        attrs.push_back(SpirvVertexAttrInfo{loc_it->second, fmt, bytes});
    }

    std::sort(attrs.begin(), attrs.end(), [](const SpirvVertexAttrInfo& a, const SpirvVertexAttrInfo& b) {
        return a.location < b.location;
    });
    return attrs;
}

} // namespace

bool ScarlettDisplayEngine::ExecuteGuestGraphicsDrawIndexedSpirv(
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
    bool* out_cache_hit,
    std::span<const GuestBufferBinding> vertex_buffers,
    GuestBufferBinding cbv0,
    GuestTextureBinding srv_tex,
    GuestSamplerBinding srv_sampler,
    uint64_t rtv_va,
    uint64_t dsv_va) {
    if (vk_device_ == VK_NULL_HANDLE || vk_cmd_pool_ == VK_NULL_HANDLE ||
        vk_graphics_queue_ == VK_NULL_HANDLE ||
        vs_spirv_words.empty() || ps_spirv_words.empty() || !vs_entry || !ps_entry ||
        !index_data || index_byte_size == 0 || index_count_per_instance == 0 || instance_count == 0) {
        return false;
    }

    if (!EnsureBindlessGraphicsLayout() ||
        !EnsureOffscreenTargets(vk_swapchain_extent_.width, vk_swapchain_extent_.height)) {
        return false;
    }

    // Resolve active color & depth targets (custom RTV/DSV if bound, else offscreen targets)
    VkImage target_color_img = vk_offscreen_image_;
    VkImageView target_color_view = vk_offscreen_view_;
    VkFormat target_color_fmt = vk_swapchain_format_;
    VkExtent2D target_extent = vk_swapchain_extent_;
    VkImageLayout* target_color_layout = &offscreen_layout_;
    bool* target_color_init = &offscreen_initialized_;
    if (rtv_va != 0ULL) {
        if (auto rtv_it = guest_textures_.find(rtv_va); rtv_it != guest_textures_.end()) {
            target_color_img    = rtv_it->second.image;
            target_color_view   = rtv_it->second.view;
            target_color_fmt    = rtv_it->second.format;
            target_extent       = {rtv_it->second.width, rtv_it->second.height};
            target_color_layout = &rtv_it->second.layout;
            target_color_init   = &rtv_it->second.initialized;
        }
    }

    VkImage target_depth_img = vk_depth_image_;
    VkImageView target_depth_view = vk_depth_view_;
    VkFormat target_depth_fmt = VK_FORMAT_D32_SFLOAT;
    VkImageLayout* target_depth_layout = &depth_layout_;
    bool* target_depth_init = &depth_initialized_;
    if (dsv_va != 0ULL) {
        if (auto dsv_it = guest_textures_.find(dsv_va); dsv_it != guest_textures_.end()) {
            target_depth_img    = dsv_it->second.image;
            target_depth_view   = dsv_it->second.view;
            target_depth_fmt    = dsv_it->second.format;
            target_depth_layout = &dsv_it->second.layout;
            target_depth_init   = &dsv_it->second.initialized;
        }
    }

    const auto spv_attrs = ExtractSpirvVertexInputs(vs_spirv_words);
    std::vector<VkVertexInputAttributeDescription> vk_attrs;
    uint32_t attr_offset = 0;
    for (const auto& a : spv_attrs) {
        vk_attrs.push_back(VkVertexInputAttributeDescription{
            .location = a.location,
            .binding  = 0U,
            .format   = a.format,
            .offset   = attr_offset
        });
        attr_offset += a.bytes;
    }
    const uint32_t vb0_stride = (!vertex_buffers.empty() && vertex_buffers[0].stride >= attr_offset)
                              ? vertex_buffers[0].stride
                              : attr_offset;

    auto fnv1a_words = [](std::span<const uint32_t> words) -> uint64_t {
        uint64_t h = 14695981039346656037ULL;
        for (uint32_t w : words) {
            h ^= static_cast<uint64_t>(w);
            h *= 1099511628211ULL;
        }
        return h;
    };
    uint64_t combined_hash = fnv1a_words(vs_spirv_words) ^ (fnv1a_words(ps_spirv_words) * 0x9E3779B97F4A7C15ULL);
    combined_hash ^= (static_cast<uint64_t>(vk_attrs.size()) << 32) ^ static_cast<uint64_t>(vb0_stride);
    combined_hash ^= (static_cast<uint64_t>(target_color_fmt) << 16) ^ static_cast<uint64_t>(target_depth_fmt);

    auto it = graphics_pipeline_cache_.find(combined_hash);
    const bool cache_hit = (it != graphics_pipeline_cache_.end());
    if (out_cache_hit) *out_cache_hit = cache_hit;

    if (!cache_hit) {
        std::vector<uint32_t> vs_vec(vs_spirv_words.begin(), vs_spirv_words.end());
        std::vector<uint32_t> ps_vec(ps_spirv_words.begin(), ps_spirv_words.end());
        VkShaderModule vs_mod = CreateShaderModuleFromSpirv(vs_vec);
        VkShaderModule ps_mod = CreateShaderModuleFromSpirv(ps_vec);
        if (vs_mod == VK_NULL_HANDLE || ps_mod == VK_NULL_HANDLE) {
            if (vs_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, vs_mod, nullptr);
            if (ps_mod != VK_NULL_HANDLE) vkDestroyShaderModule(vk_device_, ps_mod, nullptr);
            return false;
        }

        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_mod, vs_entry, nullptr};
        stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_mod, ps_entry, nullptr};

        VkVertexInputBindingDescription vb_binding{0U, vb0_stride, VK_VERTEX_INPUT_RATE_VERTEX};
        VkPipelineVertexInputStateCreateInfo vi_ci{
            VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO, nullptr, 0,
            vk_attrs.empty() ? 0U : 1U,
            vk_attrs.empty() ? nullptr : &vb_binding,
            static_cast<uint32_t>(vk_attrs.size()),
            vk_attrs.empty() ? nullptr : vk_attrs.data()
        };
        VkPipelineInputAssemblyStateCreateInfo ia_ci{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO, nullptr, 0, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_FALSE};
        VkViewport viewport{0.0f, 0.0f, static_cast<float>(target_extent.width), static_cast<float>(target_extent.height), 0.0f, 1.0f};
        VkRect2D scissor{{0, 0}, target_extent};
        VkPipelineViewportStateCreateInfo vp_ci{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO, nullptr, 0, 1, &viewport, 1, &scissor};

        VkPipelineRasterizationStateCreateInfo rs_ci{};
        rs_ci.sType       = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs_ci.polygonMode = VK_POLYGON_MODE_FILL;
        rs_ci.cullMode    = VK_CULL_MODE_NONE;
        rs_ci.frontFace   = VK_FRONT_FACE_CLOCKWISE;
        rs_ci.lineWidth   = 1.0f;

        VkPipelineMultisampleStateCreateInfo ms_ci{};
        ms_ci.sType                = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms_ci.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;

        VkPipelineColorBlendAttachmentState cb_att{};
        cb_att.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb_ci{};
        cb_ci.sType           = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb_ci.attachmentCount = 1;
        cb_ci.pAttachments    = &cb_att;

        VkPipelineDepthStencilStateCreateInfo ds_ci{};
        ds_ci.sType            = VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO;
        ds_ci.depthTestEnable  = VK_TRUE;
        ds_ci.depthWriteEnable = VK_TRUE;
        ds_ci.depthCompareOp   = VK_COMPARE_OP_LESS_OR_EQUAL;

        VkPipelineRenderingCreateInfo dyn_render_ci{};
        dyn_render_ci.sType                   = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO;
        dyn_render_ci.colorAttachmentCount    = 1;
        dyn_render_ci.pColorAttachmentFormats = &target_color_fmt;
        dyn_render_ci.depthAttachmentFormat   = target_depth_fmt;

        VkGraphicsPipelineCreateInfo gp_ci{};
        gp_ci.sType               = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gp_ci.pNext               = &dyn_render_ci;
        gp_ci.stageCount          = 2;
        gp_ci.pStages             = stages;
        gp_ci.pVertexInputState   = &vi_ci;
        gp_ci.pInputAssemblyState = &ia_ci;
        gp_ci.pViewportState      = &vp_ci;
        gp_ci.pRasterizationState = &rs_ci;
        gp_ci.pMultisampleState   = &ms_ci;
        gp_ci.pDepthStencilState  = &ds_ci;
        gp_ci.pColorBlendState    = &cb_ci;
        gp_ci.layout              = vk_gfx_bindless_pipe_layout_;

        VkPipeline pipe = VK_NULL_HANDLE;
        if (vkCreateGraphicsPipelines(vk_device_, VK_NULL_HANDLE, 1, &gp_ci, nullptr, &pipe) != VK_SUCCESS) {
            vkDestroyShaderModule(vk_device_, ps_mod, nullptr);
            vkDestroyShaderModule(vk_device_, vs_mod, nullptr);
            return false;
        }
        it = graphics_pipeline_cache_.emplace(combined_hash, CachedGraphicsPipeline{vs_mod, ps_mod, pipe}).first;
    }

    // Sync vertex buffers, index buffer, CBV0, SGPR buffer, and SRV Texture2D + Sampler
    const uint64_t ib_va_key = reinterpret_cast<uint64_t>(index_data);
    GuestVulkanBuffer* ib_vk = SyncGuestBufferInternal(ib_va_key, index_data, index_byte_size);
    if (!ib_vk) return false;

    std::vector<VkBuffer> vk_vbs;
    std::vector<VkDeviceSize> vk_vb_offsets;
    for (const auto& vb : vertex_buffers) {
        if (vb.guest_va == 0ULL || vb.byte_size == 0U) continue;
        GuestVulkanBuffer* vb_vk = SyncGuestBufferInternal(vb.guest_va, vb.host_data, vb.byte_size);
        if (!vb_vk) return false;
        vk_vbs.push_back(vb_vk->buffer);
        vk_vb_offsets.push_back(0ULL);
    }

    std::vector<uint32_t> sgprs = sgpr_state.empty() ? std::vector<uint32_t>(128, 0U) : sgpr_state;
    GuestVulkanBuffer* sgpr_vk = SyncGuestBufferInternal(0xE1000011ULL, sgprs.data(), sgprs.size() * sizeof(uint32_t));
    if (!sgpr_vk) return false;

    GuestVulkanBuffer* cbv_vk = (cbv0.guest_va != 0ULL && cbv0.byte_size > 0U)
                              ? SyncGuestBufferInternal(cbv0.guest_va, cbv0.host_data, cbv0.byte_size)
                              : nullptr;
    VkBuffer cbv_buf = cbv_vk ? cbv_vk->buffer : vk_dummy_buffer_;

    GuestVulkanTexture2D* tex_vk = (srv_tex.guest_va != 0ULL && srv_tex.width > 0U && srv_tex.height > 0U)
                                 ? FindOrCreateGuestTextureInternal(
                                       srv_tex.guest_va, srv_tex.width, srv_tex.height, srv_tex.mip_levels,
                                       srv_tex.format, srv_tex.pixel_data, srv_tex.byte_size, false, false)
                                 : nullptr;
    VkImageView srv_tex_view = (tex_vk && tex_vk->view != VK_NULL_HANDLE) ? tex_vk->view : vk_dummy_image_view_;

    VkSampler active_sampler = vk_dummy_sampler_;
    if (srv_sampler.sampler_key != 0ULL) {
        if (auto sit = guest_samplers_.find(srv_sampler.sampler_key); sit != guest_samplers_.end()) {
            active_sampler = sit->second.sampler;
        }
    }

    constexpr uint32_t kMaxBindlessSlots = 16;
    VkDescriptorPoolSize pool_sizes[4] = {
        {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 3 + kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1},
        {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1 + kMaxBindlessSlots},
        {VK_DESCRIPTOR_TYPE_SAMPLER, 1 + kMaxBindlessSlots}
    };
    VkDescriptorPoolCreateInfo dp_ci{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO, nullptr, 0, 3, 4, pool_sizes};
    VkDescriptorPool desc_pool = VK_NULL_HANDLE;
    vkCreateDescriptorPool(vk_device_, &dp_ci, nullptr, &desc_pool);

    VkDescriptorSet desc_sets[3]{};
    VkDescriptorSetAllocateInfo ds0_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, nullptr, desc_pool, 1, &vk_gfx_bindless_dsl_[0]};
    vkAllocateDescriptorSets(vk_device_, &ds0_ai, &desc_sets[0]);

    const uint32_t var_count = kMaxBindlessSlots;
    VkDescriptorSetVariableDescriptorCountAllocateInfo var_ai{
        VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO, nullptr, 1, &var_count
    };
    VkDescriptorSetAllocateInfo ds1_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_gfx_bindless_dsl_[1]};
    vkAllocateDescriptorSets(vk_device_, &ds1_ai, &desc_sets[1]);
    VkDescriptorSetAllocateInfo ds2_ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO, &var_ai, desc_pool, 1, &vk_gfx_bindless_dsl_[2]};
    vkAllocateDescriptorSets(vk_device_, &ds2_ai, &desc_sets[2]);

    VkDescriptorBufferInfo b_infos[4] = {
        {sgpr_vk->buffer,  0, VK_WHOLE_SIZE},
        {vk_dummy_buffer_, 0, VK_WHOLE_SIZE},
        {cbv_buf,          0, VK_WHOLE_SIZE},
        {vk_dummy_buffer_, 0, VK_WHOLE_SIZE}
    };
    VkDescriptorImageInfo set0_tex_info{VK_NULL_HANDLE, srv_tex_view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo samp_info{active_sampler, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};

    std::vector<VkDescriptorImageInfo> img_infos;
    std::vector<VkDescriptorBufferInfo> vbuf_infos;
    std::vector<VkWriteDescriptorSet> writes;
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 0, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[0], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 1, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[1], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 2, 0, 1, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, nullptr, &b_infos[2], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 3, 0, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &b_infos[3], nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 4, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &set0_tex_info, nullptr, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[0], 5, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});
    writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[2], 0, 1, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &samp_info, nullptr, nullptr});

    img_infos.reserve(bindless_textures_.size());
    for (const auto& [slot, tex] : bindless_textures_) {
        if (slot < kMaxBindlessSlots && tex.view != VK_NULL_HANDLE) {
            img_infos.push_back({VK_NULL_HANDLE, tex.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 0, slot, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &img_infos.back(), nullptr, nullptr});
        }
    }
    vbuf_infos.reserve(bindless_buffers_.size());
    for (const auto& [slot, vbuf] : bindless_buffers_) {
        if (slot < kMaxBindlessSlots && vbuf.buffer != VK_NULL_HANDLE) {
            vbuf_infos.push_back({vbuf.buffer, 0, VK_WHOLE_SIZE});
            writes.push_back({VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, desc_sets[1], 1, slot, 1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, nullptr, &vbuf_infos.back(), nullptr});
        }
    }
    vkUpdateDescriptorSets(vk_device_, static_cast<uint32_t>(writes.size()), writes.data(), 0, nullptr);

    VkCommandBufferAllocateInfo cb_ai{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, nullptr, vk_cmd_pool_, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1
    };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    vkAllocateCommandBuffers(vk_device_, &cb_ai, &cmd);
    VkCommandBufferBeginInfo bi{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, nullptr, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, nullptr};
    vkBeginCommandBuffer(cmd, &bi);

    if (*target_color_layout != VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL) {
        VkImageMemoryBarrier to_att{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
            0, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT,
            *target_color_layout, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            target_color_img, {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_att);
    }

    if (*target_depth_layout != VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL) {
        VkImageMemoryBarrier to_depth{
            VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, nullptr,
            0, VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT,
            *target_depth_layout, VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL,
            VK_QUEUE_FAMILY_IGNORED, VK_QUEUE_FAMILY_IGNORED,
            target_depth_img, {VK_IMAGE_ASPECT_DEPTH_BIT, 0, 1, 0, 1}
        };
        vkCmdPipelineBarrier(
            cmd,
            VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
            VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT,
            0, 0, nullptr, 0, nullptr, 1, &to_depth);
    }

    VkRenderingAttachmentInfo color_att{};
    color_att.sType              = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    color_att.imageView          = target_color_view;
    color_att.imageLayout        = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color_att.loadOp             = (*target_color_init) ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    color_att.storeOp            = VK_ATTACHMENT_STORE_OP_STORE;
    color_att.clearValue.color   = {{0.02f, 0.04f, 0.08f, 1.0f}};

    VkRenderingAttachmentInfo depth_att{};
    depth_att.sType                   = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO;
    depth_att.imageView               = target_depth_view;
    depth_att.imageLayout             = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
    depth_att.loadOp                  = (*target_depth_init) ? VK_ATTACHMENT_LOAD_OP_LOAD : VK_ATTACHMENT_LOAD_OP_CLEAR;
    depth_att.storeOp                 = VK_ATTACHMENT_STORE_OP_STORE;
    depth_att.clearValue.depthStencil = {1.0f, 0};

    VkRenderingInfo render_info{};
    render_info.sType                = VK_STRUCTURE_TYPE_RENDERING_INFO;
    render_info.renderArea           = {{0, 0}, target_extent};
    render_info.layerCount           = 1;
    render_info.colorAttachmentCount = 1;
    render_info.pColorAttachments    = &color_att;
    render_info.pDepthAttachment     = &depth_att;

    vkCmdBeginRendering(cmd, &render_info);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, it->second.pipeline);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, vk_gfx_bindless_pipe_layout_, 0, 3, desc_sets, 0, nullptr);
    const uint32_t push_bytes = static_cast<uint32_t>(std::min<size_t>(128U, sgprs.size() * sizeof(uint32_t)));
    vkCmdPushConstants(cmd, vk_gfx_bindless_pipe_layout_, VK_SHADER_STAGE_ALL, 0, push_bytes, sgprs.data());
    if (!vk_vbs.empty()) {
        vkCmdBindVertexBuffers(cmd, 0, static_cast<uint32_t>(vk_vbs.size()), vk_vbs.data(), vk_vb_offsets.data());
    }
    vkCmdBindIndexBuffer(cmd, ib_vk->buffer, 0, is_32bit_index ? VK_INDEX_TYPE_UINT32 : VK_INDEX_TYPE_UINT16);
    vkCmdDrawIndexed(
        cmd, index_count_per_instance, instance_count,
        start_index_location, base_vertex_location, start_instance_location);
    vkCmdEndRendering(cmd);
    vkEndCommandBuffer(cmd);

    VkFenceCreateInfo fence_ci{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, nullptr, 0};
    VkFence fence = VK_NULL_HANDLE;
    vkCreateFence(vk_device_, &fence_ci, nullptr, &fence);
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO, nullptr, 0, nullptr, nullptr, 1, &cmd, 0, nullptr};
    const bool submitted = (vkQueueSubmit(vk_graphics_queue_, 1, &submit, fence) == VK_SUCCESS);
    if (submitted) {
        vkWaitForFences(vk_device_, 1, &fence, VK_TRUE, UINT64_MAX);
        *target_color_layout    = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
        *target_color_init      = true;
        *target_depth_layout    = VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL;
        *target_depth_init      = true;
        last_drawn_color_image_ = target_color_img;
        last_drawn_color_format_= target_color_fmt;
        last_drawn_color_extent_= target_extent;
        offscreen_has_draw_     = true;
        submitted_draw_count_.fetch_add(1ULL, std::memory_order_relaxed);
    }

    vkDestroyFence(vk_device_, fence, nullptr);
    vkFreeCommandBuffers(vk_device_, vk_cmd_pool_, 1, &cmd);
    vkDestroyDescriptorPool(vk_device_, desc_pool, nullptr);
    return submitted;
}

} // namespace scarlett::gx12
