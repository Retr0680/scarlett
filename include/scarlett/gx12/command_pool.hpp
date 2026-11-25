#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <vector>
#include <mutex>
#include <atomic>

namespace scarlett::gx12 {

struct RecycledCommandContext {
    ComPtr<ID3D12CommandAllocator>      allocator;
    ComPtr<ID3D12GraphicsCommandList7>  command_list;
    uint64_t                            last_used_fence_value = 0;
};

class CommandListRecyclingPool {
public:
    explicit CommandListRecyclingPool(ID3D12Device10* device) : device_(device) {}
    ~CommandListRecyclingPool() = default;

    // Obtains a clean, ready-for-recording command context from the pool or allocates a new one
    HRESULT AcquireContext(
        D3D12_COMMAND_LIST_TYPE type,
        ID3D12Fence* fence,
        uint64_t completed_fence_value,
        RecycledCommandContext* out_context) noexcept;

    // Returns a completed command context back to the pool after submission
    void ReleaseContext(D3D12_COMMAND_LIST_TYPE type, RecycledCommandContext&& context) noexcept;

private:
    ID3D12Device10* device_;
    std::mutex      pool_mutex_;
    
    // Pools segregated by command list type (Graphics / Compute)
    std::vector<RecycledCommandContext> graphics_pool_;
    std::vector<RecycledCommandContext> compute_pool_;
};

}