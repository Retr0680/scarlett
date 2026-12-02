#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/pso_cache.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include <algorithm>
#include <asm/prctl.h>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <dlfcn.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <thread>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace scarlett::cpu {

namespace {

thread_local HleBridgeStats* tl_stats = nullptr;
thread_local scarlett::gx12::Gx12Context* tl_gx12_ctx = nullptr;
thread_local uint64_t tl_arena_base       = 0ULL;
thread_local uint64_t tl_next_guest_alloc = 0x020003000000ULL;
thread_local uint64_t tl_next_com_arena   = 0x020002800000ULL;
std::atomic<uint64_t> g_next_child_thread_offset{0x06000000ULL};

#pragma pack(push, 8)
struct GuestShaderBytecode {
    const void* p_shader_bytecode;
    size_t      bytecode_length;
};

struct GuestGraphicsPsoDesc {
    void*               p_root_signature;
    GuestShaderBytecode vs;
    GuestShaderBytecode ps;
    GuestShaderBytecode ds;
    GuestShaderBytecode hs;
    GuestShaderBytecode gs;
};

struct GuestComputePsoDesc {
    void*               p_root_signature;
    GuestShaderBytecode cs;
    uint32_t            node_mask;
    GuestShaderBytecode cached_pso;
    uint32_t            flags;
};

struct GuestResourceDesc {
    uint32_t dimension;
    uint64_t alignment;
    uint64_t width;
    uint32_t height;
    uint16_t depth_or_array_size;
    uint16_t mip_levels;
    uint32_t format;
};

struct GuestDescriptorHeapDesc {
    uint32_t type;
    uint32_t num_descriptors;
    uint32_t flags;
    uint32_t node_mask;
};

struct GuestShaderResourceViewDesc {
    uint32_t format;
    uint32_t view_dimension;
    uint32_t shader_4_component_mapping;
    union {
        struct {
            uint64_t first_element;
            uint32_t num_elements;
            uint32_t structure_byte_stride;
            uint32_t flags;
        } buffer;
        struct {
            uint32_t most_detailed_mip;
            uint32_t mip_levels;
            uint32_t plane_slice;
            float    resource_min_lod_clamp;
        } texture_2d;
    };
};

struct GuestResourceBarrierDesc {
    uint32_t type; // 0 = TRANSITION, 1 = ALIASING, 2 = UAV
    uint32_t flags;
    void*    p_resource;
    uint32_t subresource;
    uint32_t state_before;
    uint32_t state_after;
};

struct GuestIndexBufferView {
    uint64_t buffer_location;
    uint32_t size_in_bytes;
    uint32_t format;
};

struct GuestVertexBufferView {
    uint64_t buffer_location;
    uint32_t size_in_bytes;
    uint32_t stride_in_bytes;
};

struct GuestConstantBufferViewDesc {
    uint64_t buffer_location;
    uint32_t size_in_bytes;
    uint32_t pad;
};

struct GuestUnorderedAccessViewDesc {
    uint32_t format;
    uint32_t view_dimension;
};
#pragma pack(pop)

struct GuestComHeader {
    uint64_t*             lp_vtbl;
    std::atomic<uint32_t> ref_count;
    uint32_t              magic;
    scarlett::gx12::Gx12Context* gx12;
};

struct GuestFenceObject {
    GuestComHeader        header;
    std::atomic<uint64_t> completed_value;
    std::mutex            waiter_mtx;
    std::condition_variable waiter_cv;
    std::vector<std::pair<uint64_t, HANDLE>> waiters;
};

struct GuestRootSignatureObject {
    GuestComHeader header;
    size_t         blob_bytes;
    uint64_t       blob_hash;
};

struct GuestPsoObject {
    GuestComHeader header;
    bool                  is_compute = false;
    ID3D12PipelineState*  host_pso   = nullptr;
    std::vector<uint32_t> vs_isa;
    std::vector<uint32_t> ps_isa;
    std::vector<uint32_t> cs_isa;
};

struct GuestResourceObject {
    GuestComHeader header;
    uint64_t       guest_va;
    uint64_t       size_bytes;
    uint32_t       dimension;
    uint32_t       width;
    uint32_t       height;
    uint16_t       mip_levels;
    uint32_t       format;
};

struct GuestDescriptorHeapObject {
    GuestComHeader header;
    uint32_t       heap_type;
    uint32_t       num_descriptors;
    uint32_t       increment_size;
    uint64_t       table_base_va;
};

struct GuestDescriptorEntry {
    uint32_t magic;
    uint32_t bindless_slot;
    uint64_t resource_va;
    uint64_t byte_size;
    uint64_t reserved;
};
static_assert(sizeof(GuestDescriptorEntry) == 32, "Descriptor stride must be 32 bytes");

struct RecordedCmd {
    enum class Kind {
        SetPso,
        SetRootSig,
        SetComputeRootSig,
        SetDescriptorHeaps,
        SetGraphicsRootTable,
        SetComputeRootTable,
        SetComputeRootConstants,
        SetVb,
        SetIb,
        CopyResource,
        CopyBufferRegion,
        ResourceBarrier,
        OMSetRenderTargets,
        ClearRenderTargetView,
        ClearDepthStencilView,
        DrawInstanced,
        DrawIndexedInstanced,
        Dispatch
    } kind;
    GuestPsoObject* pso = nullptr;
    GuestRootSignatureObject* root_sig = nullptr;
    GuestDescriptorHeapObject* srv_heap = nullptr;
    GuestDescriptorHeapObject* sampler_heap = nullptr;
    GuestIndexBufferView ib{};
    std::vector<GuestVertexBufferView> vbs{};
    std::vector<uint64_t> rtv_handles{};
    uint64_t dsv_handle = 0;
    float clear_color[4]{0.0f, 0.0f, 0.0f, 1.0f};
    float clear_depth = 1.0f;
    uint8_t clear_stencil = 0U;
    uint64_t src_va = 0;
    uint64_t dst_va = 0;
    uint64_t copy_bytes = 0;
    uint64_t gpu_desc_handle = 0;
    uint32_t a = 0, b = 0, c = 0, e = 0;
    int32_t  d = 0;
    std::vector<uint32_t> constants{};
};

struct GuestCmdAllocatorObject {
    GuestComHeader header;
    uint32_t       type = 0;
    uint32_t       reset_count = 0;
};

struct GuestCmdListObject {
    GuestComHeader header;
    GuestRootSignatureObject*  bound_root_sig         = nullptr;
    GuestRootSignatureObject*  bound_compute_root_sig = nullptr;
    GuestDescriptorHeapObject* bound_srv_heap         = nullptr;
    GuestDescriptorHeapObject* bound_sampler_heap     = nullptr;
    bool                       is_closed              = false;
    std::vector<RecordedCmd>   commands;
};

void* AllocComArenaBlock(size_t bytes) {
    const size_t aligned = (bytes + 0xFFFULL) & ~0xFFFULL;
    const uint64_t va = tl_next_com_arena;
    if (mprotect(reinterpret_cast<void*>(va), aligned, PROT_READ | PROT_WRITE) != 0) {
        return nullptr;
    }
    tl_next_com_arena += aligned;
    std::memset(reinterpret_cast<void*>(va), 0, aligned);
    return reinterpret_cast<void*>(va);
}

extern "C" __attribute__((ms_abi)) int32_t Com_QueryInterface(void* self, const void* riid, void** ppv) {
    (void)riid;
    if (!ppv) return static_cast<int32_t>(0x80004003U);
    *ppv = self;
    auto* hdr = static_cast<GuestComHeader*>(self);
    if (hdr) hdr->ref_count.fetch_add(1U, std::memory_order_relaxed);
    return 0;
}

extern "C" __attribute__((ms_abi)) uint32_t Com_AddRef(void* self) {
    auto* hdr = static_cast<GuestComHeader*>(self);
    return hdr ? (hdr->ref_count.fetch_add(1U, std::memory_order_relaxed) + 1U) : 0U;
}

extern "C" __attribute__((ms_abi)) uint32_t Com_Release(void* self) {
    auto* hdr = static_cast<GuestComHeader*>(self);
    if (!hdr) return 0U;
    const uint32_t prev = hdr->ref_count.fetch_sub(1U, std::memory_order_acq_rel);
    return prev > 0U ? (prev - 1U) : 0U;
}

extern "C" __attribute__((ms_abi)) int32_t Com_NotImplemented(void* self) {
    (void)self;
    return 0;
}

void NotifyFenceWaiters(GuestFenceObject* fence, uint64_t new_value) {
    if (!fence) return;
    std::vector<HANDLE> to_signal;
    {
        std::scoped_lock lock(fence->waiter_mtx);
        auto it = fence->waiters.begin();
        while (it != fence->waiters.end()) {
            if (it->first <= new_value) {
                if (it->second) to_signal.push_back(it->second);
                it = fence->waiters.erase(it);
            } else {
                ++it;
            }
        }
    }
    fence->waiter_cv.notify_all();
    for (HANDLE h : to_signal) {
        if (!scarlett::kernelx::HLE_SetEvent(h)) {
            SetEvent(h);
        }
    }
}

// ID3D12Fence vtable methods (Slot 7 = GetCompletedValue, Slot 8 = Signal, Slot 9 = SetEventOnCompletion)
extern "C" __attribute__((ms_abi)) uint64_t Fence_GetCompletedValue(void* self) {
    auto* fence = static_cast<GuestFenceObject*>(self);
    if (tl_stats) ++tl_stats->com_fence_get_val_calls;
    const uint64_t val = fence ? fence->completed_value.load(std::memory_order_acquire) : 0ULL;
    if (tl_stats) tl_stats->last_fence_value = val;
    return val;
}

extern "C" __attribute__((ms_abi)) int32_t Fence_Signal(void* self, uint64_t value) {
    auto* fence = static_cast<GuestFenceObject*>(self);
    if (tl_stats) ++tl_stats->com_fence_signal_calls;
    if (!fence) return static_cast<int32_t>(0x80070057U);
    fence->completed_value.store(value, std::memory_order_release);
    if (tl_stats) tl_stats->last_fence_value = value;
    NotifyFenceWaiters(fence, value);
    std::fprintf(stdout, "[COM_VTBL] ID3D12Fence::Signal(Fence=0x%012llX, Value=%llu) -> Completed.\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(fence)),
                 static_cast<unsigned long long>(value));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Fence_SetEventOnCompletion(void* self, uint64_t value, void* h_event) {
    auto* fence = static_cast<GuestFenceObject*>(self);
    if (tl_stats) ++tl_stats->com_fence_set_event_calls;
    if (!fence) return static_cast<int32_t>(0x80070057U);

    bool already_done = false;
    {
        std::unique_lock lock(fence->waiter_mtx);
        if (fence->completed_value.load(std::memory_order_acquire) >= value) {
            already_done = true;
        } else if (h_event != nullptr) {
            fence->waiters.emplace_back(value, h_event);
        } else {
            fence->waiter_cv.wait(lock, [&] {
                return fence->completed_value.load(std::memory_order_acquire) >= value;
            });
            already_done = true;
        }
    }

    if (already_done && h_event != nullptr) {
        if (!scarlett::kernelx::HLE_SetEvent(h_event)) {
            SetEvent(h_event);
        }
    }
    if (tl_stats) tl_stats->last_fence_value = value;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Fence::SetEventOnCompletion(Fence=0x%012llX, Value=%llu, Done=%d) -> Registered.\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(fence)),
                 static_cast<unsigned long long>(value),
                 already_done ? 1 : 0);
    return 0;
}

// ID3D12DescriptorHeap vtable methods
extern "C" __attribute__((ms_abi)) uint64_t* Heap_GetCPUDescriptorHandleForHeapStart(void* self, uint64_t* out_handle) {
    auto* heap = static_cast<GuestDescriptorHeapObject*>(self);
    if (out_handle) {
        *out_handle = heap ? heap->table_base_va : 0ULL;
    }
    return out_handle;
}

extern "C" __attribute__((ms_abi)) uint64_t* Heap_GetGPUDescriptorHandleForHeapStart(void* self, uint64_t* out_handle) {
    return Heap_GetCPUDescriptorHandleForHeapStart(self, out_handle);
}

// ID3D12Resource vtable methods
extern "C" __attribute__((ms_abi)) int32_t Res_Map(void* self, uint32_t subresource, const void* read_range, void** pp_data) {
    (void)subresource;
    (void)read_range;
    auto* res = static_cast<GuestResourceObject*>(self);
    if (!res || !pp_data) return static_cast<int32_t>(0x80070057U);
    *pp_data = reinterpret_cast<void*>(res->guest_va);
    return 0;
}

extern "C" __attribute__((ms_abi)) void Res_Unmap(void* self, uint32_t subresource, const void* written_range) {
    (void)self;
    (void)subresource;
    (void)written_range;
    std::atomic_thread_fence(std::memory_order_release);
}

extern "C" __attribute__((ms_abi)) uint64_t Res_GetGPUVirtualAddress(void* self) {
    auto* res = static_cast<GuestResourceObject*>(self);
    return res ? res->guest_va : 0ULL;
}

// ID3D12GraphicsCommandList vtable methods
extern "C" __attribute__((ms_abi)) void CmdList_DrawInstanced(
    void* self, uint32_t vtx_cnt, uint32_t inst_cnt, uint32_t start_vtx, uint32_t start_inst) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::DrawInstanced,
        .a = vtx_cnt, .b = inst_cnt, .c = start_vtx, .e = start_inst
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_DrawIndexedInstanced(
    void* self, uint32_t idx_cnt, uint32_t inst_cnt, uint32_t start_idx, int32_t base_vtx, uint32_t start_inst) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::DrawIndexedInstanced,
        .a = idx_cnt, .b = inst_cnt, .c = start_idx, .e = start_inst, .d = base_vtx
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_Dispatch(
    void* self, uint32_t group_x, uint32_t group_y, uint32_t group_z) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_dispatch_calls;
    if (!cl) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::Dispatch,
        .a = group_x, .b = group_y, .c = group_z
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_SetPipelineState(void* self, void* p_pso) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetPso,
        .pso = static_cast<GuestPsoObject*>(p_pso)
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_ResourceBarrier(
    void* self, uint32_t num_barriers, const GuestResourceBarrierDesc* p_barriers) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_resource_barrier_calls;
    if (!cl || !p_barriers || num_barriers == 0U) return;

    for (uint32_t i = 0; i < num_barriers; ++i) {
        const auto& b = p_barriers[i];
        const auto* res = static_cast<const GuestResourceObject*>(b.p_resource);
        const uint64_t res_va = res ? res->guest_va : 0ULL;
        cl->commands.push_back(RecordedCmd{
            .kind = RecordedCmd::Kind::ResourceBarrier,
            .dst_va = res_va,
            .a = b.type,
            .b = b.state_before,
            .c = b.state_after
        });
    }
}

extern "C" __attribute__((ms_abi)) void CmdList_SetDescriptorHeaps(
    void* self, uint32_t num_heaps, void* const* pp_heaps) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_descheaps_calls;
    if (!cl || !pp_heaps) return;

    GuestDescriptorHeapObject* srv_h = nullptr;
    GuestDescriptorHeapObject* smp_h = nullptr;
    for (uint32_t i = 0; i < num_heaps; ++i) {
        auto* h = static_cast<GuestDescriptorHeapObject*>(pp_heaps[i]);
        if (!h) continue;
        if (h->heap_type == 0U) srv_h = h;
        else if (h->heap_type == 1U) smp_h = h;
    }
    cl->bound_srv_heap     = srv_h;
    cl->bound_sampler_heap = smp_h;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetDescriptorHeaps,
        .srv_heap = srv_h,
        .sampler_heap = smp_h
    });
    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetDescriptorHeaps(Count=%u, SRVHeap=0x%012llX)\n",
                 num_heaps,
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(srv_h)));
}

extern "C" __attribute__((ms_abi)) void CmdList_SetComputeRootSignature(void* self, void* p_root_sig) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_compute_rootsig_calls;
    if (!cl) return;
    auto* rs = static_cast<GuestRootSignatureObject*>(p_root_sig);
    cl->bound_compute_root_sig = rs;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetComputeRootSig,
        .root_sig = rs
    });
    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetComputeRootSignature(RootSig=0x%012llX)\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(rs)));
}

extern "C" __attribute__((ms_abi)) void CmdList_SetGraphicsRootSignature(void* self, void* p_root_sig) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_rootsig_calls;
    if (!cl) return;
    auto* rs = static_cast<GuestRootSignatureObject*>(p_root_sig);
    cl->bound_root_sig = rs;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetRootSig,
        .root_sig = rs
    });
    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetGraphicsRootSignature(RootSig=0x%012llX)\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(rs)));
}

extern "C" __attribute__((ms_abi)) void CmdList_SetComputeRootDescriptorTable(
    void* self, uint32_t root_parameter_index, uint64_t base_descriptor_ptr) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_compute_table_calls;
    if (!cl || base_descriptor_ptr == 0ULL) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetComputeRootTable,
        .gpu_desc_handle = base_descriptor_ptr,
        .a = root_parameter_index
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_SetGraphicsRootDescriptorTable(
    void* self, uint32_t root_parameter_index, uint64_t base_descriptor_ptr) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_root_table_calls;
    if (!cl || base_descriptor_ptr == 0ULL) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetGraphicsRootTable,
        .gpu_desc_handle = base_descriptor_ptr,
        .a = root_parameter_index
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_SetComputeRoot32BitConstants(
    void* self, uint32_t root_parameter_index, uint32_t num_values, const void* p_src_data, uint32_t dest_offset) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_set_compute_consts_calls;
    if (!cl || !p_src_data || num_values == 0U) return;
    const auto* words = static_cast<const uint32_t*>(p_src_data);
    RecordedCmd cmd{};
    cmd.kind = RecordedCmd::Kind::SetComputeRootConstants;
    cmd.a    = root_parameter_index;
    cmd.b    = dest_offset;
    cmd.constants.assign(words, words + num_values);
    cl->commands.push_back(std::move(cmd));
}

