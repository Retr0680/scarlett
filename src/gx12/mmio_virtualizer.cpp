#include "scarlett/gx12/mmio_virtualizer.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include <cstdio>

namespace scarlett::gx12 {

extern vmem::UnifiedMemoryManager* g_vmem;

MmioVirtualizer::~MmioVirtualizer() {
    if (g_vmem && virtual_reg_space_) {
        g_vmem->UnmapVirtualPages(virtual_reg_space_, XboxMmioSpace::kSizePages64K * 64 * 1024);
    }
}

HRESULT MmioVirtualizer::Initialize() noexcept {
    if (!g_vmem) return E_FAIL;

    // Reserve and allocate the specific MMIO region inside the 64 GB Virtual Arena
    auto va_res = g_vmem->ReserveVirtualRange(
        reinterpret_cast<void*>(XboxMmioSpace::kBaseAddress),
        XboxMmioSpace::kSizePages64K * 64 * 1024,
        64 * 1024);

    if (!va_res) {
        return E_OUTOFMEMORY;
    }

    auto phys_res = g_vmem->AllocatePhysicalPages(
        XboxMmioSpace::kSizePages64K * 64 * 1024,
        64 * 1024,
        vmem::kPageGraphics);

    if (!phys_res) {
        return E_OUTOFMEMORY;
    }

    // Map as PAGE_GUARD to intercept CPU access attempts cleanly
    auto map_res = g_vmem->MapVirtualPages(
        *va_res,
        XboxMmioSpace::kSizePages64K * 64 * 1024,
        *phys_res,
        0,
        PAGE_GUARD | PAGE_READWRITE);

    if (!map_res) {
        return E_FAIL;
    }

    virtual_reg_space_ = *map_res;
    std::fprintf(stdout, "[MMIO] Mounted virtual hardware registers at 0x%p\n", virtual_reg_space_);
    return S_OK;
}

void MmioVirtualizer::AssociateHostFence(uint32_t index, ID3D12Fence* fence) noexcept {
    std::scoped_lock lock(fence_mutex_);
    registered_fences_[index] = fence;
}

bool MmioVirtualizer::HandleAccessViolation(void* faulting_va, bool is_write, uint32_t write_val) noexcept {
    const uintptr_t fault_addr = reinterpret_cast<uintptr_t>(faulting_va);
    
    // Check if the memory access falls within the active MMIO segment
    if (fault_addr < XboxMmioSpace::kBaseAddress || 
        fault_addr >= XboxMmioSpace::kBaseAddress + (XboxMmioSpace::kSizePages64K * 64 * 1024)) {
        return false;
    }

    if (!is_write) return true; // Ignore reads silently

    const uint32_t reg_offset = static_cast<uint32_t>(fault_addr - XboxMmioSpace::kBaseAddress);

    switch (reg_offset) {
        case XboxMmioSpace::Reg_GpuFenceSignalVal: {
            // Buffer the incoming fence value
            pending_fence_val_ = write_val;
            break;
        }
        case XboxMmioSpace::Reg_GpuFenceSignalIdx: {
            // Retrieve target fence and trigger immediate host synchronization
            std::scoped_lock lock(fence_mutex_);
            if (auto it = registered_fences_.find(write_val); it != registered_fences_.end()) {
                it->second->Signal(pending_fence_val_);
                std::fprintf(stdout, "[MMIO] Intercepted Direct Hardware Fence Signal: Fence %u -> Value %llu\n",
                             write_val, static_cast<unsigned long long>(pending_fence_val_));
            }
            break;
        }
        case XboxMmioSpace::Reg_GpuDoorbellKick: {
            std::fprintf(stdout, "[MMIO] Doorbell register kicked. Scheduling command list pipeline flush.\n");
            break;
        }
        default:
            break;
    }

    return true; // Indicate exception successfully handled
}

}