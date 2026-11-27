#ifndef SCARLETT_GX12_VRAM_BUDGET_HPP
#define SCARLETT_GX12_VRAM_BUDGET_HPP

#include <vulkan/vulkan.hpp>
#include <vk_mem_alloc.h>
#include <atomic>
#include <unordered_map>
#include <vector>

namespace scarlett::gx12 {

class VramBudgetManager {
public:
    VramBudgetManager() = default;
    VramBudgetManager(vk::Instance instance, vk::PhysicalDevice physicalDevice, vk::Device device);
    ~VramBudgetManager();

    void UpdateBudget();
    void AllocateResource(uint64_t allocationId, size_t sizeBytes, vk::Format format);
    void FreeResource(uint64_t allocationId);

    bool TryReserveBudget(uint64_t resourceId, size_t sizeBytes, uint64_t currentFrame);
    void ReleaseBudget(uint64_t resourceId);

private:
    vk::Device device_;
    vk::PhysicalDevice physicalDevice_;
    VmaAllocator vmaAllocator_;
    std::unordered_map<uint64_t, VmaAllocation> allocations_;
    std::atomic<uint64_t> lastUsedFrame_{0};
    size_t deviceLocalCap_ = 5120ULL * 1024ULL * 1024ULL; // 5.0 GB
    size_t hostVisibleCap_ = 1024 * 1024 * 1024; // 1.0 GB
};

} // namespace scarlett::gx12

#endif // SCARLETT_GX12_VRAM_BUDGET_HPP