extern "C" __attribute__((ms_abi)) void CmdList_IASetVertexBuffers(
    void* self, uint32_t start_slot, uint32_t num_views, const GuestVertexBufferView* p_views) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl || !p_views || num_views == 0U) return;
    RecordedCmd cmd{};
    cmd.kind = RecordedCmd::Kind::SetVb;
    cmd.a    = start_slot;
    cmd.vbs.assign(p_views, p_views + num_views);
    cl->commands.push_back(std::move(cmd));
}

extern "C" __attribute__((ms_abi)) void CmdList_IASetIndexBuffer(void* self, const GuestIndexBufferView* p_view) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl || !p_view) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::SetIb,
        .ib = *p_view
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_CopyResource(void* self, void* p_dst_res, void* p_src_res) {
    auto* cl  = static_cast<GuestCmdListObject*>(self);
    auto* dst = static_cast<GuestResourceObject*>(p_dst_res);
    auto* src = static_cast<GuestResourceObject*>(p_src_res);
    if (tl_stats) ++tl_stats->com_copy_resource_calls;
    if (!cl || !dst || !src) return;
    const uint64_t bytes = std::min(dst->size_bytes, src->size_bytes);
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::CopyResource,
        .src_va = src->guest_va,
        .dst_va = dst->guest_va,
        .copy_bytes = bytes
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_CopyBufferRegion(
    void* self,
    void* p_dst_buf,
    uint64_t dst_offset,
    void* p_src_buf,
    uint64_t src_offset,
    uint64_t num_bytes) {
    auto* cl  = static_cast<GuestCmdListObject*>(self);
    auto* dst = static_cast<GuestResourceObject*>(p_dst_buf);
    auto* src = static_cast<GuestResourceObject*>(p_src_buf);
    if (tl_stats) ++tl_stats->com_copy_buffer_region_calls;
    if (!cl || !dst || !src || num_bytes == 0ULL) return;
    if (src_offset + num_bytes > src->size_bytes || dst_offset + num_bytes > dst->size_bytes) return;
    cl->commands.push_back(RecordedCmd{
        .kind = RecordedCmd::Kind::CopyBufferRegion,
        .src_va = src->guest_va + src_offset,
        .dst_va = dst->guest_va + dst_offset,
        .copy_bytes = num_bytes
    });
}

extern "C" __attribute__((ms_abi)) void CmdList_OMSetRenderTargets(
    void* self,
    uint32_t num_rt_descriptors,
    const uint64_t* p_rt_descriptors,
    uint32_t rts_single_handle,
    const uint64_t* p_ds_descriptor) {
    (void)rts_single_handle;
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    RecordedCmd cmd{};
    cmd.kind = RecordedCmd::Kind::OMSetRenderTargets;
    if (p_rt_descriptors && num_rt_descriptors > 0U) {
        for (uint32_t i = 0; i < num_rt_descriptors && i < 8U; ++i) {
            cmd.rtv_handles.push_back(p_rt_descriptors[i]);
        }
    }
    cmd.dsv_handle = p_ds_descriptor ? *p_ds_descriptor : 0ULL;
    cl->commands.push_back(std::move(cmd));
}

extern "C" __attribute__((ms_abi)) void CmdList_ClearDepthStencilView(
    void* self,
    uint64_t dsv_handle,
    uint32_t clear_flags,
    float depth,
    uint8_t stencil,
    uint32_t num_rects,
    const void* p_rects) {
    (void)num_rects;
    (void)p_rects;
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    RecordedCmd cmd{};
    cmd.kind          = RecordedCmd::Kind::ClearDepthStencilView;
    cmd.dsv_handle    = dsv_handle;
    cmd.a             = clear_flags;
    cmd.clear_depth   = depth;
    cmd.clear_stencil = stencil;
    cl->commands.push_back(std::move(cmd));
}

extern "C" __attribute__((ms_abi)) void CmdList_ClearRenderTargetView(
    void* self,
    uint64_t rtv_handle,
    const float color_rgba[4],
    uint32_t num_rects,
    const void* p_rects) {
    (void)num_rects;
    (void)p_rects;
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (!cl) return;
    RecordedCmd cmd{};
    cmd.kind = RecordedCmd::Kind::ClearRenderTargetView;
    cmd.rtv_handles.push_back(rtv_handle);
    if (color_rgba) {
        std::memcpy(cmd.clear_color, color_rgba, sizeof(cmd.clear_color));
    }
    cl->commands.push_back(std::move(cmd));
}

extern "C" __attribute__((ms_abi)) int32_t CmdList_Close(void* self) {
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_close_cmdlist_calls;
    if (!cl) return static_cast<int32_t>(0x80070057U);
    cl->is_closed = true;
    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::Close(CmdList=0x%012llX) -> Closed.\n", static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(cl))));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t CmdList_Reset(void* self, void* p_alloc, void* p_init_state) {
    (void)p_alloc;
    auto* cl = static_cast<GuestCmdListObject*>(self);
    if (tl_stats) ++tl_stats->com_reset_cmdlist_calls;
    if (!cl) return static_cast<int32_t>(0x80070057U);
    cl->commands.clear();
    cl->bound_root_sig = nullptr;
    cl->bound_compute_root_sig = nullptr;
    cl->bound_srv_heap = nullptr;
    cl->bound_sampler_heap = nullptr;
    cl->is_closed = false;
    if (p_init_state) {
        CmdList_SetPipelineState(cl, p_init_state);
    }
    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::Reset(CmdList=0x%012llX, InitPSO=0x%012llX) -> Ready.\n", static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(cl))), static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(p_init_state))));
    return 0;
}

struct GuestSwapChainObject {
    GuestComHeader header;
    uint32_t       buffer_count = 3U;
};

extern "C" __attribute__((ms_abi)) int32_t SwapChain_Present(void* self, uint32_t sync_interval, uint32_t flags) {
    (void)flags;
    auto* sc = static_cast<GuestSwapChainObject*>(self);
    if (tl_stats) ++tl_stats->com_swapchain_present_calls;
    if (!sc || !sc->header.gx12) return static_cast<int32_t>(0x80070057U);
    if (!sc->header.gx12->PresentFrame(sync_interval)) return static_cast<int32_t>(0x80004005U);
    std::fprintf(stdout, "[COM_VTBL] IDXGISwapChain::Present(SwapChain=0x%012llX, SyncInterval=%u, Flags=0x%X) -> OK.\n",
                 static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(sc))),
                 sync_interval, flags);
    return 0;
}
struct GuestDxgiFactoryObject {
    GuestComHeader header;
};

extern "C" __attribute__((ms_abi)) int32_t Factory_CreateSwapChain(void* self, void* device_or_queue, const void* swapchain_desc, void** pp_swapchain) {
    (void)device_or_queue;
    auto* factory = static_cast<GuestDxgiFactoryObject*>(self);
    if (tl_stats) ++tl_stats->com_factory_create_swapchain_calls;
    if (!factory || !factory->header.gx12 || !pp_swapchain) return static_cast<int32_t>(0x80070057U);
    uint32_t buffer_count = 3U;
    if (swapchain_desc) {
        const uint32_t desc_count = *reinterpret_cast<const uint32_t*>(static_cast<const uint8_t*>(swapchain_desc) + 12U);
        if (desc_count >= 1U && desc_count <= 16U) buffer_count = desc_count;
    }
    void* sc = CreateGuestSwapChain(factory->header.gx12, buffer_count);
    if (!sc) return static_cast<int32_t>(0x8007000EU);
    *pp_swapchain = sc;
    std::fprintf(stdout, "[COM_VTBL] IDXGIFactory::CreateSwapChain(Factory=0x%012llX, SwapChain=0x%012llX, Buffers=%u) -> OK.\n",
                 static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(factory))),
                 static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(sc))),
                 buffer_count);
    return 0;
}
// ID3D12CommandQueue vtable methods (Slot 10 = ExecuteCommandLists, Slot 14 = Signal, Slot 15 = Wait)
extern "C" __attribute__((ms_abi)) void Queue_ExecuteCommandLists(
    void* self, uint32_t num_cmd_lists, void* const* pp_cmd_lists) {
    auto* q = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_execute_cmdlists_calls;
    if (!q || !q->gx12 || !pp_cmd_lists) return;

    for (uint32_t i = 0; i < num_cmd_lists; ++i) {
        auto* cl = static_cast<GuestCmdListObject*>(pp_cmd_lists[i]);
        if (!cl) continue;
        for (const auto& cmd : cl->commands) {
            if (cmd.kind == RecordedCmd::Kind::SetPso && cmd.pso) {
                bool bound_via_host_pso = false;
                if (cmd.pso->host_pso) {
                    bound_via_host_pso = q->gx12->SetPipelineState(cmd.pso->host_pso);
                }
                if (!bound_via_host_pso) {
                    if (cmd.pso->is_compute) {
                        if (!cmd.pso->cs_isa.empty() && cmd.pso->cs_isa[0] == 0x07230203U) {
                            (void)q->gx12->BindComputeShaderSpirv(cmd.pso->cs_isa);
                        } else {
                            q->gx12->SetComputeShaderMicrocode(cmd.pso->cs_isa);
                        }
                    } else {
                        if (!cmd.pso->vs_isa.empty() && !cmd.pso->ps_isa.empty() &&
                            cmd.pso->vs_isa[0] == 0x07230203U && cmd.pso->ps_isa[0] == 0x07230203U) {
                            (void)q->gx12->BindGraphicsShadersSpirv(cmd.pso->vs_isa, cmd.pso->ps_isa);
                        } else {
                            q->gx12->SetGraphicsShaderMicrocode(cmd.pso->vs_isa, cmd.pso->ps_isa);
                        }
                    }
                }
            } else if (cmd.kind == RecordedCmd::Kind::SetRootSig) {
                q->gx12->SetGraphicsRootSignature(reinterpret_cast<uint64_t>(cmd.root_sig));
            } else if (cmd.kind == RecordedCmd::Kind::SetComputeRootSig) {
                q->gx12->SetComputeRootSignature(reinterpret_cast<uint64_t>(cmd.root_sig));
            } else if (cmd.kind == RecordedCmd::Kind::SetDescriptorHeaps) {
                q->gx12->SetDescriptorHeaps(
                    reinterpret_cast<uint64_t>(cmd.srv_heap),
                    reinterpret_cast<uint64_t>(cmd.sampler_heap));
            } else if (cmd.kind == RecordedCmd::Kind::ResourceBarrier) {
                (void)q->gx12->TransitionResourceState(
                    cmd.dst_va,
                    static_cast<D3D12_RESOURCE_STATES>(cmd.b),
                    static_cast<D3D12_RESOURCE_STATES>(cmd.c));
                if (tl_stats) {
                    tl_stats->last_barrier_type        = cmd.a;
                    tl_stats->last_barrier_resource_va = cmd.dst_va;
                }
                std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::ResourceBarrier(Type=%u, ResVA=0x%012llX, %u->%u) -> Synced on Gx12Context.\n",
                             cmd.a,
                             static_cast<unsigned long long>(cmd.dst_va),
                             cmd.b,
                             cmd.c);
            } else if (cmd.kind == RecordedCmd::Kind::CopyResource || cmd.kind == RecordedCmd::Kind::CopyBufferRegion) {
                if (cmd.src_va != 0ULL && cmd.dst_va != 0ULL && cmd.copy_bytes > 0ULL) {
                    std::memcpy(
                        reinterpret_cast<void*>(cmd.dst_va),
                        reinterpret_cast<const void*>(cmd.src_va),
                        static_cast<size_t>(cmd.copy_bytes));
                    std::atomic_thread_fence(std::memory_order_seq_cst);
                    if (tl_stats) tl_stats->last_copied_bytes = cmd.copy_bytes;
                    std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::%s(0x%012llX -> 0x%012llX, Bytes=%llu) -> Staged to Gx12Context.\n",
                                 cmd.kind == RecordedCmd::Kind::CopyResource ? "CopyResource" : "CopyBufferRegion",
                                 static_cast<unsigned long long>(cmd.src_va),
                                 static_cast<unsigned long long>(cmd.dst_va),
                                 static_cast<unsigned long long>(cmd.copy_bytes));
                }
            } else if (cmd.kind == RecordedCmd::Kind::OMSetRenderTargets) {
                q->gx12->OMSetRenderTargets(
                    static_cast<uint32_t>(cmd.rtv_handles.size()),
                    cmd.rtv_handles.empty() ? nullptr : cmd.rtv_handles.data(),
                    cmd.dsv_handle);
            } else if (cmd.kind == RecordedCmd::Kind::ClearRenderTargetView) {
                const uint64_t rtv_h = cmd.rtv_handles.empty() ? 0ULL : cmd.rtv_handles[0];
                q->gx12->ClearRenderTargetView(rtv_h, cmd.clear_color);
            } else if (cmd.kind == RecordedCmd::Kind::ClearDepthStencilView) {
                q->gx12->ClearDepthStencilView(cmd.dsv_handle, cmd.a, cmd.clear_depth, cmd.clear_stencil);
            } else if (cmd.kind == RecordedCmd::Kind::SetGraphicsRootTable && cmd.gpu_desc_handle != 0ULL) {
                const auto* entry = reinterpret_cast<const GuestDescriptorEntry*>(cmd.gpu_desc_handle);
                uint32_t slot = 0U;
                if (entry->magic == 0x53525631U || entry->magic == 0x43425631U ||
                    entry->magic == 0x55415631U || entry->magic == 0x534D5031U) {
                    slot = entry->bindless_slot;
                }
                q->gx12->SetGraphicsRootDescriptorTable(cmd.a, cmd.gpu_desc_handle, slot);
                slot = q->gx12->GetBoundGraphicsDescriptorSlot(cmd.a);
                if (tl_stats) tl_stats->last_sgpr_bound_slot = slot;
                std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetGraphicsRootDescriptorTable(RootParam=%u, Desc=0x%012llX) -> SGPR[%u]=#%u\n",
                             cmd.a,
                             static_cast<unsigned long long>(cmd.gpu_desc_handle),
                             cmd.a,
                             slot);
            } else if (cmd.kind == RecordedCmd::Kind::SetComputeRootTable && cmd.gpu_desc_handle != 0ULL) {
                const auto* entry = reinterpret_cast<const GuestDescriptorEntry*>(cmd.gpu_desc_handle);
                uint32_t slot = 0U;
                if (entry->magic == 0x53525631U || entry->magic == 0x43425631U ||
                    entry->magic == 0x55415631U || entry->magic == 0x534D5031U) {
                    slot = entry->bindless_slot;
                }
                q->gx12->SetComputeRootDescriptorTable(cmd.a, cmd.gpu_desc_handle, slot);
                slot = q->gx12->GetBoundComputeDescriptorSlot(cmd.a);
                if (tl_stats) tl_stats->last_compute_sgpr_slot = slot;
                std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetComputeRootDescriptorTable(RootParam=%u, Desc=0x%012llX) -> CS_SGPR[%u]=#%u\n",
                             cmd.a,
                             static_cast<unsigned long long>(cmd.gpu_desc_handle),
                             cmd.a,
                             slot);
            } else if (cmd.kind == RecordedCmd::Kind::SetComputeRootConstants && !cmd.constants.empty()) {
                q->gx12->SetComputeRoot32BitConstants(
                    cmd.a,
                    static_cast<uint32_t>(cmd.constants.size()),
                    cmd.constants.data(),
                    cmd.b);
                std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::SetComputeRoot32BitConstants(RootParam=%u, Words=%zu, Offset=%u)\n",
                             cmd.a, cmd.constants.size(), cmd.b);
            } else if (cmd.kind == RecordedCmd::Kind::SetVb && !cmd.vbs.empty()) {
                std::vector<D3D12_VERTEX_BUFFER_VIEW> views;
                views.reserve(cmd.vbs.size());
                for (const auto& vb : cmd.vbs) {
                    views.push_back(D3D12_VERTEX_BUFFER_VIEW{
                        .BufferLocation = vb.buffer_location,
                        .SizeInBytes    = vb.size_in_bytes,
                        .StrideInBytes  = vb.stride_in_bytes
                    });
                }
                q->gx12->IASetVertexBuffers(cmd.a, static_cast<uint32_t>(views.size()), views.data());
            } else if (cmd.kind == RecordedCmd::Kind::SetIb) {
                q->gx12->IASetIndexBuffer(
                    cmd.ib.buffer_location,
                    reinterpret_cast<const void*>(cmd.ib.buffer_location),
                    cmd.ib.size_in_bytes,
                    cmd.ib.format == 42U);
            } else if (cmd.kind == RecordedCmd::Kind::DrawInstanced) {
                (void)q->gx12->DrawInstanced(cmd.a, cmd.b, cmd.c, cmd.e);
            } else if (cmd.kind == RecordedCmd::Kind::DrawIndexedInstanced) {
                (void)q->gx12->DrawIndexedInstanced(cmd.a, cmd.b, cmd.c, cmd.d, cmd.e);
            } else if (cmd.kind == RecordedCmd::Kind::Dispatch) {
                std::vector<uint32_t> vgpr_inout(64, 0u);
                (void)q->gx12->DispatchCompute(cmd.a, cmd.b, cmd.c, vgpr_inout);
                std::fprintf(stdout, "[COM_VTBL] ID3D12GraphicsCommandList::Dispatch(%u, %u, %u) -> Executed on Gx12Context.\n",
                             cmd.a, cmd.b, cmd.c);
            }
        }
        cl->commands.clear();
    }
    std::fprintf(stdout, "[COM_VTBL] ID3D12CommandQueue::ExecuteCommandLists(Count=%u) -> Submitted to Gx12Context.\n",
                 num_cmd_lists);
}

