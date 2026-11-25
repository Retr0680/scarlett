#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <mutex>
#include <vector>

namespace scarlett::gx12 {

struct RingSegment {
    uint32_t start_index;
    uint32_t descriptor_count;
    uint64_t submission_fence_value;
};

class DescriptorRingVirtualizer {
public:
    explicit DescriptorRingVirtualizer(Gx12Context* ctx, uint32_t total_capacity = 262144)
        : ctx_(ctx), total_capacity_(total_capacity) {}
    ~DescriptorRingVirtualizer() = default;

    HRESULT Initialize() noexcept;

    // Allocates a safe, non-conflicting segment of the host bindless descriptor heap
    HRESULT AllocateRingSegment(
        uint32_t count,
        uint64_t completed_fence_value,
        uint32_t* out_start_idx) noexcept;

    // Retires a completed descriptor segment back to the ring after the GPU completes execution
    void RetireSegment(uint32_t start_idx, uint32_t count, uint64_t submission_fence) noexcept;

private:
    Gx12Context*             ctx_;
    uint32_t                 total_capacity_;
    std::mutex               ring_mutex_;
    uint32_t                 head_ = 0; // Allocation write pointer
    uint32_t                 tail_ = 0; // Release read pointer
    std::vector<RingSegment> active_segments_;
};

}