#pragma once

#include <vulkan/vulkan.hpp>

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmissing-field-initializers"
#pragma GCC diagnostic ignored "-Wunused-variable"
#pragma GCC diagnostic ignored "-Wunused-function"
#include <vk_mem_alloc.h>
#pragma GCC diagnostic pop

#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace scarlett::gx12 {

class VramBudgetManager {
public:
    static constexpr size_t kDefaultDeviceLocalCapBytes = 5120ULL * 1024ULL * 1024ULL; // 5.0 GB cap for 6 GB GPUs
    static constexpr size_t kMipClampThresholdBytes     = 1536ULL * 1024ULL * 1024ULL; // Drop top mips below 1.5 GB headroom

    VramBudgetManager() = default;
    VramBudgetManager(vk::Instance instance, vk::PhysicalDevice physicalDevice, vk::Device device);
    ~VramBudgetManager();

    VramBudgetManager(const VramBudgetManager&) = delete;
    VramBudgetManager& operator=(const VramBudgetManager&) = delete;

    bool TryReserveBudget(uint64_t resourceId, size_t sizeBytes, uint64_t currentFrame);
    void ReleaseBudget(uint64_t resourceId);

    void AllocateResource(uint64_t resourceId, size_t sizeBytes, vk::Format format, uint64_t currentFrame = 0);
    void FreeResource(uint64_t resourceId);

    [[nodiscard]] size_t CurrentUsageBytes() const noexcept { return currentUsage_; }
    [[nodiscard]] size_t DeviceLocalCapBytes() const noexcept { return deviceLocalCap_; }
    [[nodiscard]] bool ShouldClampTopMipLevels() const noexcept {
        return (deviceLocalCap_ > currentUsage_) &&
               ((deviceLocalCap_ - currentUsage_) < kMipClampThresholdBytes);
    }

private:
    struct AllocationEntry {
        VmaAllocation allocation = VK_NULL_HANDLE;
        size_t sizeBytes         = 0;
        uint64_t lastUsedFrame   = 0;
        bool demotedToHostRam    = false;
    };

    void EvictLruUntilFitLocked(size_t requiredBytes);

    mutable std::mutex mutex_;
    VmaAllocator vmaAllocator_ = VK_NULL_HANDLE;
    size_t deviceLocalCap_     = kDefaultDeviceLocalCapBytes;
    size_t currentUsage_       = 0;
    uint32_t validMemoryTypeBits_ = 0xFFFFFFFFu;
    std::unordered_map<uint64_t, AllocationEntry> allocations_;
};

} // namespace scarlett::gx12

