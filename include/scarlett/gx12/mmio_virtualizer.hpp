#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <mutex>
#include <unordered_map>
#include <expected>

namespace scarlett::gx12 {

// Emulated MMIO registers mapped into the guest's Unified Arena
struct XboxMmioSpace {
    static constexpr uintptr_t kBaseAddress   = 0x0000020FFFF00000ULL; // Top of the 64 GB Arena
    static constexpr size_t    kSizePages64K  = 1;
    
    // Register offsets
    static constexpr uint32_t Reg_GpuFenceSignalVal = 0x0000; // Output value register
    static constexpr uint32_t Reg_GpuFenceSignalIdx = 0x0004; // Index of target fence
    static constexpr uint32_t Reg_GpuDoorbellKick   = 0x0008; // Triggers immediate command list flush
};

class MmioVirtualizer {
public:
    explicit MmioVirtualizer(Gx12Context* ctx) : ctx_(ctx) {}
    ~MmioVirtualizer();

    // Configures and mounts the virtual register range in our vmem arena
    HRESULT Initialize() noexcept;

    // Handles trapped memory writes to the virtual MMIO address range
    bool HandleAccessViolation(void* faulting_va, bool is_write, uint32_t write_val) noexcept;

    void AssociateHostFence(uint32_t index, ID3D12Fence* fence) noexcept;

private:
    Gx12Context* ctx_;
    void*        virtual_reg_space_ = nullptr;
    std::mutex   fence_mutex_;
    std::unordered_map<uint32_t, ID3D12Fence*> registered_fences_;

    // Cached state to emulate sequential register updates
    uint64_t     pending_fence_val_ = 0;
};

}