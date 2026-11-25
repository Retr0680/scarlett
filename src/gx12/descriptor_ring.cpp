#include "scarlett/gx12/descriptor_ring.hpp"
#include <cstdio>

namespace scarlett::gx12 {

HRESULT DescriptorRingVirtualizer::Initialize() noexcept {
    std::fprintf(stdout, "[DESCRIPTOR_RING] Initialized Monolithic GPU Descriptor Ring with Capacity %u.\n", total_capacity_);
    return S_OK;
}

HRESULT DescriptorRingVirtualizer::AllocateRingSegment(
    uint32_t count,
    uint64_t completed_fence_value,
    uint32_t* out_start_idx) noexcept {

    if (!out_start_idx || count == 0) return E_INVALIDARG;

    std::scoped_lock lock(ring_mutex_);

    // 1. Release all segments that the GPU has finished executing
    while (!active_segments_.empty() && active_segments_.front().submission_fence_value <= completed_fence_value) {
        tail_ = (tail_ + active_segments_.front().descriptor_count) % total_capacity_;
        active_segments_.erase(active_segments_.begin());
    }

    // 2. Compute the available space in our circular queue
    uint32_t occupied_space = 0;
    if (head_ >= tail_) {
        occupied_space = head_ - tail_;
    } else {
        occupied_space = total_capacity_ - (tail_ - head_);
    }

    const uint32_t free_space = total_capacity_ - occupied_space;
    if (count > free_space) {
        std::fprintf(stderr, "[DESCRIPTOR_RING] Out of host ring descriptors! Requested: %u, Free: %u\n", count, free_space);
        return E_OUTOFMEMORY;
    }

    // 3. Check for boundary wrap-around in our contiguous ring allocation
    if (head_ + count > total_capacity_) {
        // Force wrap-around: Skip trailing elements and start from index 0
        const uint32_t padding_count = total_capacity_ - head_;
        head_ = 0;
        
        if (count > (total_capacity_ - tail_)) {
            return E_OUTOFMEMORY; // Double verification to prevent overwriting our tail pointer
        }
    }

    *out_start_idx = head_;
    head_ = (head_ + count) % total_capacity_;

    return S_OK;
}

void DescriptorRingVirtualizer::RetireSegment(uint32_t start_idx, uint32_t count, uint64_t submission_fence) noexcept {
    std::scoped_lock lock(ring_mutex_);
    active_segments_.push_back(RingSegment{
        .start_index            = start_idx,
        .descriptor_count       = count,
        .submission_fence_value = submission_fence
    });
}

}