extern "C" __attribute__((ms_abi)) int32_t Queue_Signal(void* self, void* p_fence, uint64_t value) {
    auto* q = static_cast<GuestComHeader*>(self);
    auto* fence = static_cast<GuestFenceObject*>(p_fence);
    if (tl_stats) ++tl_stats->com_queue_signal_calls;
    if (!q || !fence) return static_cast<int32_t>(0x80070057U);
    if (q->gx12) {
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    fence->completed_value.store(value, std::memory_order_release);
    if (tl_stats) tl_stats->last_fence_value = value;
    NotifyFenceWaiters(fence, value);
    std::fprintf(stdout, "[COM_VTBL] ID3D12CommandQueue::Signal(Fence=0x%012llX, Value=%llu) -> Signaled.\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(fence)),
                 static_cast<unsigned long long>(value));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Queue_Wait(void* self, void* p_fence, uint64_t value) {
    auto* q = static_cast<GuestComHeader*>(self);
    auto* fence = static_cast<GuestFenceObject*>(p_fence);
    if (tl_stats) ++tl_stats->com_queue_wait_calls;
    if (!q || !fence) return static_cast<int32_t>(0x80070057U);
    for (int spins = 0; spins < 100000; ++spins) {
        if (fence->completed_value.load(std::memory_order_acquire) >= value) {
            if (q->gx12) {
                std::atomic_thread_fence(std::memory_order_seq_cst);
            }
            if (tl_stats) tl_stats->last_fence_value = value;
            std::fprintf(stdout, "[COM_VTBL] ID3D12CommandQueue::Wait(Fence=0x%012llX, Value=%llu) -> Passed.\n",
                         static_cast<unsigned long long>(reinterpret_cast<uint64_t>(fence)),
                         static_cast<unsigned long long>(value));
            return 0;
        }
        std::this_thread::yield();
    }
    return static_cast<int32_t>(0x00000102U);
}

// ID3D12Device vtable methods
extern "C" __attribute__((ms_abi)) int32_t Alloc_Reset(void* self) {
    auto* alloc = static_cast<GuestCmdAllocatorObject*>(self);
    if (tl_stats) ++tl_stats->com_reset_allocator_calls;
    if (!alloc) return static_cast<int32_t>(0x80070057U);
    if (alloc->header.gx12) {
        std::atomic_thread_fence(std::memory_order_seq_cst);
    }
    ++alloc->reset_count;
    std::fprintf(stdout, "[COM_VTBL] ID3D12CommandAllocator::Reset(Alloc=0x%012llX, Count=%u) -> Recycled on Gx12Context.\n", static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(alloc))), alloc->reset_count);
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateCommandAllocator(void* self, uint32_t type, const void* riid, void** pp_cmd_allocator) {
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (!dev || !pp_cmd_allocator) return static_cast<int32_t>(0x80070057U);
    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);
    auto* alloc = new (blk) GuestCmdAllocatorObject{};
    auto* vtbl  = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 16; ++i) vtbl[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_NotImplemented));
    vtbl[0] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_QueryInterface));
    vtbl[1] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_AddRef));
    vtbl[2] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_Release));
    vtbl[8] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Alloc_Reset));
    alloc->header.lp_vtbl   = vtbl;
    alloc->header.ref_count = 1U;
    alloc->header.magic     = 0x44334131U;
    alloc->header.gx12      = dev->gx12;
    alloc->type             = type;
    *pp_cmd_allocator       = alloc;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateCommandAllocator(Type=%u) -> AllocHandle=0x%012llX\n", type, static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(alloc))));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateCommandQueue(
    void* self, const void* p_desc, const void* riid, void** pp_command_queue) {
    (void)p_desc;
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_queue_calls;
    if (!dev || !pp_command_queue) return static_cast<int32_t>(0x80070057U);

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);
    auto* q_obj = static_cast<GuestComHeader*>(blk);
    auto* vtbl  = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 32; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0]  = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1]  = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2]  = reinterpret_cast<uint64_t>(&Com_Release);
    vtbl[10] = reinterpret_cast<uint64_t>(&Queue_ExecuteCommandLists);
    vtbl[14] = reinterpret_cast<uint64_t>(&Queue_Signal);
    vtbl[15] = reinterpret_cast<uint64_t>(&Queue_Wait);

    q_obj->lp_vtbl   = vtbl;
    q_obj->ref_count = 1U;
    q_obj->magic     = 0x44335131U;
    q_obj->gx12      = dev->gx12;
    *pp_command_queue = q_obj;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateCommandQueue -> QueueHandle=0x%012llX\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(q_obj)));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateGraphicsPipelineState(
    void* self, const GuestGraphicsPsoDesc* p_desc, const void* riid, void** pp_pipeline_state) {
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_pso_calls;
    if (!dev || !p_desc || !pp_pipeline_state) return static_cast<int32_t>(0x80070057U);

    ID3D12PipelineState* host_pso = nullptr;
    if (dev->gx12) {
        D3D12_GRAPHICS_PIPELINE_STATE_DESC d3d_desc{};
        d3d_desc.VS.pShaderBytecode = p_desc->vs.p_shader_bytecode;
        d3d_desc.VS.BytecodeLength  = p_desc->vs.bytecode_length;
        d3d_desc.PS.pShaderBytecode = p_desc->ps.p_shader_bytecode;
        d3d_desc.PS.BytecodeLength  = p_desc->ps.bytecode_length;
        d3d_desc.DS.pShaderBytecode = p_desc->ds.p_shader_bytecode;
        d3d_desc.DS.BytecodeLength  = p_desc->ds.bytecode_length;
        d3d_desc.HS.pShaderBytecode = p_desc->hs.p_shader_bytecode;
        d3d_desc.HS.BytecodeLength  = p_desc->hs.bytecode_length;
        d3d_desc.GS.pShaderBytecode = p_desc->gs.p_shader_bytecode;
        d3d_desc.GS.BytecodeLength  = p_desc->gs.bytecode_length;
        d3d_desc.NumRenderTargets   = 1U;
        d3d_desc.RTVFormats[0]      = DXGI_FORMAT_R8G8B8A8_UNORM;
        const HRESULT hr = dev->gx12->GetOrCreatePsoCache().CreateGraphicsPipelineStateX(&d3d_desc, &host_pso);
        if (FAILED(hr)) {
            return static_cast<int32_t>(hr);
        }
    }

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) {
        if (host_pso) host_pso->Release();
        return static_cast<int32_t>(0x8007000EU);
    }
    auto* pso = new (blk) GuestPsoObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x200);
    for (int i = 0; i < 16; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0] = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1] = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2] = reinterpret_cast<uint64_t>(&Com_Release);

    pso->header.lp_vtbl   = vtbl;
    pso->header.ref_count = 1U;
    pso->header.magic     = 0x44335031U;
    pso->header.gx12      = dev->gx12;
    pso->is_compute       = false;
    pso->host_pso         = host_pso;

    if (p_desc->vs.p_shader_bytecode && p_desc->vs.bytecode_length >= 4) {
        const size_t dwords = p_desc->vs.bytecode_length / 4;
        const auto* src = static_cast<const uint32_t*>(p_desc->vs.p_shader_bytecode);
        pso->vs_isa.assign(src, src + dwords);
    }
    if (p_desc->ps.p_shader_bytecode && p_desc->ps.bytecode_length >= 4) {
        const size_t dwords = p_desc->ps.bytecode_length / 4;
        const auto* src = static_cast<const uint32_t*>(p_desc->ps.p_shader_bytecode);
        pso->ps_isa.assign(src, src + dwords);
    }
    if (dev->gx12 && host_pso) {
        (void)dev->gx12->SetPipelineState(host_pso);
    } else if (dev->gx12 && !pso->vs_isa.empty() && !pso->ps_isa.empty()) {
        dev->gx12->SetGraphicsShaderMicrocode(pso->vs_isa, pso->ps_isa);
    }
    *pp_pipeline_state = pso;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateGraphicsPipelineState(VS=%zuB, PS=%zuB) -> PsoHandle=0x%012llX\n",
                 p_desc->vs.bytecode_length, p_desc->ps.bytecode_length,
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(pso)));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateComputePipelineState(
    void* self, const GuestComputePsoDesc* p_desc, const void* riid, void** pp_pipeline_state) {
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_compute_pso_calls;
    if (!dev || !p_desc || !pp_pipeline_state) return static_cast<int32_t>(0x80070057U);

    ID3D12PipelineState* host_pso = nullptr;
    if (dev->gx12) {
        D3D12_COMPUTE_PIPELINE_STATE_DESC d3d_desc{};
        d3d_desc.CS.pShaderBytecode = p_desc->cs.p_shader_bytecode;
        d3d_desc.CS.BytecodeLength  = p_desc->cs.bytecode_length;
        d3d_desc.NodeMask           = p_desc->node_mask;
        const HRESULT hr = dev->gx12->GetOrCreatePsoCache().CreateComputePipelineStateX(&d3d_desc, &host_pso);
        if (FAILED(hr)) {
            return static_cast<int32_t>(hr);
        }
    }

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) {
        if (host_pso) host_pso->Release();
        return static_cast<int32_t>(0x8007000EU);
    }
    auto* pso = new (blk) GuestPsoObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x200);
    for (int i = 0; i < 16; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0] = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1] = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2] = reinterpret_cast<uint64_t>(&Com_Release);

    pso->header.lp_vtbl   = vtbl;
    pso->header.ref_count = 1U;
    pso->header.magic     = 0x44334331U;
    pso->header.gx12      = dev->gx12;
    pso->is_compute       = true;
    pso->host_pso         = host_pso;

    if (p_desc->cs.p_shader_bytecode && p_desc->cs.bytecode_length >= 4) {
        const size_t dwords = p_desc->cs.bytecode_length / 4;
        const auto* src = static_cast<const uint32_t*>(p_desc->cs.p_shader_bytecode);
        pso->cs_isa.assign(src, src + dwords);
    }
    if (dev->gx12 && host_pso) {
        (void)dev->gx12->SetPipelineState(host_pso);
    } else if (dev->gx12 && !pso->cs_isa.empty()) {
        dev->gx12->SetComputeShaderMicrocode(pso->cs_isa);
    }
    *pp_pipeline_state = pso;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateComputePipelineState(CS=%zuB) -> ComputePsoHandle=0x%012llX\n",
                 p_desc->cs.bytecode_length,
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(pso)));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateCommandList(
    void* self, uint32_t node_mask, uint32_t type, void* p_alloc, void* p_init_state, const void* riid, void** pp_cmd_list) {
    (void)node_mask;
    (void)type;
    (void)p_alloc;
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (!dev || !pp_cmd_list) return static_cast<int32_t>(0x80070057U);

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);
    auto* cl = new (blk) GuestCmdListObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x200);
    for (int i = 0; i < 64; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0]  = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1]  = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2]  = reinterpret_cast<uint64_t>(&Com_Release);
    vtbl[4]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&CmdList_Reset));
    vtbl[9]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&CmdList_Close));
    vtbl[12] = reinterpret_cast<uint64_t>(&CmdList_DrawInstanced);
    vtbl[13] = reinterpret_cast<uint64_t>(&CmdList_DrawIndexedInstanced);
    vtbl[14] = reinterpret_cast<uint64_t>(&CmdList_Dispatch);
    vtbl[15] = reinterpret_cast<uint64_t>(&CmdList_CopyBufferRegion);
    vtbl[17] = reinterpret_cast<uint64_t>(&CmdList_CopyResource);
    vtbl[25] = reinterpret_cast<uint64_t>(&CmdList_SetPipelineState);
    vtbl[26] = reinterpret_cast<uint64_t>(&CmdList_ResourceBarrier);
    vtbl[28] = reinterpret_cast<uint64_t>(&CmdList_SetDescriptorHeaps);
    vtbl[29] = reinterpret_cast<uint64_t>(&CmdList_SetComputeRootSignature);
    vtbl[30] = reinterpret_cast<uint64_t>(&CmdList_SetGraphicsRootSignature);
    vtbl[31] = reinterpret_cast<uint64_t>(&CmdList_SetComputeRootDescriptorTable);
    vtbl[32] = reinterpret_cast<uint64_t>(&CmdList_SetGraphicsRootDescriptorTable);
    vtbl[35] = reinterpret_cast<uint64_t>(&CmdList_SetComputeRoot32BitConstants);
    vtbl[43] = reinterpret_cast<uint64_t>(&CmdList_IASetIndexBuffer);
    vtbl[44] = reinterpret_cast<uint64_t>(&CmdList_IASetVertexBuffers);
    vtbl[46] = reinterpret_cast<uint64_t>(&CmdList_OMSetRenderTargets);
    vtbl[47] = reinterpret_cast<uint64_t>(&CmdList_ClearDepthStencilView);
    vtbl[48] = reinterpret_cast<uint64_t>(&CmdList_ClearRenderTargetView);

    cl->header.lp_vtbl   = vtbl;
    cl->header.ref_count = 1U;
    cl->header.magic     = 0x44334C31U;
    cl->header.gx12      = dev->gx12;
    if (p_init_state) {
        CmdList_SetPipelineState(cl, p_init_state);
    }
    *pp_cmd_list = cl;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateCommandList -> CmdListHandle=0x%012llX\n",
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(cl)));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateDescriptorHeap(
    void* self, const GuestDescriptorHeapDesc* p_desc, const void* riid, void** pp_heap) {
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_descheap_calls;
    if (!dev || !p_desc || !pp_heap) return static_cast<int32_t>(0x80070057U);

    const uint32_t count = std::max<uint32_t>(1U, p_desc->num_descriptors);
    const size_t table_bytes = static_cast<size_t>(count) * sizeof(GuestDescriptorEntry);
    void* blk = AllocComArenaBlock(0x1000 + table_bytes);
    if (!blk) return static_cast<int32_t>(0x8007000EU);

    auto* heap = new (blk) GuestDescriptorHeapObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 16; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0]  = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1]  = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2]  = reinterpret_cast<uint64_t>(&Com_Release);
    vtbl[9]  = reinterpret_cast<uint64_t>(&Heap_GetCPUDescriptorHandleForHeapStart);
    vtbl[10] = reinterpret_cast<uint64_t>(&Heap_GetGPUDescriptorHandleForHeapStart);

    heap->header.lp_vtbl   = vtbl;
    heap->header.ref_count = 1U;
    heap->header.magic     = 0x44334831U;
    heap->header.gx12      = dev->gx12;
    heap->heap_type        = p_desc->type;
    heap->num_descriptors  = count;
    heap->increment_size   = sizeof(GuestDescriptorEntry);
    heap->table_base_va    = reinterpret_cast<uint64_t>(blk) + 0x400ULL;

    if (dev->gx12) {
        dev->gx12->RegisterDescriptorHeap(scarlett::gx12::DescriptorHeapRecord{
            .handle_id       = reinterpret_cast<uint64_t>(heap),
            .type            = static_cast<D3D12_DESCRIPTOR_HEAP_TYPE>(p_desc->type),
            .num_descriptors = count,
            .cpu_start       = heap->table_base_va,
            .gpu_start       = heap->table_base_va,
            .increment_size  = sizeof(GuestDescriptorEntry)
        });
    }

    *pp_heap = heap;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateDescriptorHeap(Type=%u, Count=%u) -> HeapHandle=0x%012llX (Start=0x%012llX)\n",
                 p_desc->type, count,
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(heap)),
                 static_cast<unsigned long long>(heap->table_base_va));
    return 0;
}

extern "C" __attribute__((ms_abi)) uint32_t Dev_GetDescriptorHandleIncrementSize(void* self, uint32_t descriptor_heap_type) {
    (void)self;
    (void)descriptor_heap_type;
    return sizeof(GuestDescriptorEntry);
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateRootSignature(
    void* self, uint32_t node_mask, const void* p_blob, size_t blob_bytes, const void* riid, void** pp_root_sig) {
    (void)node_mask;
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_rootsig_calls;
    if (!dev || !pp_root_sig) return static_cast<int32_t>(0x80070057U);

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);

    uint64_t h = 14695981039346656037ULL;
    if (p_blob && blob_bytes > 0) {
        const auto* bytes = static_cast<const uint8_t*>(p_blob);
        for (size_t i = 0; i < blob_bytes; ++i) {
            h ^= bytes[i];
            h *= 1099511628211ULL;
        }
    }

    auto* rs   = new (blk) GuestRootSignatureObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 12; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0] = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1] = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2] = reinterpret_cast<uint64_t>(&Com_Release);

    rs->header.lp_vtbl   = vtbl;
    rs->header.ref_count = 1U;
    rs->header.magic     = 0x44335331U;
    rs->header.gx12      = dev->gx12;
    rs->blob_bytes       = blob_bytes;
    rs->blob_hash        = h;
    if (dev->gx12) {
        dev->gx12->RegisterRootSignature(reinterpret_cast<uint64_t>(rs), h, blob_bytes);
    }
    *pp_root_sig         = rs;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateRootSignature(Blob=%zuB, Hash=0x%016llX) -> RootSigHandle=0x%012llX\n",
                 blob_bytes,
                 static_cast<unsigned long long>(h),
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(rs)));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateFence(
    void* self, uint64_t initial_value, uint32_t flags, const void* riid, void** pp_fence) {
    (void)flags;
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_fence_calls;
    if (!dev || !pp_fence) return static_cast<int32_t>(0x80070057U);

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);

    auto* fence = new (blk) GuestFenceObject{};
    auto* vtbl  = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    std::memset(vtbl, 0, 32 * sizeof(uint64_t));
    for (int i = 0; i < 32; ++i) {
        vtbl[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_NotImplemented));
    }
    vtbl[0] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_QueryInterface));
    vtbl[1] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_AddRef));
    vtbl[2] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_Release));
    vtbl[7] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Fence_GetCompletedValue));
    vtbl[8] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Fence_Signal));
    vtbl[9] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Fence_SetEventOnCompletion));

    fence->header.lp_vtbl   = vtbl;
    fence->header.ref_count = 1U;
    fence->header.magic     = 0x44334631U;
    fence->header.gx12      = dev->gx12;
    fence->completed_value.store(initial_value, std::memory_order_release);
    *pp_fence               = fence;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateFence(InitVal=%llu) -> FenceHandle=0x%012llX\n",
                 static_cast<unsigned long long>(initial_value),
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(fence)));
    return 0;
}

