#include "scarlett/gx12/gx12_device.hpp"
#include <cstdio>

namespace scarlett::gx12 {

struct CbvArrayBlock {
    D3D12_CPU_DESCRIPTOR_HANDLE base_cpu_handle;
    uint32_t                    start_index;
    uint32_t                    allocated_count;
};

class CbvArrayOptimizer {
public:
    explicit CbvArrayOptimizer(Gx12Context* ctx) : ctx_(ctx) {}
    ~CbvArrayOptimizer() = default;

    // Allocates a contiguous block of descriptor heap handles to update constant buffers in a single pass
    HRESULT AllocateCbvBlock(uint32_t count, CbvArrayBlock* out_block) noexcept {
        if (!out_block || count == 0) return E_INVALIDARG;

        D3D12_CPU_DESCRIPTOR_HANDLE base_handle{};
        const uint32_t first_idx = ctx_->AllocateBindlessSrvSlot(&base_handle);

        // Pre-allocate subsequent slots sequentially
        for (uint32_t i = 1; i < count; ++i) {
            ctx_->AllocateBindlessSrvSlot(nullptr);
        }

        out_block->base_cpu_handle = base_handle;
        out_block->start_index     = first_idx;
        out_block->allocated_count = count;

        return S_OK;
    }

private:
    Gx12Context* ctx_;
};

}