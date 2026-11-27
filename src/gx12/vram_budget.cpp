#define VMA_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#include <vk_mem_alloc.h>
#pragma GCC diagnostic pop

#include "scarlett/gx12/vram_budget.hpp"

namespace scarlett::gx12 {

VramBudgetManager::VramBudgetManager(vk::Instance instance, vk::PhysicalDevice physicalDevice, vk::Device device)
    : device_(device), physicalDevice_(physicalDevice) {
    VmaAllocatorCreateInfo allocatorInfo = {};
    allocatorInfo.instance = static_cast<VkInstance>(instance);
    allocatorInfo.physicalDevice = static_cast<VkPhysicalDevice>(physicalDevice);
    allocatorInfo.device = static_cast<VkDevice>(device);
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    vmaCreateAllocator(&allocatorInfo, &vmaAllocator_);
}

VramBudgetManager::~VramBudgetManager() {
    vmaDestroyAllocator(vmaAllocator_);
}

void VramBudgetManager::UpdateBudget() {
    // Implementation of UpdateBudget
}

void VramBudgetManager::AllocateResource(uint64_t allocationId, size_t sizeBytes, vk::Format format) {
    VkMemoryRequirements memReq = {};
    const size_t alignedSize = (sizeBytes + 255ULL) & ~255ULL;
    memReq.size = alignedSize;
    memReq.alignment = 256;
    memReq.memoryTypeBits = UINT32_MAX;

    VmaAllocationCreateInfo allocInfo = {};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    allocInfo.preferredFlags = 0;

    VmaAllocation allocation;
    vmaAllocateMemory(vmaAllocator_, &memReq, &allocInfo, &allocation, nullptr);
    allocations_[allocationId] = allocation;
}

void VramBudgetManager::FreeResource(uint64_t allocationId) {
    auto it = allocations_.find(allocationId);
    if (it != allocations_.end()) {
        vmaFreeMemory(vmaAllocator_, it->second);
        allocations_.erase(it);
    }
}

} // namespace scarlett::gx12