extern "C" __attribute__((ms_abi)) void Dev_CreateConstantBufferView(
    void* self,
    const GuestConstantBufferViewDesc* p_desc,
    uint64_t dest_descriptor_ptr) {
    auto* dev = static_cast<GuestComHeader*>(self);
    if (!dev || !dev->gx12 || !p_desc || dest_descriptor_ptr == 0ULL) return;

    const uint32_t bindless_slot = dev->gx12->CreateConstantBufferView(
        dest_descriptor_ptr, p_desc->buffer_location, p_desc->size_in_bytes);

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x43425631U; // 'CBV1'
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = p_desc->buffer_location;
    entry->byte_size     = p_desc->size_in_bytes;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateConstantBufferView(GPU_VA=0x%012llX, Bytes=%u) -> BindlessSlot=#%u @ Desc=0x%012llX\n",
                 static_cast<unsigned long long>(p_desc->buffer_location),
                 p_desc->size_in_bytes,
                 bindless_slot,
                 static_cast<unsigned long long>(dest_descriptor_ptr));
}

extern "C" __attribute__((ms_abi)) void Dev_CreateShaderResourceView(
    void* self,
    void* p_resource,
    const GuestShaderResourceViewDesc* p_desc,
    uint64_t dest_descriptor_ptr) {
    auto* dev = static_cast<GuestComHeader*>(self);
    auto* res = static_cast<GuestResourceObject*>(p_resource);
    if (tl_stats) ++tl_stats->com_create_srv_calls;
    if (!dev || !dev->gx12 || !res || dest_descriptor_ptr == 0ULL) return;

    const uint32_t view_dim = p_desc ? p_desc->view_dimension : 1U;
    const DXGI_FORMAT srv_fmt = (p_desc && p_desc->format != 0U)
                              ? static_cast<DXGI_FORMAT>(p_desc->format)
                              : (res->format != 0U ? static_cast<DXGI_FORMAT>(res->format) : DXGI_FORMAT_R8G8B8A8_UNORM);
    const uint32_t bindless_slot = dev->gx12->CreateShaderResourceView(
        dest_descriptor_ptr,
        res->guest_va,
        static_cast<size_t>(res->size_bytes),
        view_dim == 4U,
        std::max<uint32_t>(1U, res->width),
        std::max<uint32_t>(1U, res->height),
        srv_fmt,
        std::max<uint32_t>(1U, res->mip_levels));

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x53525631U;
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = res->guest_va;
    entry->byte_size     = res->size_bytes;
    if (tl_stats) tl_stats->last_bound_srv_slot = bindless_slot;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateShaderResourceView(Dim=%u, GPU_VA=0x%012llX) -> BindlessSlot=#%u @ Desc=0x%012llX\n",
                 view_dim,
                 static_cast<unsigned long long>(res->guest_va),
                 bindless_slot,
                 static_cast<unsigned long long>(dest_descriptor_ptr));
}

extern "C" __attribute__((ms_abi)) void Dev_CreateUnorderedAccessView(
    void* self,
    void* p_resource,
    void* p_counter_resource,
    const GuestUnorderedAccessViewDesc* p_desc,
    uint64_t dest_descriptor_ptr) {
    (void)p_counter_resource;
    auto* dev = static_cast<GuestComHeader*>(self);
    auto* res = static_cast<GuestResourceObject*>(p_resource);
    if (!dev || !dev->gx12 || !res || dest_descriptor_ptr == 0ULL) return;

    const uint32_t bindless_slot = dev->gx12->CreateUnorderedAccessView(
        dest_descriptor_ptr,
        res->guest_va,
        static_cast<size_t>(res->size_bytes),
        p_desc ? static_cast<DXGI_FORMAT>(p_desc->format) : DXGI_FORMAT_UNKNOWN);

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x55415631U; // 'UAV1'
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = res->guest_va;
    entry->byte_size     = res->size_bytes;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateUnorderedAccessView(GPU_VA=0x%012llX) -> BindlessSlot=#%u @ Desc=0x%012llX\n",
                 static_cast<unsigned long long>(res->guest_va),
                 bindless_slot,
                 static_cast<unsigned long long>(dest_descriptor_ptr));
}

extern "C" __attribute__((ms_abi)) void Dev_CreateRenderTargetView(
    void* self,
    void* p_resource,
    const D3D12_RENDER_TARGET_VIEW_DESC* p_desc,
    uint64_t dest_descriptor_ptr) {
    auto* dev = static_cast<GuestComHeader*>(self);
    auto* res = static_cast<GuestResourceObject*>(p_resource);
    if (!dev || !dev->gx12 || !res || dest_descriptor_ptr == 0ULL) return;

    const DXGI_FORMAT fmt = (p_desc && p_desc->Format != DXGI_FORMAT_UNKNOWN)
                          ? p_desc->Format
                          : (res->format != 0U ? static_cast<DXGI_FORMAT>(res->format) : DXGI_FORMAT_B8G8R8A8_UNORM);
    const uint32_t bindless_slot = dev->gx12->CreateRenderTargetView(
        dest_descriptor_ptr,
        res->guest_va,
        std::max<uint32_t>(1U, res->width),
        std::max<uint32_t>(1U, res->height),
        fmt);

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x52545631U; // 'RTV1'
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = res->guest_va;
    entry->byte_size     = res->size_bytes;
}

extern "C" __attribute__((ms_abi)) void Dev_CreateDepthStencilView(
    void* self,
    void* p_resource,
    const D3D12_DEPTH_STENCIL_VIEW_DESC* p_desc,
    uint64_t dest_descriptor_ptr) {
    auto* dev = static_cast<GuestComHeader*>(self);
    auto* res = static_cast<GuestResourceObject*>(p_resource);
    if (!dev || !dev->gx12 || !res || dest_descriptor_ptr == 0ULL) return;

    const DXGI_FORMAT fmt = (p_desc && p_desc->Format != DXGI_FORMAT_UNKNOWN)
                          ? p_desc->Format
                          : (res->format != 0U ? static_cast<DXGI_FORMAT>(res->format) : DXGI_FORMAT_D32_FLOAT);
    const uint32_t bindless_slot = dev->gx12->CreateDepthStencilView(
        dest_descriptor_ptr,
        res->guest_va,
        std::max<uint32_t>(1U, res->width),
        std::max<uint32_t>(1U, res->height),
        fmt);

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x44535631U; // 'DSV1'
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = res->guest_va;
    entry->byte_size     = res->size_bytes;
}

extern "C" __attribute__((ms_abi)) void Dev_CreateSampler(
    void* self,
    const D3D12_SAMPLER_DESC* p_desc,
    uint64_t dest_descriptor_ptr) {
    auto* dev = static_cast<GuestComHeader*>(self);
    if (!dev || !dev->gx12 || dest_descriptor_ptr == 0ULL) return;

    const D3D12_SAMPLER_DESC desc = p_desc ? *p_desc : D3D12_SAMPLER_DESC{};
    const uint32_t bindless_slot = dev->gx12->CreateSampler(dest_descriptor_ptr, desc);

    auto* entry = reinterpret_cast<GuestDescriptorEntry*>(dest_descriptor_ptr);
    entry->magic         = 0x534D5031U; // 'SMP1'
    entry->bindless_slot = bindless_slot;
    entry->resource_va   = dest_descriptor_ptr;
    entry->byte_size     = 0U;
}

extern "C" __attribute__((ms_abi)) int32_t Dev_CreateCommittedResource(
    void* self,
    const void* p_heap_props,
    uint32_t heap_flags,
    const GuestResourceDesc* p_desc,
    uint32_t initial_state,
    const void* p_clear_val,
    const void* riid,
    void** ppv_resource) {
    (void)p_heap_props;
    (void)heap_flags;
    (void)initial_state;
    (void)p_clear_val;
    (void)riid;
    auto* dev = static_cast<GuestComHeader*>(self);
    if (tl_stats) ++tl_stats->com_create_resource_calls;
    if (!dev || !p_desc || !ppv_resource) return static_cast<int32_t>(0x80070057U);

    const uint64_t pixel_stride = (p_desc->dimension == 3U /* TEXTURE2D */) ? 4ULL : 1ULL;
    const uint64_t raw_bytes = std::max<uint64_t>(256ULL, p_desc->width * std::max<uint32_t>(1U, p_desc->height) * pixel_stride);
    const size_t aligned = (static_cast<size_t>(raw_bytes) + 0xFFFULL) & ~0xFFFULL;
    const uint64_t res_va = tl_next_guest_alloc;
    if (mprotect(reinterpret_cast<void*>(res_va), aligned, PROT_READ | PROT_WRITE) != 0) {
        return static_cast<int32_t>(0x8007000EU);
    }
    tl_next_guest_alloc += aligned;

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);
    auto* res = new (blk) GuestResourceObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 24; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0]  = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1]  = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2]  = reinterpret_cast<uint64_t>(&Com_Release);
    vtbl[8]  = reinterpret_cast<uint64_t>(&Res_Map);
    vtbl[9]  = reinterpret_cast<uint64_t>(&Res_Unmap);
    vtbl[11] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Res_GetGPUVirtualAddress));

    res->header.lp_vtbl   = vtbl;
    res->header.ref_count = 1U;
    res->header.magic     = 0x44335231U;
    res->header.gx12      = dev->gx12;
    res->guest_va         = res_va;
    res->size_bytes       = raw_bytes;
    res->dimension        = p_desc->dimension;
    res->width            = static_cast<uint32_t>(p_desc->width);
    res->height           = p_desc->height;
    res->mip_levels       = p_desc->mip_levels ? p_desc->mip_levels : static_cast<uint16_t>(1U);
    res->format           = p_desc->format;
    if (dev->gx12) {
        dev->gx12->RegisterCommittedResource(scarlett::gx12::CommittedResourceRecord{
            .guest_va      = res_va,
            .size_bytes    = static_cast<size_t>(raw_bytes),
            .dimension     = static_cast<D3D12_RESOURCE_DIMENSION>(p_desc->dimension),
            .width         = res->width,
            .height        = res->height,
            .mip_levels    = res->mip_levels,
            .format        = static_cast<DXGI_FORMAT>(p_desc->format),
            .current_state = static_cast<D3D12_RESOURCE_STATES>(initial_state),
            .bindless_slot = 0U
        });
    }
    *ppv_resource         = res;
    std::fprintf(stdout, "[COM_VTBL] ID3D12Device::CreateCommittedResource(Dim=%u, Bytes=%llu) -> ResHandle=0x%012llX (GPU_VA=0x%012llX)\n",
                 p_desc->dimension,
                 static_cast<unsigned long long>(raw_bytes),
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(res)),
                 static_cast<unsigned long long>(res_va));
    return 0;
}

extern "C" __attribute__((ms_abi)) uint64_t HleMsAbi_VirtualAlloc(
    uint64_t lp_address,
    uint64_t dw_size,
    uint32_t fl_allocation_type,
    uint32_t fl_protect) {
    if (tl_stats) ++tl_stats->kernelx_calls;
    const size_t aligned = (static_cast<size_t>(dw_size) + 0xFFFULL) & ~0xFFFULL;
    if (aligned == 0) return 0;

    const bool reserve_only = (fl_allocation_type & MEM_RESERVE) != 0U && (fl_allocation_type & MEM_COMMIT) == 0U;
    const bool wants_commit = (fl_allocation_type & MEM_COMMIT) != 0U || fl_allocation_type == 0U;

    if (lp_address != 0ULL || aligned >= 4ULL * 1024ULL * 1024ULL) {
        void* p = scarlett::kernelx::GuestVirtualAllocLazy(
            reinterpret_cast<void*>(lp_address), dw_size, fl_allocation_type, fl_protect);
        return reinterpret_cast<uint64_t>(p);
    }

    if (wants_commit && !scarlett::kernelx::TryReserveCommitBudget(aligned)) {
        return 0;
    }

    const uint64_t target = tl_next_guest_alloc;
    if (!reserve_only) {
        int prot = PROT_READ | PROT_WRITE;
        if (fl_protect == PAGE_EXECUTE_READWRITE) prot = PROT_READ | PROT_WRITE | PROT_EXEC;
        else if (fl_protect == PAGE_EXECUTE_READ) prot = PROT_READ | PROT_EXEC;
        else if (fl_protect == PAGE_READONLY) prot = PROT_READ;
        else if (fl_protect == PAGE_NOACCESS) prot = PROT_NONE;
        if (mprotect(reinterpret_cast<void*>(target), aligned, prot) != 0) {
            if (wants_commit) scarlett::kernelx::ReleaseCommitBudget(aligned);
            return 0;
        }
    }
    tl_next_guest_alloc += aligned;
    std::fprintf(stdout, "[HLE_ABI] kernelx!VirtualAlloc(size=0x%zx) -> 0x%012llX\n",
                 aligned, static_cast<unsigned long long>(target));
    return target;
}

extern "C" __attribute__((ms_abi)) int32_t HleMsAbi_QueryPerformanceCounter(uint64_t* lp_performance_count) {
    if (tl_stats) ++tl_stats->kernelx_calls;
    if (!lp_performance_count) return 0;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    *lp_performance_count = static_cast<uint64_t>(ts.tv_sec) * 10000000ULL + static_cast<uint64_t>(ts.tv_nsec) / 100ULL;
    return 1;
}

extern "C" __attribute__((ms_abi)) int32_t Hle_D3D12CreateDevice(void* p_adapter, const void* p_create_params, const void* riid, void** pp_device) {
    if (tl_stats) ++tl_stats->hle_create_d3d12_device_calls;
    if (!pp_device) return static_cast<int32_t>(0x80070057U);
    if (!tl_gx12_ctx) return static_cast<int32_t>(0x80004005U);
    const int32_t hr = HleMsAbi_D3D12XboxCreateDevice(p_adapter, p_create_params, riid, pp_device);
    if (hr == 0 && *pp_device) {
        std::fprintf(stdout, "[HLE_ABI] d3d12!D3D12CreateDevice -> Device=0x%012llX (Gx12=0x%012llX)\n",
                     static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(*pp_device))),
                     static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(tl_gx12_ctx))));
    }
    return hr;
}

extern "C" __attribute__((ms_abi)) int32_t HleMsAbi_D3D12XboxCreateDevice(void* p_adapter, const void* p_create_params, const void* riid, void** pp_device) {
    (void)p_adapter;
    (void)p_create_params;
    (void)riid;
    if (tl_stats) ++tl_stats->d3d12x_calls;
    if (!pp_device) return static_cast<int32_t>(0x80070057U);
    scarlett::gx12::Gx12Context* gx12 = tl_gx12_ctx;
    if (!gx12) return static_cast<int32_t>(0x80004005U);

    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return static_cast<int32_t>(0x8007000EU);
    auto* dev_obj = static_cast<GuestComHeader*>(blk);
    auto* vtbl    = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 64; ++i) vtbl[i] = reinterpret_cast<uint64_t>(&Com_NotImplemented);
    vtbl[0]  = reinterpret_cast<uint64_t>(&Com_QueryInterface);
    vtbl[1]  = reinterpret_cast<uint64_t>(&Com_AddRef);
    vtbl[2]  = reinterpret_cast<uint64_t>(&Com_Release);
    vtbl[8]  = reinterpret_cast<uint64_t>(&Dev_CreateCommandQueue);
    vtbl[9]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Dev_CreateCommandAllocator));
    vtbl[10] = reinterpret_cast<uint64_t>(&Dev_CreateGraphicsPipelineState);
    vtbl[11] = reinterpret_cast<uint64_t>(&Dev_CreateComputePipelineState);
    vtbl[12] = reinterpret_cast<uint64_t>(&Dev_CreateCommandList);
    vtbl[14] = reinterpret_cast<uint64_t>(&Dev_CreateDescriptorHeap);
    vtbl[15] = reinterpret_cast<uint64_t>(&Dev_GetDescriptorHandleIncrementSize);
    vtbl[16] = reinterpret_cast<uint64_t>(&Dev_CreateRootSignature);
    vtbl[17] = reinterpret_cast<uint64_t>(&Dev_CreateConstantBufferView);
    vtbl[18] = reinterpret_cast<uint64_t>(&Dev_CreateShaderResourceView);
    vtbl[19] = reinterpret_cast<uint64_t>(&Dev_CreateUnorderedAccessView);
    vtbl[20] = reinterpret_cast<uint64_t>(&Dev_CreateRenderTargetView);
    vtbl[21] = reinterpret_cast<uint64_t>(&Dev_CreateDepthStencilView);
    vtbl[22] = reinterpret_cast<uint64_t>(&Dev_CreateSampler);
    vtbl[27] = reinterpret_cast<uint64_t>(&Dev_CreateCommittedResource);
    vtbl[36] = reinterpret_cast<uint64_t>(&Dev_CreateFence);

    dev_obj->lp_vtbl   = vtbl;
    dev_obj->ref_count = 1U;
    dev_obj->magic     = 0x44334431U;
    dev_obj->gx12      = gx12;

    const uint64_t dev_token = reinterpret_cast<uint64_t>(dev_obj);
    *pp_device = dev_obj;
    if (tl_stats) tl_stats->last_device_handle = dev_token;
    std::fprintf(stdout, "[HLE_ABI] d3d12_x!D3D12XboxCreateDevice -> COM DeviceHandle=0x%012llX (Vtbl=0x%012llX)\n",
                 static_cast<unsigned long long>(dev_token),
                 static_cast<unsigned long long>(reinterpret_cast<uint64_t>(vtbl)));
    return 0;
}
} // namespace

