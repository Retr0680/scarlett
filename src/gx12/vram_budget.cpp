#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-variable"

#define VMA_IMPLEMENTATION
#include "scarlett/gx12/vram_budget.hpp"

namespace scarlett::gx12 {

VramBudgetManager::VramBudgetManager(vk::Device device, vk::PhysicalDevice physicalDevice)
    : device_(device), physicalDevice_(physicalDevice) {
    VmaAllocatorCreateInfo allocatorInfo = {};
    allocatorInfo.physicalDevice = physicalDevice_;
    allocatorInfo.device = device_;
    allocatorInfo.instance = device_.getInstance();
    allocatorInfo.flags = 0;
    allocatorInfo.pAllocationCallbacks = nullptr;
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    allocatorInfo.pHeapSizeLimit = nullptr;
    allocatorInfo.preferredLargeHeapBlockSize = 0;
    allocatorInfo.flags = 0;

    vmaCreateAllocator(&allocatorInfo, &vmaAllocator_);
}

VramBudgetManager::~VramBudgetManager() {
    for (auto& [id, allocation] : allocations_) {
        vmaFreeMemory(vmaAllocator_, allocation);
    }
    vmaDestroyAllocator(vmaAllocator_);
}

void VramBudgetManager::UpdateBudget() {
    // Implement budget update logic here
}

void VramBudgetManager::AllocateResource(uint64_t allocationId, size_t sizeBytes, vk::Format format) {
    VmaAllocationCreateInfo allocInfo = {};
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;
    allocInfo.preferredFlags = 0;
    allocInfo.requiredFlags = 0;
    allocInfo.memoryTypeBits = 0;
    allocInfo.pool = nullptr;
    allocInfo.pUserData = nullptr;
    allocInfo.flags = 0;

    VmaAllocation allocation;
    VmaAllocationInfo allocInfoOut;
    vmaAllocateMemory(vmaAllocator_, &allocInfo, &allocation);
    allocations_[allocationId] = allocation;
}

void VramBudgetManager::FreeResource(uint64_t allocationId) {
    if (allocations_.find(allocationId) != allocations_.end()) {
        vmaFreeMemory(vmaAllocator_, allocations_[allocationId]);
        allocations_.erase(allocationId);
    }
}

} // namespace scarlett::gx12

#pragma GCC diagnostic pop
