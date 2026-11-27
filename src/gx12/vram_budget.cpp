#define VMA_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#include "scarlett/gx12/vram_budget.hpp"
#pragma GCC diagnostic pop

#include <algorithm>
#include <cstdio>

namespace scarlett::gx12 {

VramBudgetManager::VramBudgetManager(
    vk::Instance instance, vk::PhysicalDevice physicalDevice, vk::Device device) {
    VkPhysicalDeviceMemoryProperties memProps{};
    vkGetPhysicalDeviceMemoryProperties(static_cast<VkPhysicalDevice>(physicalDevice), &memProps);
    validMemoryTypeBits_ = (memProps.memoryTypeCount >= 32)
        ? 0xFFFFFFFFu
        : ((1u << memProps.memoryTypeCount) - 1u);

    VmaAllocatorCreateInfo allocatorInfo{};
    allocatorInfo.instance         = static_cast<VkInstance>(instance);
    allocatorInfo.physicalDevice   = static_cast<VkPhysicalDevice>(physicalDevice);
    allocatorInfo.device           = static_cast<VkDevice>(device);
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_3;

    if (vmaCreateAllocator(&allocatorInfo, &vmaAllocator_) != VK_SUCCESS) {
        std::fprintf(stderr, "[GX12] VMA allocator creation failed; falling back to budget-only tracking.\n");
        vmaAllocator_ = VK_NULL_HANDLE;
    }
}

VramBudgetManager::~VramBudgetManager() {
    std::scoped_lock lock(mutex_);
    if (vmaAllocator_ != VK_NULL_HANDLE) {
        for (auto& [id, entry] : allocations_) {
            if (entry.allocation != VK_NULL_HANDLE) {
                vmaFreeMemory(vmaAllocator_, entry.allocation);
            }
        }
        allocations_.clear();
        vmaDestroyAllocator(vmaAllocator_);
        vmaAllocator_ = VK_NULL_HANDLE;
    }
}

void VramBudgetManager::EvictLruUntilFitLocked(size_t requiredBytes) {
    while ((currentUsage_ + requiredBytes > deviceLocalCap_) && !allocations_.empty()) {
        auto oldestIt = std::min_element(
            allocations_.begin(),
            allocations_.end(),
            [](const auto& a, const auto& b) {
                return a.second.lastUsedFrame < b.second.lastUsedFrame;
            });

        if (oldestIt == allocations_.end()) break;

        if (vmaAllocator_ != VK_NULL_HANDLE && oldestIt->second.allocation != VK_NULL_HANDLE) {
            vmaFreeMemory(vmaAllocator_, oldestIt->second.allocation);
        }
        currentUsage_ -= oldestIt->second.sizeBytes;
        allocations_.erase(oldestIt);
    }
}

bool VramBudgetManager::TryReserveBudget(uint64_t resourceId, size_t sizeBytes, uint64_t currentFrame) {
    if (sizeBytes > deviceLocalCap_) {
        return false;
    }

    std::scoped_lock lock(mutex_);

    if (auto existing = allocations_.find(resourceId); existing != allocations_.end()) {
        existing->second.lastUsedFrame = currentFrame;
        return true;
    }

    EvictLruUntilFitLocked(sizeBytes);
    if (currentUsage_ + sizeBytes > deviceLocalCap_) {
        return false;
    }

    VmaAllocation vmaAlloc = VK_NULL_HANDLE;
    if (vmaAllocator_ != VK_NULL_HANDLE) {
        const size_t alignedSize = (sizeBytes + 255ULL) & ~255ULL;
        VkMemoryRequirements memReq{};
        memReq.size           = alignedSize;
        memReq.alignment      = 256;
        memReq.memoryTypeBits = validMemoryTypeBits_;

        VmaAllocationCreateInfo allocInfo{};
        allocInfo.usage         = VMA_MEMORY_USAGE_UNKNOWN;
        allocInfo.requiredFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;

        while (vmaAllocateMemory(vmaAllocator_, &memReq, &allocInfo, &vmaAlloc, nullptr) != VK_SUCCESS) {
            if (allocations_.empty()) {
                return false;
            }
            auto oldestIt = std::min_element(
                allocations_.begin(),
                allocations_.end(),
                [](const auto& a, const auto& b) {
                    return a.second.lastUsedFrame < b.second.lastUsedFrame;
                });
            if (oldestIt == allocations_.end()) return false;
            if (oldestIt->second.allocation != VK_NULL_HANDLE) {
                vmaFreeMemory(vmaAllocator_, oldestIt->second.allocation);
            }
            currentUsage_ -= oldestIt->second.sizeBytes;
            allocations_.erase(oldestIt);
        }
    }

    allocations_.emplace(resourceId, AllocationEntry{
        .allocation       = vmaAlloc,
        .sizeBytes        = sizeBytes,
        .lastUsedFrame    = currentFrame,
        .demotedToHostRam = false,
    });
    currentUsage_ += sizeBytes;
    return true;
}

void VramBudgetManager::ReleaseBudget(uint64_t resourceId) {
    std::scoped_lock lock(mutex_);
    auto it = allocations_.find(resourceId);
    if (it == allocations_.end()) return;

    if (vmaAllocator_ != VK_NULL_HANDLE && it->second.allocation != VK_NULL_HANDLE) {
        vmaFreeMemory(vmaAllocator_, it->second.allocation);
    }
    currentUsage_ -= it->second.sizeBytes;
    allocations_.erase(it);
}

void VramBudgetManager::AllocateResource(
    uint64_t resourceId, size_t sizeBytes, vk::Format /*format*/, uint64_t currentFrame) {
    (void)TryReserveBudget(resourceId, sizeBytes, currentFrame);
}

void VramBudgetManager::FreeResource(uint64_t resourceId) {
    ReleaseBudget(resourceId);
}

} // namespace scarlett::gx12