extern "C" __attribute__((ms_abi)) HANDLE HleMsAbi_CreateThread(
    LPSECURITY_ATTRIBUTES /*lpThreadAttributes*/,
    SIZE_T /*dwStackSize*/,
    LPTHREAD_START_ROUTINE lpStartAddress,
    LPVOID lpParameter,
    DWORD dwCreationFlags,
    LPDWORD lpThreadId) {
    if (!lpStartAddress) return nullptr;

    uint64_t arena_root = tl_arena_base;
    if (arena_root == 0ULL) {
        if (auto* vmem = scarlett::kernelx::GetGlobalUnifiedMemoryManager()) {
            arena_root = reinterpret_cast<uint64_t>(vmem->GetArenaBase());
        }
    }
    const uint64_t child_base = (arena_root != 0ULL)
                              ? (arena_root + g_next_child_thread_offset.fetch_add(0x400000ULL, std::memory_order_relaxed))
                              : 0ULL;
    scarlett::gx12::Gx12Context* gx12 = tl_gx12_ctx;
    HleBridgeStats* parent_stats = tl_stats;
    const bool suspended = (dwCreationFlags & CREATE_SUSPENDED) != 0U;

    DWORD tid = 0;
    HANDLE h = scarlett::kernelx::CreateTrackedThreadHandle(
        suspended,
        [lpStartAddress, lpParameter, arena_root, child_base, gx12, parent_stats]() -> DWORD {
            tl_arena_base = arena_root;
            tl_gx12_ctx   = gx12;
            tl_stats      = parent_stats;

            struct ThreadFaultGuard {
                ThreadFaultGuard() noexcept { InstallGuestFaultHandlers(); }
                ~ThreadFaultGuard() noexcept { UninstallGuestFaultHandlers(); }
            } thread_fault_guard;

            uint64_t prev_gs = 0ULL;
            std::unique_ptr<GuestThreadContext> child_ctx;
            if (child_base != 0ULL) {
                child_ctx = std::make_unique<GuestThreadContext>(child_base, gx12);
                if (child_ctx->InitializeThreadEnvironment()) {
                    tl_next_com_arena   = child_base + 0x200000ULL;
                    tl_next_guest_alloc = child_base + 0x300000ULL;
                    syscall(SYS_arch_prctl, ARCH_GET_GS, &prev_gs);
                    syscall(SYS_arch_prctl, ARCH_SET_GS, child_ctx->teb_va());
                }
            }

            const DWORD rc = lpStartAddress(lpParameter);

            if (prev_gs != 0ULL) {
                syscall(SYS_arch_prctl, ARCH_SET_GS, prev_gs);
            }
            return rc;
        },
        &tid);

    if (lpThreadId) *lpThreadId = tid;
    return h;
}

namespace {

struct VehEntry {
    HANDLE                      cookie  = nullptr;
    PVECTORED_EXCEPTION_HANDLER handler = nullptr;
};

std::mutex                    g_veh_mtx;
std::vector<VehEntry>         g_veh_handlers;
uint64_t                      g_next_veh_cookie = 0x56454800ULL;
LPTOP_LEVEL_EXCEPTION_FILTER  g_unhandled_filter = nullptr;

void PopulateDefaultHleThunks(scarlett::loader::PeXvcLoader& loader) {
    scarlett::kernelx::ForEachMasterScarlettExport(
        [](std::string_view mod, std::string_view fn, void* ptr, void* ctx) {
            if (!ptr || !ctx) return;
            auto* ldr = static_cast<scarlett::loader::PeXvcLoader*>(ctx);
            ldr->RegisterHleThunk(std::string(mod), std::string(fn), reinterpret_cast<uint64_t>(ptr));
        },
        &loader);

    loader.RegisterHleThunk("kernelx.dll", "VirtualAlloc", reinterpret_cast<uint64_t>(&HleMsAbi_VirtualAlloc));
    loader.RegisterHleThunk("kernelx.dll", "QueryPerformanceCounter", reinterpret_cast<uint64_t>(&HleMsAbi_QueryPerformanceCounter));
    using FnDeviceCreate = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
    loader.RegisterHleThunk("d3d12_x.dll", "D3D12XboxCreateDevice", reinterpret_cast<uint64_t>(static_cast<FnDeviceCreate>(&HleMsAbi_D3D12XboxCreateDevice)));
    loader.RegisterHleThunk("d3d12.dll",   "D3D12CreateDevice", reinterpret_cast<uint64_t>(static_cast<FnDeviceCreate>(&Hle_D3D12CreateDevice)));
    loader.RegisterHleThunk("dxgi.dll",    "CreateDXGIFactory1",    reinterpret_cast<uint64_t>(&Hle_CreateDXGIFactory1));
    loader.RegisterHleThunk("dxgi.dll",    "CreateDXGIFactory2",    reinterpret_cast<uint64_t>(&Hle_CreateDXGIFactory2));
}

scarlett::loader::PeXvcLoader& FallbackLoader() {
    static scarlett::loader::PeXvcLoader loader;
    static std::once_flag init_once;
    std::call_once(init_once, []() {
        PopulateDefaultHleThunks(loader);
    });
    return loader;
}

scarlett::loader::PeXvcLoader& ActiveOrFallbackLoader() {
    if (auto* ldr = scarlett::loader::PeXvcLoader::GetActiveLoader()) {
        return *ldr;
    }
    return FallbackLoader();
}

std::string_view ExtractBaseDllName(std::string_view path) noexcept {
    const size_t pos = path.find_last_of("\\/");
    if (pos != std::string_view::npos && pos + 1 < path.size()) {
        return path.substr(pos + 1);
    }
    return path;
}

HMODULE ResolveOrLoadModule(std::string_view lib_name) {
    if (lib_name.empty()) return nullptr;
    auto& ldr = ActiveOrFallbackLoader();
    const std::string_view base = ExtractBaseDllName(lib_name);
    if (void* builtin = ldr.GetLoadedModuleHandle(base)) {
        return static_cast<HMODULE>(builtin);
    }
    if (void* loaded = ldr.LoadDynamicModule(lib_name)) {
        return static_cast<HMODULE>(loaded);
    }
    if (base.size() != lib_name.size()) {
        return static_cast<HMODULE>(ldr.LoadDynamicModule(base));
    }
    return nullptr;
}

} // namespace

extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_GetModuleHandleA(LPCSTR lpModuleName) {
    if (tl_stats) ++tl_stats->module_lookup_calls;
    const std::string_view sv = lpModuleName ? std::string_view(lpModuleName) : std::string_view{};
    void* h = ActiveOrFallbackLoader().GetLoadedModuleHandle(sv);
    return static_cast<HMODULE>(h);
}

extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_GetModuleHandleW(LPCWSTR lpModuleName) {
    if (tl_stats) ++tl_stats->module_lookup_calls;
    if (!lpModuleName) {
        return static_cast<HMODULE>(ActiveOrFallbackLoader().GetLoadedModuleHandle(std::string_view{}));
    }
    const std::string utf8 = scarlett::utf::ToUtf8(lpModuleName);
    return static_cast<HMODULE>(ActiveOrFallbackLoader().GetLoadedModuleHandle(utf8));
}

extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_LoadLibraryA(LPCSTR lpLibFileName) {
    if (tl_stats) ++tl_stats->module_lookup_calls;
    if (!lpLibFileName) {
        std::fprintf(stdout, "[HLE_LOADER] LoadLibraryA(null) -> nullptr\n");
        return nullptr;
    }
    HMODULE mod = ResolveOrLoadModule(lpLibFileName);
    std::fprintf(stdout, "[HLE_LOADER] LoadLibraryA(\"%s\") -> %p\n", lpLibFileName, mod);
    return mod;
}

extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_LoadLibraryW(LPCWSTR lpLibFileName) {
    if (tl_stats) ++tl_stats->module_lookup_calls;
    if (!lpLibFileName) {
        std::fprintf(stdout, "[HLE_LOADER] LoadLibraryW(null) -> nullptr\n");
        return nullptr;
    }
    const std::string utf8 = scarlett::utf::ToUtf8(lpLibFileName);
    HMODULE mod = ResolveOrLoadModule(utf8);
    std::fprintf(stdout, "[HLE_LOADER] LoadLibraryW(\"%s\") -> %p\n", utf8.c_str(), mod);
    return mod;
}

extern "C" __attribute__((ms_abi)) void* HleMsAbi_GetProcAddress(HMODULE hModule, LPCSTR lpProcName) {
    if (tl_stats) ++tl_stats->module_lookup_calls;
    if (!hModule || !lpProcName) {
        std::fprintf(stdout, "[HLE_LOADER] GetProcAddress(Mod=%p, Proc=%p) -> nullptr\n",
                     hModule, static_cast<const void*>(lpProcName));
        return nullptr;
    }

    std::string sym_name;
    const uintptr_t raw = reinterpret_cast<uintptr_t>(lpProcName);
    if (raw <= 0xFFFFULL) {
        sym_name = "#" + std::to_string(static_cast<uint32_t>(raw));
    } else {
        sym_name = lpProcName;
    }

    const uint64_t addr = ActiveOrFallbackLoader().LookupModuleExport(hModule, sym_name);
    void* res = reinterpret_cast<void*>(static_cast<uintptr_t>(addr));
    std::fprintf(stdout, "[HLE_LOADER] GetProcAddress(Mod=%p, Proc=\"%s\") -> %p\n",
                 hModule, sym_name.c_str(), res);
    return res;
}

extern "C" __attribute__((ms_abi)) HANDLE HleMsAbi_RtlAddVectoredExceptionHandler(
    ULONG First,
    PVECTORED_EXCEPTION_HANDLER Handler) {
    if (!Handler) return nullptr;
    std::scoped_lock lock(g_veh_mtx);
    HANDLE cookie = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(g_next_veh_cookie += 8ULL));
    VehEntry entry{cookie, Handler};
    if (First != 0U) {
        g_veh_handlers.insert(g_veh_handlers.begin(), entry);
    } else {
        g_veh_handlers.push_back(entry);
    }
    return cookie;
}

extern "C" __attribute__((ms_abi)) ULONG HleMsAbi_RtlRemoveVectoredExceptionHandler(HANDLE Handle) {
    if (!Handle) return 0U;
    std::scoped_lock lock(g_veh_mtx);
    const size_t erased = std::erase_if(g_veh_handlers, [Handle](const VehEntry& e) {
        return e.cookie == Handle;
    });
    return erased > 0 ? 1U : 0U;
}

extern "C" __attribute__((ms_abi)) LPTOP_LEVEL_EXCEPTION_FILTER HleMsAbi_SetUnhandledExceptionFilter(
    LPTOP_LEVEL_EXCEPTION_FILTER lpTopLevelExceptionFilter) {
    std::scoped_lock lock(g_veh_mtx);
    LPTOP_LEVEL_EXCEPTION_FILTER prev = g_unhandled_filter;
    g_unhandled_filter = lpTopLevelExceptionFilter;
    return prev;
}

extern "C" __attribute__((ms_abi)) void HleMsAbi_RaiseException(
    DWORD dwExceptionCode,
    DWORD dwExceptionFlags,
    DWORD nNumberOfArguments,
    const ULONG_PTR* lpArguments) {
    if (tl_stats) ++tl_stats->raise_exception_calls;

    // Handle MSVC debugger SetThreadName exception cleanly as a non-fatal no-op
    if (dwExceptionCode == EXCEPTION_MSVC_SET_THREAD_NAME) {
        const char* thread_name = "(unnamed)";
        if (nNumberOfArguments >= 2U && lpArguments && lpArguments[1] != 0ULL) {
            thread_name = reinterpret_cast<const char*>(static_cast<uintptr_t>(lpArguments[1]));
        }
        if (tl_stats) ++tl_stats->thread_name_exceptions_handled;
        std::fprintf(stdout,
                     "[GUEST_SEH] Handled MSVC SetThreadName (0x406D1388, Name='%s') cleanly.\n",
                     thread_name);
        return;
    }

    if (dwExceptionCode == DBG_PRINTEXCEPTION_C || dwExceptionCode == DBG_PRINTEXCEPTION_WIDE_C) {
        return;
    }

    EXCEPTION_RECORD rec{};
    rec.ExceptionCode    = dwExceptionCode;
    rec.ExceptionFlags   = dwExceptionFlags;
    rec.ExceptionAddress = __builtin_return_address(0);
    rec.NumberParameters = std::min<DWORD>(nNumberOfArguments, 15U);
    if (lpArguments && rec.NumberParameters > 0U) {
        for (DWORD i = 0; i < rec.NumberParameters; ++i) {
            rec.ExceptionInformation[i] = lpArguments[i];
        }
    }

    CONTEXT ctx{};
    ctx.Rip = reinterpret_cast<uint64_t>(rec.ExceptionAddress);
    EXCEPTION_POINTERS ep{&rec, &ctx};

    std::vector<PVECTORED_EXCEPTION_HANDLER> snapshot;
    LPTOP_LEVEL_EXCEPTION_FILTER fallback_filter = nullptr;
    {
        std::scoped_lock lock(g_veh_mtx);
        snapshot.reserve(g_veh_handlers.size());
        for (const auto& entry : g_veh_handlers) {
            if (entry.handler) snapshot.push_back(entry.handler);
        }
        fallback_filter = g_unhandled_filter;
    }

    for (auto handler : snapshot) {
        if (tl_stats) ++tl_stats->veh_dispatch_calls;
        const LONG action = handler(&ep);
        if (action == EXCEPTION_CONTINUE_EXECUTION) {
            return;
        }
    }

    if (fallback_filter) {
        const LONG action = fallback_filter(&ep);
        if (action == EXCEPTION_CONTINUE_EXECUTION || action == EXCEPTION_EXECUTE_HANDLER) {
            return;
        }
    }

    std::fprintf(stderr,
                 "[GUEST_SEH] Unhandled Guest RaiseException(Code=0x%08X, Flags=0x%X, Args=%u).\n",
                 dwExceptionCode, dwExceptionFlags, nNumberOfArguments);
}

