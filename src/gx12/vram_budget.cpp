#define VMA_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"

#include "vram_budget.hpp"

namespace scarlett::gx12 {

VramBudgetManager::VramBudgetManager(vk::Instance instance, vk::PhysicalDevice physicalDevice, vk::Device device)
    : device_(device), physicalDevice_(physicalDevice) {
    VmaAllocatorCreateInfo allocatorInfo = {};
    allocatorInfo.physicalDevice = physicalDevice_;
    allocatorInfo.device = device_;
    allocatorInfo.instance = instance;
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;
    allocatorInfo.flags = VMA_ALLOCATOR_CREATE_EXT_MEMORY_BUDGET_BIT;
    vmaCreateAllocator(&allocatorInfo, &vmaAllocator_);
}

VramBudgetManager::~VramBudgetManager() {
    if (vmaAllocator_ != VK_NULL_HANDLE) {
        vmaDestroyAllocator(vmaAllocator_);
    }
}

void VramBudgetManager::UpdateBudget() {
    // Update budget logic here
}

void VramBudgetManager::AllocateResource(uint64_t allocationId, size_t sizeBytes, vk::Format format) {
    // Allocate resource logic here
}

void VramBudgetManager::FreeResource(uint64_t allocationId) {
    // Free resource logic here
}

bool VramBudgetManager::TryReserveBudget(uint64_t resourceId, size_t sizeBytes, uint64_t currentFrame) {
    if (currentUsage_ + sizeBytes > deviceLocalCap_) {
        // Evict oldest entries
        while (!allocations_.empty() && currentUsage_ + sizeBytes > deviceLocalCap_) {
            auto it = allocations_.begin();
            vmaFreeMemory(vmaAllocator_, it->second);
            currentUsage_ -= it->second->getSize();
            allocations_.erase(it);
        }
    }

    if (currentUsage_ + sizeBytes <= deviceLocalCap_) {
        VmaAllocationCreateInfo allocInfo = {};
        allocInfo.usage = VMA_MEMORY_USAGE_DEVICE_LOCAL;
        allocInfo.preferredFlags = 0;
        allocInfo.requiredFlags = 0;
        allocInfo.memoryTypeBits = UINT32_MAX;
        allocInfo.pool = VK_NULL_HANDLE;
        allocInfo.pUserData = nullptr;
        allocInfo.flags = 0;

        VmaAllocation allocation;
        if (vmaAllocateMemory(vmaAllocator_, &allocInfo, &allocation) == VK_SUCCESS) {
            allocations_[resourceId] = allocation;
            currentUsage_ += sizeBytes;
            return true;
        }
    }

    return false;
}

void VramBudgetManager::ReleaseBudget(uint64_t resourceId) {
    auto it = allocations_.find(resourceId);
    if (it != allocations_.end()) {
        vmaFreeMemory(vmaAllocator_, it->second);
        currentUsage_ -= it->second->getSize();
        allocations_.erase(it);
    }
}

} // namespace scarlett::gx12

#pragma GCC diagnostic pop