namespace {

constexpr size_t kFaultTraceSlots = 8U;
constexpr size_t kFaultTraceLen   = 96U;

struct RecentImportTraceRing {
    char                  slots[kFaultTraceSlots][kFaultTraceLen]{};
    std::atomic<uint32_t> write_idx{0U};
};

RecentImportTraceRing     g_recent_hle_ring{};
std::atomic<uint64_t>     g_guest_img_base{0ULL};
std::atomic<uint64_t>     g_guest_img_size{0ULL};
std::atomic<bool>         g_guest_trap_continue{false};
std::atomic<bool>         g_env_trap_continue{false};
std::atomic<bool>         g_env_segv_continue{false};
std::atomic<uint64_t>     g_last_trap_rip{0ULL};
std::atomic<uint32_t>     g_last_trap_hits{0U};
std::atomic<uint32_t>     g_total_segv_skips{0U};
std::atomic<uint64_t>     g_fault_reset_gen{1ULL};
std::mutex                g_fault_sig_mtx;
uint32_t                  g_fault_handler_depth = 0U;
struct sigaction          g_prev_sigsegv{};
struct sigaction          g_prev_sigill{};
struct sigaction          g_prev_sigtrap{};

constexpr uint32_t kMaxConsecutiveTrapsSameRip = 64U;
constexpr size_t   kThreadSegvRingSize         = 16U;
constexpr uint32_t kMaxThreadRingSameRipHits   = 8U;
constexpr uint32_t kMaxTotalSegvSkips          = 2048U;
constexpr size_t   kUniqueLogSlots             = 32U;

std::mutex                g_rage_alloc_mtx;
struct RageAllocInfo { size_t map_size; bool is_mmap; };
std::unordered_map<void*, RageAllocInfo> g_rage_alloc_ptrs;
std::unordered_map<void*, void*> g_rage_alloc_raw;

std::atomic<uint64_t> g_logged_segv_rips[kUniqueLogSlots]{};
std::atomic<bool>     g_segv_suppressed_logged{false};
std::atomic<uint64_t> g_logged_trap_rips[kUniqueLogSlots]{};
std::atomic<bool>     g_trap_suppressed_logged{false};

struct ThreadSegvEntry {
    uint64_t rip        = 0ULL;
    uint64_t fault_addr = 0ULL;
    bool     valid      = false;
};

thread_local ThreadSegvEntry tl_segv_ring[kThreadSegvRingSize]{};
thread_local uint32_t        tl_segv_rip_ring_idx = 0U;
thread_local uint64_t        tl_segv_rip_ring_gen = 0ULL;

void ResetFaultContinuationCounters() noexcept {
    g_last_trap_rip.store(0ULL, std::memory_order_release);
    g_last_trap_hits.store(0U, std::memory_order_release);
    g_total_segv_skips.store(0U, std::memory_order_release);
    g_segv_suppressed_logged.store(false, std::memory_order_release);
    g_trap_suppressed_logged.store(false, std::memory_order_release);
    for (size_t i = 0U; i < kUniqueLogSlots; ++i) {
        g_logged_segv_rips[i].store(0ULL, std::memory_order_release);
        g_logged_trap_rips[i].store(0ULL, std::memory_order_release);
    }
    g_fault_reset_gen.fetch_add(1ULL, std::memory_order_acq_rel);
}

uint32_t RecordThreadSegvFaultAndCount(uint64_t rip, uint64_t fault_addr) noexcept {
    const uint64_t gen = g_fault_reset_gen.load(std::memory_order_acquire);
    if (tl_segv_rip_ring_gen != gen) {
        for (size_t i = 0U; i < kThreadSegvRingSize; ++i) {
            tl_segv_ring[i] = ThreadSegvEntry{};
        }
        tl_segv_rip_ring_idx = 0U;
        tl_segv_rip_ring_gen = gen;
    }
    tl_segv_ring[tl_segv_rip_ring_idx % kThreadSegvRingSize] = ThreadSegvEntry{rip, fault_addr, true};
    tl_segv_rip_ring_idx = (tl_segv_rip_ring_idx + 1U) % static_cast<uint32_t>(kThreadSegvRingSize);

    uint32_t count = 0U;
    for (size_t i = 0U; i < kThreadSegvRingSize; ++i) {
        if (tl_segv_ring[i].valid &&
            tl_segv_ring[i].rip == rip &&
            tl_segv_ring[i].fault_addr == fault_addr) {
            ++count;
        }
    }
    return count;
}

enum class LogDecision : uint8_t {
    Silent = 0,
    PrintRip,
    PrintSuppressed
};

LogDecision TryMarkUniqueRipLogged(
    std::atomic<uint64_t>* table,
    size_t cap,
    uint64_t rip,
    std::atomic<bool>& suppressed_logged) noexcept {
    const uint64_t key = (rip == 0ULL) ? 0xFFFFFFFFFFFFFFFFULL : rip;
    for (size_t i = 0U; i < cap; ++i) {
        const uint64_t cur = table[i].load(std::memory_order_acquire);
        if (cur == key) {
            return LogDecision::Silent;
        }
        uint64_t expected = 0ULL;
        if (cur == 0ULL) {
            if (table[i].compare_exchange_strong(expected, key, std::memory_order_acq_rel)) {
                return LogDecision::PrintRip;
            }
            if (expected == key) {
                return LogDecision::Silent;
            }
        }
    }
    if (!suppressed_logged.exchange(true, std::memory_order_acq_rel)) {
        return LogDecision::PrintSuppressed;
    }
    return LogDecision::Silent;
}

bool IsTrapContinuationEnabled() noexcept {
    return g_guest_trap_continue.load(std::memory_order_acquire) ||
           g_env_trap_continue.load(std::memory_order_acquire);
}

bool IsSegvContinuationEnabled() noexcept {
    return g_guest_trap_continue.load(std::memory_order_acquire) ||
           g_env_segv_continue.load(std::memory_order_acquire);
}

#if defined(__linux__) && defined(__x86_64__)
bool IsMappedAddressRange(uint64_t addr, size_t len) noexcept {
    if (addr < 0x10000ULL || addr > 0x00007FFFFFFFFFFFULL || len == 0U) {
        return false;
    }
    if (addr + len < addr || addr + len > 0x00007FFFFFFFFFFFULL) {
        return false;
    }
    constexpr uint64_t kPageMask = 0xFFFULL;
    const uint64_t first_page = addr & ~kPageMask;
    const uint64_t last_page  = (addr + len - 1ULL) & ~kPageMask;
    const size_t num_pages    = static_cast<size_t>((last_page - first_page) >> 12U) + 1U;
    if (num_pages > 4U) return false;
    unsigned char vec[4]{};
    return ::mincore(reinterpret_cast<void*>(first_page), num_pages * 4096U, vec) == 0;
}

bool QueryProcMapsPerms(uint64_t addr, bool& out_mapped, bool& out_exec) noexcept {
    out_mapped = false;
    out_exec   = false;
    if (addr < 0x10000ULL || addr > 0x00007FFFFFFFFFFFULL) {
        return false;
    }
    const int fd = ::open("/proc/self/maps", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;

    char buf[2048]{};
    size_t carry = 0U;

    for (;;) {
        const ssize_t n = ::read(fd, buf + carry, sizeof(buf) - 1U - carry);
        if (n <= 0 && carry == 0U) break;
        const size_t total = carry + (n > 0 ? static_cast<size_t>(n) : 0U);
        buf[total] = '\0';

        size_t line_start = 0U;
        for (size_t i = 0U; i < total; ++i) {
            if (buf[i] == '\n' || (n <= 0 && i + 1U == total)) {
                const size_t line_end = (buf[i] == '\n') ? i : (i + 1U);
                uint64_t s = 0ULL;
                uint64_t e = 0ULL;
                size_t p = line_start;
                while (p < line_end && buf[p] != '-') {
                    const char c = buf[p++];
                    s <<= 4U;
                    if (c >= '0' && c <= '9') s |= static_cast<uint64_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') s |= static_cast<uint64_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') s |= static_cast<uint64_t>(c - 'A' + 10);
                }
                if (p < line_end && buf[p] == '-') ++p;
                while (p < line_end && buf[p] != ' ') {
                    const char c = buf[p++];
                    e <<= 4U;
                    if (c >= '0' && c <= '9') e |= static_cast<uint64_t>(c - '0');
                    else if (c >= 'a' && c <= 'f') e |= static_cast<uint64_t>(c - 'a' + 10);
                    else if (c >= 'A' && c <= 'F') e |= static_cast<uint64_t>(c - 'A' + 10);
                }
                while (p < line_end && buf[p] == ' ') ++p;
                if (p + 3U <= line_end && addr >= s && addr < e) {
                    out_mapped = true;
                    out_exec   = (buf[p + 2U] == 'x');
                    ::close(fd);
                    return true;
                }
                if (s > addr) {
                    ::close(fd);
                    return false;
                }
                line_start = i + 1U;
            }
        }
        carry = total - line_start;
        if (carry > 0U && line_start > 0U) {
            std::memmove(buf, buf + line_start, carry);
        }
        if (carry >= sizeof(buf) - 1U) {
            carry = 0U;
        }
        if (n <= 0) break;
    }

    ::close(fd);
    return false;
}

bool IsValidExecutableReturnTarget(uint64_t ret) noexcept {
    if (ret < 0x10000ULL || ret > 0x00007FFFFFFFFFFFULL) {
        return false;
    }
    bool mapped = false;
    bool exec   = false;
    if (QueryProcMapsPerms(ret, mapped, exec) && mapped) {
        return exec;
    }
    return (ret >= 0x020100000000ULL && ret < 0x020120000000ULL);
}

size_t VexEvexImmBytes(uint8_t map_select, uint8_t opcode) noexcept {
    if (map_select == 3U) { // 0F 3A map
        return 1U;
    }
    if (map_select == 1U &&
        (opcode == 0xC2U || (opcode >= 0xC4U && opcode <= 0xC6U) ||
         (opcode >= 0x70U && opcode <= 0x73U))) {
        return 1U;
    }
    return 0U;
}

// Returns the GPR index (0-15, REX.R applied) written by a plain integer load
// (mov r,r/m / movzx / movsx / movsxd). Returns -1 for anything else.
int LoadDestGprIndex(const uint8_t* p, size_t max_bytes) noexcept {
    if (!p || max_bytes < 2U) return -1;
    const size_t limit = (max_bytes < 15U) ? max_bytes : 15U;
    size_t i = 0U;
    while (i < 4U && i < limit) {
        const uint8_t b = p[i];
        if (b == 0x66U || b == 0x67U || b == 0xF0U || b == 0xF2U || b == 0xF3U ||
            b == 0x26U || b == 0x2EU || b == 0x36U || b == 0x3EU || b == 0x64U || b == 0x65U) {
            ++i;
        } else {
            break;
        }
    }
    uint8_t rex = 0U;
    if (i < limit && (p[i] & 0xF0U) == 0x40U) rex = p[i++];
    if (i >= limit) return -1;
    const uint8_t op = p[i++];
    bool is_load = false;
    if (op == 0x8BU || op == 0x63U) {
        is_load = true;
    } else if (op == 0x0FU) {
        if (i >= limit) return -1;
        const uint8_t op2 = p[i++];
        is_load = (op2 == 0xB6U || op2 == 0xB7U || op2 == 0xBEU || op2 == 0xBFU);
    }
    if (!is_load || i >= limit) return -1;
    const uint8_t modrm = p[i];
    if ((modrm >> 6) == 3U) return -1; // register form: cannot have faulted
    return static_cast<int>(((modrm >> 3) & 7U) | ((rex & 4U) ? 8U : 0U));
}

#if defined(__linux__) && defined(__x86_64__)
void ZeroGprInContext(ucontext_t* uc, int idx) noexcept {
    static constexpr int kMap[16] = {
        REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI,
        REG_R8,  REG_R9,  REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
    if (!uc || idx < 0 || idx > 15 || idx == 4) return;
    uc->uc_mcontext.gregs[kMap[idx]] = 0;
}
#endif

size_t DecodeX64InsnLength(const uint8_t* p, size_t max_bytes) noexcept {
    if (!p || max_bytes == 0U) return 1U;
    const size_t limit = (max_bytes < 15U) ? max_bytes : 15U;
    size_t i = 0U;
    bool has_66 = false;
    bool has_67 = false;
    while (i < 4U && i < limit) {
        const uint8_t b = p[i];
        if (b == 0x66U) {
            has_66 = true;
            ++i;
        } else if (b == 0x67U) {
            has_67 = true;
            ++i;
        } else if (b == 0xF0U || b == 0xF2U || b == 0xF3U ||
                   b == 0x26U || b == 0x2EU || b == 0x36U || b == 0x3EU ||
                   b == 0x64U || b == 0x65U) {
            ++i;
        } else {
            break;
        }
    }
    if (i >= limit) return 1U;

    const uint8_t lead = p[i];
    uint8_t op = 0U;
    bool is_vex_evex = false;
    bool has_modrm = false;
    size_t imm_bytes = 0U;

    if (lead == 0xC5U) {
        // 2-byte VEX: C5 <p1> <opcode> [ModR/M...]
        if (i + 3U > limit) return 1U;
        ++i; // 0xC5
        ++i; // VEX byte 1
        op = p[i++];
        is_vex_evex = true;
        has_modrm   = true;
        imm_bytes   = VexEvexImmBytes(1U, op);
    } else if (lead == 0xC4U) {
        // 3-byte VEX: C4 <p1> <p2> <opcode> [ModR/M...]
        if (i + 4U > limit) return 1U;
        ++i; // 0xC4
        const uint8_t p1 = p[i++];
        ++i; // p2
        op = p[i++];
        is_vex_evex = true;
        has_modrm   = true;
        imm_bytes   = VexEvexImmBytes(p1 & 0x1FU, op);
    } else if (lead == 0x62U) {
        // 4-byte EVEX: 62 <p0> <p1> <p2> <opcode> [ModR/M...]
        if (i + 5U > limit) return 1U;
        ++i; // 0x62
        const uint8_t p0 = p[i++];
        ++i; // p1
        ++i; // p2
        op = p[i++];
        is_vex_evex = true;
        has_modrm   = true;
        imm_bytes   = VexEvexImmBytes(p0 & 0x07U, op);
    } else {
        if ((lead & 0xF0U) == 0x40U) {
            ++i; // REX prefix
            if (i >= limit) return 1U;
        }
        op = p[i++];
        if (op == 0x0FU) {
            if (i >= limit) return 1U;
            const uint8_t op2 = p[i++];
            if ((op2 >= 0x10U && op2 <= 0x1FU) || (op2 >= 0x28U && op2 <= 0x2FU) ||
                (op2 >= 0x40U && op2 <= 0x7FU) || (op2 >= 0xA3U && op2 <= 0xC7U)) {
                has_modrm = true;
                imm_bytes = VexEvexImmBytes(1U, op2);
            } else {
                return 1U;
            }
        } else if (((op <= 0x3BU) && ((op & 0x07U) < 4U)) ||
                   op == 0x63U || op == 0x69U || op == 0x6BU ||
                   (op >= 0x80U && op <= 0x8FU) ||
                   op == 0xC0U || op == 0xC1U || op == 0xC6U || op == 0xC7U ||
                   (op >= 0xD0U && op <= 0xD3U) ||
                   op == 0xF6U || op == 0xF7U || op == 0xFEU || op == 0xFFU) {
            has_modrm = true;
            if (op == 0x6BU || op == 0x80U || op == 0x83U ||
                op == 0xC0U || op == 0xC1U || op == 0xC6U) {
                imm_bytes = 1U;
            } else if (op == 0x69U || op == 0x81U || op == 0xC7U) {
                imm_bytes = has_66 ? 2U : 4U;
            }
        } else if (op >= 0xA0U && op <= 0xA3U) {
            const size_t total = i + (has_67 ? 4U : 8U);
            return (total <= limit) ? total : 1U;
        } else if (op >= 0xA4U && op <= 0xAFU) {
            return i;
        } else {
            return 1U;
        }
    }

    if (has_modrm) {
        if (i >= limit) return 1U;
        const uint8_t modrm = p[i++];
        if (!is_vex_evex && op == 0xF6U && (((modrm >> 3U) & 7U) <= 1U)) imm_bytes = 1U;
        if (!is_vex_evex && op == 0xF7U && (((modrm >> 3U) & 7U) <= 1U)) imm_bytes = has_66 ? 2U : 4U;
        const uint8_t mod = (modrm >> 6U) & 3U;
        const uint8_t rm  = modrm & 7U;
        if (mod != 3U) {
            uint8_t base = rm;
            if (rm == 4U) {
                if (i >= limit) return 1U;
                base = p[i++] & 7U;
            }
            if (mod == 0U && ((rm == 5U) || (rm == 4U && base == 5U))) {
                i += 4U;
            } else if (mod == 1U) {
                i += 1U;
            } else if (mod == 2U) {
                i += 4U;
            }
        }
    }
    i += imm_bytes;
    return (i >= 1U && i <= limit) ? i : 1U;
}
#endif

void SafeWriteStr(const char* s) noexcept {
    if (!s) return;
    size_t n = 0U;
    while (s[n] != '\0') ++n;
    if (n > 0U) {
        const ssize_t ignored = ::write(STDERR_FILENO, s, n);
        (void)ignored;
    }
}

void SafeWriteHex64(uint64_t val) noexcept {
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    static constexpr char kHex[] = "0123456789ABCDEF";
    for (int i = 0; i < 16; ++i) {
        buf[2 + i] = kHex[(val >> ((15 - i) * 4)) & 0xFU];
    }
    buf[18] = '\0';
    SafeWriteStr(buf);
}

// Copies the loaded image's implicit-TLS template into this thread's TLS block
// (gs:[0x58][_tls_index]). Idempotent per thread via a marker past the pointer array.
void ApplyImageTlsTemplate(uint64_t arena_base) noexcept {
    const uint64_t img = g_guest_img_base.load(std::memory_order_acquire);
    if (img == 0ULL || arena_base == 0ULL) return;
    const uint64_t tls_ptr_va = arena_base + 0x4000ULL;
    const uint64_t block_va   = arena_base + 0x5000ULL;
    constexpr uint64_t kBlockCap = 0xB000ULL;
    auto* marker = reinterpret_cast<uint64_t*>(tls_ptr_va + 0x800ULL);
    if (*marker == img) return;
    if (!IsMappedAddressRange(img, 0x1000U)) return;
    const auto* base = reinterpret_cast<const uint8_t*>(img);
    if (base[0] != 'M' || base[1] != 'Z') return;
    uint32_t e_lfanew = 0U;
    std::memcpy(&e_lfanew, base + 0x3C, sizeof(e_lfanew));
    if (e_lfanew == 0U || e_lfanew > 0x800U) return;
    const uint8_t* nt = base + e_lfanew;
    uint32_t sig = 0U;
    std::memcpy(&sig, nt, sizeof(sig));
    if (sig != 0x00004550U) return;
    const uint8_t* opt = nt + 24;
    uint16_t magic = 0U;
    std::memcpy(&magic, opt, sizeof(magic));
    if (magic != 0x20BU) return;
    uint64_t pref_base = 0ULL;
    uint32_t size_of_image = 0U, tls_rva = 0U, tls_sz = 0U;
    std::memcpy(&pref_base, opt + 0x18, sizeof(pref_base));
    std::memcpy(&size_of_image, opt + 0x38, sizeof(size_of_image));
    std::memcpy(&tls_rva, opt + 0x70 + 9 * 8, sizeof(tls_rva));
    std::memcpy(&tls_sz, opt + 0x70 + 9 * 8 + 4, sizeof(tls_sz));
    *marker = img;
    if (tls_rva == 0U || tls_sz < 40U || !IsMappedAddressRange(img + tls_rva, 40U)) return;

    uint64_t dir[4] = {0ULL, 0ULL, 0ULL, 0ULL};
    uint32_t zero_fill = 0U;
    std::memcpy(dir, base + tls_rva, sizeof(dir));
    std::memcpy(&zero_fill, base + tls_rva + 32, sizeof(zero_fill));
    const uint64_t span = size_of_image;
    auto fix = [&](uint64_t va) noexcept -> uint64_t {
        if (va >= img && va < img + span) return va;
        if (pref_base != 0ULL && va >= pref_base && va < pref_base + span) return va - pref_base + img;
        return 0ULL;
    };
    const uint64_t raw_start = fix(dir[0]);
    const uint64_t raw_end   = fix(dir[1]);
    const uint64_t idx_va    = fix(dir[2]);
    uint64_t raw_len = (raw_start != 0ULL && raw_end >= raw_start) ? (raw_end - raw_start) : 0ULL;
    if (raw_len > kBlockCap) raw_len = kBlockCap;
    uint64_t total = raw_len + zero_fill;
    if (total > kBlockCap) total = kBlockCap;
    std::memset(reinterpret_cast<void*>(block_va), 0, static_cast<size_t>(kBlockCap));
    if (raw_len != 0ULL && IsMappedAddressRange(raw_start, static_cast<size_t>(raw_len))) {
        std::memcpy(reinterpret_cast<void*>(block_va), reinterpret_cast<const void*>(raw_start),
                    static_cast<size_t>(raw_len));
    }
    uint32_t idx = 0U;
    if (idx_va != 0ULL && IsMappedAddressRange(idx_va, sizeof(idx))) {
        std::memcpy(&idx, reinterpret_cast<const void*>(idx_va), sizeof(idx));
    }
    auto* arr = reinterpret_cast<uint64_t*>(tls_ptr_va);
    arr[0] = block_va;
    if (idx < 0x100U) arr[idx] = block_va;
    std::fprintf(stdout, "[GUEST_TLS] Applied image TLS template (raw=0x%llX, zero=0x%X, index=%u, total=0x%llX)\n",
                 static_cast<unsigned long long>(raw_len), zero_fill, idx,
                 static_cast<unsigned long long>(total));
}

bool IsCallSiteReturn(uint64_t v) noexcept {
    if (v < 16ULL || !IsMappedAddressRange(v - 8ULL, 8U)) return false;
    const auto* c = reinterpret_cast<const uint8_t*>(v);
    if (c[-5] == 0xE8U) return true;                                // call rel32
    if (c[-6] == 0xFFU && c[-5] == 0x15U) return true;              // call [rip+disp32]
    if (c[-2] == 0xFFU && (c[-1] & 0xF8U) == 0xD0U) return true;    // call reg
    if (c[-3] == 0xFFU && (c[-2] & 0x38U) == 0x10U && (c[-2] >> 6) == 1U) return true; // call [reg+disp8]
    if (c[-6] == 0xFFU && (c[-5] & 0x38U) == 0x10U && (c[-5] >> 6) == 2U) return true; // call [reg+disp32]
    if (c[-3] == 0xFFU && (c[-2] & 0x38U) == 0x10U && (c[-2] >> 6) == 0U) return true; // call [reg+sib]
    return false;
}

// Guest VAs live in the 64 GB arena (0x02xx'xxxx'xxxx). Anything at or above this is
// host memory (PIE binary, heap, libc, exec stubs): a fault there is a host-side bug
// and cannot be "skipped" like a guest instruction.
constexpr uint64_t kHostRipThreshold = 0x040000000000ULL;

// True only when RIP is inside a module known to the dynamic linker (the scarlett
// binary or a shared library). Anonymous mmap'd guest stubs return false.
bool IsHostModuleRip(uint64_t rip) noexcept {
    if (rip < kHostRipThreshold) return false;
    Dl_info di{};
    return ::dladdr(reinterpret_cast<void*>(static_cast<uintptr_t>(rip)), &di) != 0 && di.dli_fname != nullptr;
}

void PrintHostFaultInfo(uint64_t rip) noexcept {
    SafeWriteStr("HostFault  : RIP is host code (outside the guest address space), not recoverable by skipping\n");
    Dl_info di{};
    if (::dladdr(reinterpret_cast<void*>(static_cast<uintptr_t>(rip)), &di) != 0 && di.dli_fname) {
        const uint64_t base = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(di.dli_fbase));
        SafeWriteStr("HostModule : "); SafeWriteStr(di.dli_fname); SafeWriteStr("\n");
        SafeWriteStr("HostOffset : "); SafeWriteHex64(rip - base); SafeWriteStr("\n");
        if (di.dli_sname) {
            SafeWriteStr("HostSymbol : "); SafeWriteStr(di.dli_sname); SafeWriteStr("\n");
        }
    } else {
        SafeWriteStr("HostModule : <unknown> (anonymous/JIT stub memory?)\n");
    }
}

void PrintReturnCandidates(uint64_t rsp, uint64_t img_base, uint64_t img_size) noexcept {
    if (img_base == 0ULL || rsp < 0x10000ULL) return;
    uint32_t shown = 0U;
    for (uint32_t k = 0U; k < 64U && shown < 4U; ++k) {
        const uint64_t slot = rsp + static_cast<uint64_t>(k) * 8ULL;
        if (!IsMappedAddressRange(slot, sizeof(uint64_t))) break;
        uint64_t v = 0ULL;
        std::memcpy(&v, reinterpret_cast<const void*>(slot), sizeof(v));
        if (v >= img_base && (img_size == 0ULL || v < img_base + img_size) &&
            IsCallSiteReturn(v)) {
            SafeWriteStr("    ret? RVA +");
            SafeWriteHex64(v - img_base);
            SafeWriteStr(" (rsp+");
            SafeWriteHex64(static_cast<uint64_t>(k) * 8ULL);
            SafeWriteStr(")\n");
            ++shown;
        }
    }
}

void GuestFaultSignalHandler(int sig, siginfo_t* info, void* uctx) noexcept {
    const uint64_t img_base = g_guest_img_base.load(std::memory_order_relaxed);
    const uint64_t img_size = g_guest_img_size.load(std::memory_order_relaxed);
    const uint64_t fault_addr = info ? reinterpret_cast<uint64_t>(info->si_addr) : 0ULL;

    uint64_t rip = 0, rsp = 0, rax = 0, rcx = 0, rdx = 0, r8 = 0, r9 = 0;
    uint64_t resume_rip = 0ULL;
#if defined(__linux__) && defined(__x86_64__)
    auto* uc = static_cast<ucontext_t*>(uctx);
    if (uc) {
        const uint64_t raw_rip = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RIP]);
        rip = raw_rip;
        rsp = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RSP]);
        rax = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RAX]);
        rcx = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RCX]);
        rdx = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_RDX]);
        r8  = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_R8]);
        r9  = static_cast<uint64_t>(uc->uc_mcontext.gregs[REG_R9]);
        if (sig == SIGTRAP && raw_rip >= 0x10000ULL && (!info || info->si_code > 0)) {
            const auto* code = reinterpret_cast<const uint8_t*>(raw_rip);
            if (code[-1] == 0xCCU) {
                rip        = raw_rip - 1ULL; // Point Fault RIP directly at int3 (0xCC)
                resume_rip = raw_rip;        // #BP trap RIP already points past 0xCC
            } else if (code[0] == 0xCCU) {
                rip        = raw_rip;
                resume_rip = raw_rip + 1ULL;
            }
        }
    }
#else
    (void)uctx;
#endif

    uint32_t consecutive_same_rip_hits = 0U;
    uint32_t segv_ring_hits = 0U;
    uint32_t segv_total_skips = 0U;
    bool segv_unwind_failed = false;
    const bool is_null_page_fault =
        ((fault_addr < 0x100000ULL) || (fault_addr >= 0xFFFFFFFFFFFF0000ULL)) &&
        (!info || info->si_code > 0);
    const bool is_nonexec_rip_fault =
        (info != nullptr && info->si_code == SEGV_ACCERR && rip == fault_addr && rip >= 0x10000ULL);
    const bool allow_host_skip = (std::getenv("SCARLETT_SKIP_HOST_FAULTS") != nullptr);
    const bool is_host_rip_fault =
        (sig == SIGSEGV) && !is_nonexec_rip_fault && !allow_host_skip && IsHostModuleRip(rip);

    if (sig == SIGTRAP && resume_rip != 0ULL && IsTrapContinuationEnabled()) {
        const uint64_t prev_rip = g_last_trap_rip.exchange(rip, std::memory_order_acq_rel);
        if (prev_rip == rip) {
            consecutive_same_rip_hits = g_last_trap_hits.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        } else {
            g_last_trap_hits.store(1U, std::memory_order_release);
            consecutive_same_rip_hits = 1U;
        }

        if (consecutive_same_rip_hits <= kMaxConsecutiveTrapsSameRip) {
#if defined(__linux__) && defined(__x86_64__)
            const uint64_t rva =
                (img_base != 0ULL && rip >= img_base && (img_size == 0ULL || rip < img_base + img_size))
                    ? (rip - img_base)
                    : 0ULL;
            const bool is_allocator_trap =
                (rva == 0x022106E0ULL || rva == 0x02219650ULL || rcx == 0x0201071C1560ULL);
            if (is_allocator_trap && uc) {
                uint64_t req_sz = rdx;
                if (req_sz < 64ULL) req_sz = 64ULL;
                if (req_sz > 16ULL * 1024ULL * 1024ULL) req_sz = 16ULL * 1024ULL * 1024ULL;
                const size_t map_sz = static_cast<size_t>((req_sz + 4095ULL) & ~4095ULL);
                void* buf = ::mmap(nullptr, map_sz, PROT_READ | PROT_WRITE,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
                if (buf != MAP_FAILED) {
                    const uint64_t buf_va = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(buf));
                    uc->uc_mcontext.gregs[REG_RAX] = static_cast<greg_t>(buf_va);
                    rax = buf_va;
                }
            }
#endif
            const LogDecision trap_log = TryMarkUniqueRipLogged(
                g_logged_trap_rips, kUniqueLogSlots, rip, g_trap_suppressed_logged);
            if (trap_log == LogDecision::PrintRip) {
                SafeWriteStr("[GUEST_TRAP] Resuming past int3 at RIP=");
                SafeWriteHex64(rip);
                if (img_base != 0ULL && rip >= img_base && (img_size == 0ULL || rip < img_base + img_size)) {
                    SafeWriteStr(" (RVA +");
                    SafeWriteHex64(rip - img_base);
                    SafeWriteStr(")");
                }
                SafeWriteStr(", RAX="); SafeWriteHex64(rax);
                SafeWriteStr(", RCX="); SafeWriteHex64(rcx);
                SafeWriteStr(", RDX="); SafeWriteHex64(rdx);
                SafeWriteStr("\n");
                PrintReturnCandidates(rsp, img_base, img_size);
            } else if (trap_log == LogDecision::PrintSuppressed) {
                SafeWriteStr("[GUEST_TRAP] (further skip logs suppressed)\n");
            }
#if defined(__linux__) && defined(__x86_64__)
            if (uc) {
                uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(resume_rip);
                return;
            }
#endif
        }
    } else if (sig == SIGSEGV && (is_null_page_fault || is_nonexec_rip_fault) &&
               !is_host_rip_fault && IsSegvContinuationEnabled()) {
        segv_ring_hits   = RecordThreadSegvFaultAndCount(rip, fault_addr);
        segv_total_skips = g_total_segv_skips.fetch_add(1U, std::memory_order_acq_rel) + 1U;
        if (segv_ring_hits < kMaxThreadRingSameRipHits && segv_total_skips <= kMaxTotalSegvSkips) {
            const LogDecision segv_log = TryMarkUniqueRipLogged(
                g_logged_segv_rips, kUniqueLogSlots, rip, g_segv_suppressed_logged);
            if (segv_log == LogDecision::PrintRip) {
                SafeWriteStr("[GUEST_SEGV_SKIP] Fault at RIP=");
                SafeWriteHex64(rip);
                if (img_base != 0ULL && rip >= img_base && (img_size == 0ULL || rip < img_base + img_size)) {
                    SafeWriteStr(" (RVA +");
                    SafeWriteHex64(rip - img_base);
                    SafeWriteStr(")");
                }
                SafeWriteStr(", addr="); SafeWriteHex64(fault_addr);
                SafeWriteStr(", RAX=");  SafeWriteHex64(rax);
                SafeWriteStr(", RCX=");  SafeWriteHex64(rcx);
                SafeWriteStr(", RDX=");  SafeWriteHex64(rdx);
                SafeWriteStr("\n");
                PrintReturnCandidates(rsp, img_base, img_size);
            } else if (segv_log == LogDecision::PrintSuppressed) {
                SafeWriteStr("[GUEST_SEGV_SKIP] (further skip logs suppressed)\n");
            }
#if defined(__linux__) && defined(__x86_64__)
            if (uc) {
                const bool rip_mapped = IsMappedAddressRange(rip, 1U);
                const bool is_retq =
                    !is_nonexec_rip_fault && rip_mapped && (*reinterpret_cast<const uint8_t*>(rip) == 0xC3U);
                if (is_nonexec_rip_fault || rip < 0x10000ULL || is_retq) {
                    uint64_t cur_rsp = rsp;
                    uint64_t found_ret = 0ULL;
                    bool skipped_zero_slot = false;
                    for (uint32_t step = 0U; step < 16U; ++step) {
                        if (!IsMappedAddressRange(cur_rsp, sizeof(uint64_t))) {
                            break;
                        }
                        uint64_t candidate = 0ULL;
                        std::memcpy(&candidate, reinterpret_cast<const void*>(cur_rsp), sizeof(candidate));
                        cur_rsp += 8ULL;
                        if (candidate == 0ULL) {
                            skipped_zero_slot = true;
                            continue;
                        }
                        if (IsValidExecutableReturnTarget(candidate)) {
                            found_ret = candidate;
                            break;
                        }
                    }
                    if (found_ret != 0ULL) {
                        uc->uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(cur_rsp);
                        uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(found_ret);
                        uc->uc_mcontext.gregs[REG_RAX] = 0;
                        return;
                    }
                    if (is_retq && skipped_zero_slot && IsMappedAddressRange(rip + 1ULL, 1U)) {
                        uc->uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(rsp + 8ULL);
                        uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(rip + 1ULL);
                        uc->uc_mcontext.gregs[REG_RAX] = 0;
                        return;
                    }
                    segv_unwind_failed = true;
                } else if (rip_mapped) {
                    const uint64_t page_rem = 0x1000ULL - (rip & 0xFFFULL);
                    const size_t max_bytes =
                        (page_rem >= 15ULL || IsMappedAddressRange(rip + page_rem, 1U))
                            ? 15U
                            : static_cast<size_t>(page_rem);
                    const size_t insn_len = DecodeX64InsnLength(reinterpret_cast<const uint8_t*>(rip), max_bytes);
                    ZeroGprInContext(uc, LoadDestGprIndex(reinterpret_cast<const uint8_t*>(rip), max_bytes));
                    uc->uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(rip + insn_len);
                    uc->uc_mcontext.gregs[REG_RAX] = 0;
                    return;
                } else {
                    segv_unwind_failed = true;
                }
            }
#endif
        }
    }

    SafeWriteStr("\n================ [GUEST FAULT DIAGNOSTIC] ================\n");
    SafeWriteStr("Signal     : ");
    if (sig == SIGSEGV) SafeWriteStr("SIGSEGV\n");
    else if (sig == SIGILL) SafeWriteStr("SIGILL\n");
    else if (sig == SIGTRAP) SafeWriteStr("SIGTRAP\n");
    else SafeWriteStr("UNKNOWN\n");

    if (sig == SIGTRAP && consecutive_same_rip_hits > kMaxConsecutiveTrapsSameRip) {
        SafeWriteStr("TrapGuard  : Aborting after >64 consecutive SIGTRAP hits at identical RIP.\n");
    }
    if (sig == SIGSEGV &&
        (segv_ring_hits >= kMaxThreadRingSameRipHits || segv_total_skips > kMaxTotalSegvSkips)) {
        SafeWriteStr("SegvGuard  : Aborting after stuck (RIP, addr) loop (>=8 hits in 16-entry ring) or >2048 total SIGSEGV skips.\n");
    }
    if (sig == SIGSEGV && segv_unwind_failed) {
        SafeWriteStr("SegvRecover: Cannot unwind from null-page fault (unmapped/zero RSP or no valid return address).\n");
    }

    SafeWriteStr("ImageBase  : "); SafeWriteHex64(img_base); SafeWriteStr("\n");
    SafeWriteStr("Fault RIP  : "); SafeWriteHex64(rip);
    if (img_base != 0ULL && rip >= img_base && (img_size == 0ULL || rip < img_base + img_size)) {
        SafeWriteStr(" (RVA +");
        SafeWriteHex64(rip - img_base);
        SafeWriteStr(")");
    }
    SafeWriteStr("\n");
    SafeWriteStr("Fault Addr : "); SafeWriteHex64(fault_addr); SafeWriteStr("\n");
    SafeWriteStr("RSP        : "); SafeWriteHex64(rsp);
    SafeWriteStr("  RAX : "); SafeWriteHex64(rax); SafeWriteStr("\n");
    SafeWriteStr("RCX        : "); SafeWriteHex64(rcx);
    SafeWriteStr("  RDX : "); SafeWriteHex64(rdx); SafeWriteStr("\n");
    SafeWriteStr("R8         : "); SafeWriteHex64(r8);
    SafeWriteStr("  R9  : "); SafeWriteHex64(r9); SafeWriteStr("\n");
    if (is_host_rip_fault) PrintHostFaultInfo(rip);
    PrintReturnCandidates(rsp, img_base, img_size);

    SafeWriteStr("Last 8 HLE / stubbed imports:\n");
    const uint32_t cur = g_recent_hle_ring.write_idx.load(std::memory_order_acquire);
    const uint32_t count = (cur < kFaultTraceSlots) ? cur : static_cast<uint32_t>(kFaultTraceSlots);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t slot = (cur - 1U - i) % static_cast<uint32_t>(kFaultTraceSlots);
        SafeWriteStr("  - ");
        SafeWriteStr(g_recent_hle_ring.slots[slot]);
        SafeWriteStr("\n");
    }
    SafeWriteStr("==========================================================\n");
    ::_exit(128 + sig);
}

} // namespace

size_t ComputeX64InsnLength(const uint8_t* insn, size_t max_bytes) noexcept {
#if defined(__linux__) && defined(__x86_64__)
    return DecodeX64InsnLength(insn, max_bytes);
#else
    (void)insn;
    (void)max_bytes;
    return 1U;
#endif
}

extern "C" __attribute__((ms_abi)) void* HleMsAbi_RageAlignedAlloc(uint64_t align, uint64_t size) noexcept {
    constexpr uint64_t kMaxAllocBytes = 64ULL * 1024ULL * 1024ULL * 1024ULL;
    constexpr uint64_t kMmapThreshold = 1ULL * 1024ULL * 1024ULL;
    if (size > kMaxAllocBytes) return nullptr;
    const size_t req_size = (size == 0ULL) ? 64U : static_cast<size_t>(size);
    size_t eff_align = 16U;
    if (align > eff_align && align <= 65536ULL) {
        size_t pow2 = 16U;
        while (pow2 < static_cast<size_t>(align)) pow2 <<= 1U;
        eff_align = pow2;
    }
    void* ptr = nullptr;
    RageAllocInfo info{0U, false};
    if (req_size >= kMmapThreshold) {
        // Lazy zero-filled pages: the guest may touch the full requested size,
        // but only touched pages cost host memory.
        const size_t page = 4096U;
        const size_t body = (req_size + page - 1U) & ~(page - 1U);
        const size_t map_sz = body + eff_align;
        void* raw = ::mmap(nullptr, map_sz, PROT_READ | PROT_WRITE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        if (raw == MAP_FAILED) return nullptr;
        const uintptr_t aligned = (reinterpret_cast<uintptr_t>(raw) + eff_align - 1U) & ~(uintptr_t{eff_align} - 1U);
        // Keep the mapping base recoverable: unmap the whole thing on free via a side table keyed by the aligned ptr.
        ptr = reinterpret_cast<void*>(aligned);
        info.map_size = map_sz;
        info.is_mmap = true;
        std::scoped_lock lock(g_rage_alloc_mtx);
        g_rage_alloc_raw[ptr] = raw;
        g_rage_alloc_ptrs[ptr] = info;
        return ptr;
    }
    if (::posix_memalign(&ptr, eff_align, req_size) != 0 || !ptr) {
        return nullptr;
    }
    std::memset(ptr, 0, req_size);
    {
        std::scoped_lock lock(g_rage_alloc_mtx);
        g_rage_alloc_ptrs[ptr] = info;
    }
    return ptr;
}

extern "C" __attribute__((ms_abi)) void HleMsAbi_RageAlignedFree(void* ptr) noexcept {
    if (!ptr) return;
    RageAllocInfo info{0U, false};
    void* raw = nullptr;
    bool owned = false;
    {
        std::scoped_lock lock(g_rage_alloc_mtx);
        auto it = g_rage_alloc_ptrs.find(ptr);
        if (it != g_rage_alloc_ptrs.end()) {
            owned = true;
            info = it->second;
            g_rage_alloc_ptrs.erase(it);
            if (info.is_mmap) {
                auto rit = g_rage_alloc_raw.find(ptr);
                if (rit != g_rage_alloc_raw.end()) {
                    raw = rit->second;
                    g_rage_alloc_raw.erase(rit);
                }
            }
        }
    }
    if (!owned) return;
    if (info.is_mmap) {
        if (raw) (void)::munmap(raw, info.map_size);
    } else {
        std::free(ptr);
    }
}

bool InstallRageAllocatorHooksIfPresent(uint64_t image_base, uint64_t image_size) noexcept {
#if defined(__linux__) && defined(__x86_64__)
    constexpr uint64_t kFreeRva  = 0x04D9C130ULL;
    constexpr uint64_t kAllocRva = 0x04D9C140ULL;
    if (image_base == 0ULL || image_size < kAllocRva + 16ULL) {
        return false;
    }
    if (!IsMappedAddressRange(image_base + kFreeRva, 0x20U)) {
        return false;
    }
    auto* p_free  = reinterpret_cast<uint8_t*>(image_base + kFreeRva);
    auto* p_alloc = reinterpret_cast<uint8_t*>(image_base + kAllocRva);

    static constexpr uint8_t kExpectedFreeSig[5]   = {0xE9U, 0x1BU, 0x00U, 0x00U, 0x00U};
    static constexpr uint8_t kExpectedAllocSig[14] = {
        0x48U, 0x89U, 0xC8U, 0x48U, 0x89U, 0xD1U, 0x48U, 0x89U, 0xC2U,
        0xE9U, 0x12U, 0x00U, 0x00U, 0x00U};
    if (std::memcmp(p_free, kExpectedFreeSig, sizeof(kExpectedFreeSig)) != 0 ||
        std::memcmp(p_alloc, kExpectedAllocSig, sizeof(kExpectedAllocSig)) != 0) {
        return false;
    }

    const uintptr_t page_start = (reinterpret_cast<uintptr_t>(p_free)) & ~uintptr_t{0xFFFU};
    const uintptr_t page_end   = (reinterpret_cast<uintptr_t>(p_alloc) + 15U) & ~uintptr_t{0xFFFU};
    const size_t    page_len   = static_cast<size_t>((page_end - page_start) + 4096U);
    if (::mprotect(reinterpret_cast<void*>(page_start), page_len, PROT_READ | PROT_WRITE | PROT_EXEC) != 0) {
        return false;
    }

    auto write_jmp = [](uint8_t* dst, uint64_t target) {
        dst[0] = 0x48U;
        dst[1] = 0xB8U;
        std::memcpy(dst + 2, &target, sizeof(target));
        dst[10] = 0xFFU;
        dst[11] = 0xE0U;
        dst[12] = 0xCCU;
        dst[13] = 0xCCU;
        dst[14] = 0xCCU;
        dst[15] = 0xCCU;
    };
    write_jmp(p_free, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&HleMsAbi_RageAlignedFree)));
    write_jmp(p_alloc, static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&HleMsAbi_RageAlignedAlloc)));
    __builtin___clear_cache(reinterpret_cast<char*>(p_free), reinterpret_cast<char*>(p_alloc + 16));
    (void)::mprotect(reinterpret_cast<void*>(page_start), page_len, PROT_READ | PROT_EXEC);

    std::fprintf(stdout,
                 "[RAGE_ALLOC] Hooked uninitialized guest allocator @ RVA +0x04D9C140 & free @ RVA +0x04D9C130.\n");
    return true;
#else
    (void)image_base;
    (void)image_size;
    return false;
#endif
}

void SetActiveGuestImageBase(uint64_t image_base, uint64_t image_size) noexcept {
    if (image_base != 0ULL) {
        g_guest_img_base.store(image_base, std::memory_order_release);
        g_guest_img_size.store(image_size, std::memory_order_release);
    }
}

void SetGuestTrapContinuationEnabled(bool enabled) noexcept {
    g_guest_trap_continue.store(enabled, std::memory_order_release);
    ResetFaultContinuationCounters();
}

void RecordRecentHleCall(std::string_view dll_name, std::string_view symbol_name, bool is_stub) noexcept {
    const uint32_t idx = g_recent_hle_ring.write_idx.fetch_add(1U, std::memory_order_acq_rel) %
                         static_cast<uint32_t>(kFaultTraceSlots);
    char* dst = g_recent_hle_ring.slots[idx];
    size_t pos = 0U;
    auto append = [&](std::string_view s) {
        for (char c : s) {
            if (pos + 1U >= kFaultTraceLen) break;
            dst[pos++] = c;
        }
    };
    append(dll_name);
    append("!");
    append(symbol_name);
    if (is_stub) append(" [STUB]");
    dst[pos] = '\0';
}

void InstallGuestFaultHandlers() noexcept {
    std::scoped_lock lock(g_fault_sig_mtx);
    const char* env_trap = std::getenv("SCARLETT_CONTINUE_ON_TRAP");
    g_env_trap_continue.store(env_trap && env_trap[0] == '1' && env_trap[1] == '\0',
                              std::memory_order_release);
    const char* env_segv = std::getenv("SCARLETT_CONTINUE_ON_SEGV");
    g_env_segv_continue.store(env_segv && env_segv[0] == '1' && env_segv[1] == '\0',
                              std::memory_order_release);
    if (g_fault_handler_depth == 0U) {
        ResetFaultContinuationCounters();

        struct sigaction sa_resumable{};
        sigemptyset(&sa_resumable.sa_mask);
        sa_resumable.sa_sigaction = &GuestFaultSignalHandler;
        sa_resumable.sa_flags     = SA_SIGINFO | SA_RESTART;
        (void)::sigaction(SIGSEGV, &sa_resumable, &g_prev_sigsegv);
        (void)::sigaction(SIGTRAP, &sa_resumable, &g_prev_sigtrap);

        struct sigaction sa_fatal{};
        sigemptyset(&sa_fatal.sa_mask);
        sa_fatal.sa_sigaction = &GuestFaultSignalHandler;
        sa_fatal.sa_flags     = SA_SIGINFO | SA_RESETHAND;
        (void)::sigaction(SIGILL, &sa_fatal, &g_prev_sigill);
    }
    ++g_fault_handler_depth;
}

void UninstallGuestFaultHandlers() noexcept {
    std::scoped_lock lock(g_fault_sig_mtx);
    if (g_fault_handler_depth == 0U) return;
    --g_fault_handler_depth;
    if (g_fault_handler_depth == 0U) {
        g_env_trap_continue.store(false, std::memory_order_release);
        g_env_segv_continue.store(false, std::memory_order_release);
        ResetFaultContinuationCounters();
        (void)::sigaction(SIGSEGV, &g_prev_sigsegv, nullptr);
        (void)::sigaction(SIGILL, &g_prev_sigill, nullptr);
        (void)::sigaction(SIGTRAP, &g_prev_sigtrap, nullptr);
    }
}

std::vector<std::string> GetRecentHleCallsSnapshot() noexcept {
    std::vector<std::string> out;
    const uint32_t cur = g_recent_hle_ring.write_idx.load(std::memory_order_acquire);
    const uint32_t count = (cur < kFaultTraceSlots) ? cur : static_cast<uint32_t>(kFaultTraceSlots);
    out.reserve(count);
    for (uint32_t i = 0; i < count; ++i) {
        const uint32_t slot = (cur - 1U - i) % static_cast<uint32_t>(kFaultTraceSlots);
        out.emplace_back(g_recent_hle_ring.slots[slot]);
    }
    return out;
}

GuestThreadContext::GuestThreadContext(uint64_t thread_arena_base, scarlett::gx12::Gx12Context* gx12_ctx)
    : arena_base_(thread_arena_base), gx12_ctx_(gx12_ctx) {}

GuestThreadContext::~GuestThreadContext() {
    if (saved_host_gs_ != 0) {
        syscall(SYS_arch_prctl, ARCH_SET_GS, saved_host_gs_);
    }
}

void GuestThreadContext::BindDefaultHleThunks(scarlett::loader::PeXvcLoader& loader) {
    scarlett::loader::PeXvcLoader::SetActiveLoader(&loader);
    PopulateDefaultHleThunks(loader);
}

bool GuestThreadContext::InitializeThreadEnvironment() {
    constexpr size_t kThreadRegionBytes = 0x110000ULL;
    if (mprotect(reinterpret_cast<void*>(arena_base_), kThreadRegionBytes, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    std::memset(reinterpret_cast<void*>(arena_base_), 0, kThreadRegionBytes);

    teb_va_        = arena_base_;
    peb_va_        = arena_base_ + 0x2000ULL;
    const uint64_t ldr_va       = arena_base_ + 0x3000ULL;
    const uint64_t proc_prm_va  = arena_base_ + 0x3400ULL;
    const uint64_t tls_ptr_va   = arena_base_ + 0x4000ULL;
    const uint64_t tls_slot0_va = arena_base_ + 0x5000ULL;
    stack_base_va_ = arena_base_ + 0x10000ULL;
    stack_top_va_  = arena_base_ + kThreadRegionBytes - 0x40ULL;

    // Seed TLS slot 0 pointer so _tls_index = 0 accesses via gs:[0x58] never dereference null
    *reinterpret_cast<uint64_t*>(tls_ptr_va) = tls_slot0_va;
    ApplyImageTlsTemplate(arena_base_);

    auto* teb = reinterpret_cast<GuestTeb*>(teb_va_);
    teb->exception_list = 0xFFFFFFFFFFFFFFFFULL;
    teb->stack_base     = stack_top_va_;
    teb->stack_limit    = stack_base_va_;
    teb->self_teb       = teb_va_;
    teb->process_id     = static_cast<uint64_t>(::getpid());
    teb->thread_id      = static_cast<uint64_t>(GetCurrentThreadId());
    teb->tls_array      = tls_ptr_va;
    teb->peb_address    = peb_va_;

    // Minimal self-consistent PEB_LDR_DATA & RTL_USER_PROCESS_PARAMETERS stubs
    *reinterpret_cast<uint32_t*>(ldr_va + 0x00ULL)      = 0x58U; // Length
    *reinterpret_cast<uint8_t*>(ldr_va + 0x04ULL)       = 1U;    // Initialized
    *reinterpret_cast<uint32_t*>(proc_prm_va + 0x00ULL) = 0x400U;// MaximumLength
    *reinterpret_cast<uint32_t*>(proc_prm_va + 0x04ULL) = 0x100U;// Length
    *reinterpret_cast<uint32_t*>(proc_prm_va + 0x08ULL) = 1U;    // Flags

    auto* peb = reinterpret_cast<GuestPeb*>(peb_va_);
    peb->mutant             = 0xFFFFFFFFFFFFFFFFULL;
    peb->image_base_address = g_guest_img_base.load(std::memory_order_relaxed);
    if (peb->image_base_address == 0ULL) {
        peb->image_base_address = 0x020001800000ULL;
    }
    peb->ldr                = ldr_va;
    peb->process_parameters = proc_prm_va;
    peb->process_heap       = 0x020010000000ULL;

    tl_stats      = &stats_;
    tl_gx12_ctx   = gx12_ctx_;
    if (tl_arena_base == 0ULL && arena_base_ >= 0x020000000000ULL && arena_base_ < 0x030000000000ULL) {
        tl_arena_base = 0x020000000000ULL;
    }
    if (tl_next_com_arena == 0ULL) {
        tl_next_com_arena = arena_base_ + 0x800000ULL;
    }

    env_ready_ = true;
    std::fprintf(stdout, "[GUEST_CPU] Initialized x86-64 TEB @ 0x%012llX (PEB=0x%012llX, StackTop=0x%012llX)\n",
                 static_cast<unsigned long long>(teb_va_),
                 static_cast<unsigned long long>(peb_va_),
                 static_cast<unsigned long long>(stack_top_va_));
    return true;
}

uint64_t GuestThreadContext::ExecuteEntryPoint(uint64_t entry_point_va, uint64_t hinstance_va) {
    if (!env_ready_ || entry_point_va == 0) return 0;

    if (hinstance_va != 0ULL) {
        if (g_guest_img_base.load(std::memory_order_relaxed) == 0ULL) {
            SetActiveGuestImageBase(hinstance_va, 0ULL);
        }
        auto* peb = reinterpret_cast<GuestPeb*>(peb_va_);
        peb->image_base_address = hinstance_va;
    }
    ApplyImageTlsTemplate(arena_base_);

    // Re-sync critical TEB self/thread fields on the executing thread
    auto* teb = reinterpret_cast<GuestTeb*>(teb_va_);
    teb->self_teb    = teb_va_;
    teb->peb_address = peb_va_;
    teb->thread_id   = static_cast<uint64_t>(GetCurrentThreadId());

    struct FaultHandlerGuard {
        FaultHandlerGuard() noexcept { InstallGuestFaultHandlers(); }
        ~FaultHandlerGuard() noexcept { UninstallGuestFaultHandlers(); }
    } fault_guard;

    uint64_t prev_gs = 0;
    syscall(SYS_arch_prctl, ARCH_GET_GS, &prev_gs);
    saved_host_gs_ = prev_gs;
    if (syscall(SYS_arch_prctl, ARCH_SET_GS, teb_va_) != 0) {
        std::fprintf(stderr, "[GUEST_CPU] Warning: ARCH_SET_GS(0x%012llX) failed!\n",
                     static_cast<unsigned long long>(teb_va_));
    }

    tl_stats    = &stats_;
    tl_gx12_ctx = gx12_ctx_;

    using GuestMsEntryFn = uint64_t (__attribute__((ms_abi)) *)(uint64_t hinstance, uint32_t reason, void* reserved);
    const auto entry_fn = reinterpret_cast<GuestMsEntryFn>(entry_point_va);
    const uint64_t ret = entry_fn(hinstance_va, 1U, nullptr);

    syscall(SYS_arch_prctl, ARCH_SET_GS, prev_gs);
    saved_host_gs_ = 0;
    return ret;
}

void* CreateGuestSwapChain(scarlett::gx12::Gx12Context* gx12, uint32_t buffer_count) {
    if (!gx12) return nullptr;
    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return nullptr;
    auto* sc   = new (blk) GuestSwapChainObject{};
    auto* vtbl = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 16; ++i) vtbl[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_NotImplemented));
    vtbl[0] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_QueryInterface));
    vtbl[1] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_AddRef));
    vtbl[2] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_Release));
    vtbl[8] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&SwapChain_Present));
    sc->header.lp_vtbl   = vtbl;
    sc->header.ref_count = 1U;
    sc->header.magic     = 0x44584749U;
    sc->header.gx12      = gx12;
    sc->buffer_count     = buffer_count;
    return sc;
}
extern "C" __attribute__((ms_abi)) int32_t Hle_CreateDXGIFactory1(const void* riid, void** pp_factory) {
    (void)riid;
    if (tl_stats) ++tl_stats->hle_create_dxgi_factory_calls;
    if (!pp_factory) return static_cast<int32_t>(0x80070057U);
    scarlett::gx12::Gx12Context* gx12 = tl_gx12_ctx;
    if (!gx12) return static_cast<int32_t>(0x80004005U);
    void* factory = CreateGuestDxgiFactory(gx12);
    if (!factory) return static_cast<int32_t>(0x8007000EU);
    *pp_factory = factory;
    std::fprintf(stdout, "[HLE_ABI] dxgi!CreateDXGIFactory1 -> Factory=0x%012llX\n",
                 static_cast<unsigned long long>(static_cast<uintptr_t>(reinterpret_cast<uint64_t>(factory))));
    return 0;
}

extern "C" __attribute__((ms_abi)) int32_t Hle_CreateDXGIFactory2(uint32_t flags, const void* riid, void** pp_factory) {
    (void)flags;
    return Hle_CreateDXGIFactory1(riid, pp_factory);
}
void* CreateGuestDxgiFactory(scarlett::gx12::Gx12Context* gx12) {
    if (!gx12) return nullptr;
    void* blk = AllocComArenaBlock(0x1000);
    if (!blk) return nullptr;
    auto* factory = new (blk) GuestDxgiFactoryObject{};
    auto* vtbl    = reinterpret_cast<uint64_t*>(static_cast<uint8_t*>(blk) + 0x100);
    for (int i = 0; i < 16; ++i) vtbl[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_NotImplemented));
    vtbl[0]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_QueryInterface));
    vtbl[1]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_AddRef));
    vtbl[2]  = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Com_Release));
    vtbl[10] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(&Factory_CreateSwapChain));
    factory->header.lp_vtbl   = vtbl;
    factory->header.ref_count = 1U;
    factory->header.magic     = 0x46414354U;
    factory->header.gx12      = gx12;
    return factory;
}
} // namespace scarlett::cpu

