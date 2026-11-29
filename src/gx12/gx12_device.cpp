#include <thread>
#include <chrono>
#include <atomic>
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::gx12 {

HRESULT Gx12Context::Initialize(
    uintptr_t vmem_arena_base, const D3D12XBOX_CREATE_DEVICE_PARAMETERS* params) {
    vmem_arena_base_ = vmem_arena_base;
    page_table_      = std::make_unique<GpuPageMapping[]>(kArenaPages64K);

    UINT dxgi_flags = 0;
    if (params && (params->ProcessDebugFlags & 1)) {
        ComPtr<ID3D12Debug1> debug_ctrl;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debug_ctrl)))) {
            debug_ctrl->EnableDebugLayer();
            dxgi_flags |= DXGI_CREATE_FACTORY_DEBUG;
        }
    }

    HRESULT hr = CreateDXGIFactory2(dxgi_flags, IID_PPV_ARGS(&dxgi_factory_));
    if (FAILED(hr)) return hr;

    hr = dxgi_factory_->EnumAdapterByGpuPreference(
        0, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&adapter_));
    if (FAILED(hr)) return hr;

    // Require D3D_FEATURE_LEVEL_12_2 (Ultimate / RDNA2 / Ampere+) for SM 6.6, Mesh Shaders & Raytracing
    hr = D3D12CreateDevice(adapter_.Get(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(&device_));
    if (FAILED(hr)) return hr;

    // Allocate the global 1,000,000-descriptor SM 6.6 ResourceDescriptorHeap
    D3D12_DESCRIPTOR_HEAP_DESC srv_heap_desc{
        .Type           = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV,
        .NumDescriptors = 1'000'000,
        .Flags          = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
        .NodeMask       = 0
    };
    hr = device_->CreateDescriptorHeap(&srv_heap_desc, IID_PPV_ARGS(&global_srv_uav_heap_));
    if (FAILED(hr)) return hr;

    srv_descriptor_size_ = device_->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);

    std::fprintf(stdout,
        "[GX12] Initialized Host D3D12Device10 (Feature Level 12_2) + 1M Bindless Descriptor Heap.\n");
    return S_OK;
}

HRESULT Gx12Context::RegisterGraphicsMemoryRange(void* guest_cpu_va, size_t size_bytes) {
    std::scoped_lock lock(heap_mutex_);

    if (!vram_budget_.TryReserveBudget(reinterpret_cast<uint64_t>(guest_cpu_va), size_bytes, frame_index_++)) {
        std::fprintf(stderr, "[GX12] 5.0 GB VRAM ceiling reached, failed to reserve %zu bytes\n", size_bytes);
        return E_OUTOFMEMORY;
    }

    ComPtr<ID3D12Heap> host_heap;
    HRESULT hr = device_->OpenExistingHeapFromAddress(guest_cpu_va, IID_PPV_ARGS(&host_heap));
    if (FAILED(hr)) {
        std::fprintf(stderr, "[GX12] OpenExistingHeapFromAddress(%p, %zu) failed: 0x%08X\n",
                     guest_cpu_va, size_bytes, static_cast<unsigned int>(hr));
        return hr;
    }

    D3D12_RESOURCE_DESC buf_desc{
        .Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment          = D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT,
        .Width              = size_bytes,
        .Height             = 1,
        .DepthOrArraySize   = 1,
        .MipLevels          = 1,
        .Format             = DXGI_FORMAT_UNKNOWN,
        .SampleDesc         = {1, 0},
        .Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags              = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
                              D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER
    };

    ComPtr<ID3D12Resource> placed_buf;
    hr = device_->CreatePlacedResource(
        host_heap.Get(),
        0,
        &buf_desc,
        D3D12_RESOURCE_STATE_COMMON,
        nullptr,
        IID_PPV_ARGS(&placed_buf));
    if (FAILED(hr)) return hr;

    const D3D12_GPU_VIRTUAL_ADDRESS gpu_va = placed_buf->GetGPUVirtualAddress();
    const uintptr_t guest_base = reinterpret_cast<uintptr_t>(guest_cpu_va);
    const size_t start_page    = (guest_base - vmem_arena_base_) >> 16;
    const size_t num_pages     = size_bytes >> 16;

    for (size_t i = 0; i < num_pages && (start_page + i) < kArenaPages64K; ++i) {
        page_table_[start_page + i] = GpuPageMapping{
            .host_heap   = host_heap.Get(),
            .placed_buf  = placed_buf.Get(),
            .host_gpu_va = gpu_va,
            .guest_base  = guest_base
        };
    }

    imported_heaps_.push_back(std::move(host_heap));
    placed_buffers_.push_back(std::move(placed_buf));

    std::fprintf(stdout,
        "[GX12] Zero-Copy Alias: Guest CPU VA 0x%016llX -> Host GPU VA 0x%016llX (%zu KB)\n",
        static_cast<unsigned long long>(guest_base),
        static_cast<unsigned long long>(gpu_va),
        size_bytes / 1024);
    return S_OK;
}

uint32_t Gx12Context::AllocateBindlessSrvSlot(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_handle) {
    const uint32_t idx = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    D3D12_CPU_DESCRIPTOR_HANDLE base = global_srv_uav_heap_->GetCPUDescriptorHandleForHeapStart();
    base.ptr += static_cast<SIZE_T>(idx) * srv_descriptor_size_;
    if (out_cpu_handle) *out_cpu_handle = base;
    return idx;
}

void Gx12Context::SetComputeRoot32BitConstants(
    uint32_t root_parameter_index,
    uint32_t num_32bit_values,
    const void* src_data,
    uint32_t dest_offset_in_32bit_values) noexcept {
    (void)root_parameter_index;
    if (!src_data || num_32bit_values == 0) return;
    const auto* words = static_cast<const uint32_t*>(src_data);
    for (uint32_t i = 0; i < num_32bit_values; ++i) {
        const size_t sgpr_idx = static_cast<size_t>(dest_offset_in_32bit_values) + i;
        if (sgpr_idx < compute_sgpr_bank_.size()) {
            compute_sgpr_bank_[sgpr_idx] = words[i];
        }
    }
}

bool Gx12Context::DispatchCompute(
    uint32_t thread_group_count_x,
    uint32_t thread_group_count_y,
    uint32_t thread_group_count_z,
    std::vector<uint32_t>& vgpr_inout,
    bool* out_cache_hit) {
    if (!display_engine_ || bound_compute_microcode_.empty()) {
        return false;
    }
    return display_engine_->ExecuteGuestComputeDispatch(
        bound_compute_microcode_,
        thread_group_count_x,
        thread_group_count_y,
        thread_group_count_z,
        compute_sgpr_bank_,
        vgpr_inout,
        out_cache_hit);
}


uint32_t Gx12Context::RegisterRdna2Texture(
    const Rdna2TextureDescriptor& t_desc,
    const void* override_pixel_data,
    size_t override_byte_size) {
    const uint32_t width  = (t_desc.word2 & 0x3FFFu) + 1u;
    const uint32_t height = ((t_desc.word2 >> 14) & 0x3FFFu) + 1u;
    const uint32_t slot   = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    if (global_srv_uav_heap_) {
        D3D12_CPU_DESCRIPTOR_HANDLE base = global_srv_uav_heap_->GetCPUDescriptorHandleForHeapStart();
        base.ptr += static_cast<SIZE_T>(slot) * srv_descriptor_size_;
    }

    const uint64_t guest_va = static_cast<uint64_t>(t_desc.base_address_256b) << 8;
    const size_t expected_bytes = static_cast<size_t>(width) * static_cast<size_t>(height) * 4u;
    const void* src_pixels = override_pixel_data ? override_pixel_data : reinterpret_cast<const void*>(guest_va);
    const size_t byte_size = (override_byte_size > 0) ? override_byte_size : expected_bytes;

    if (display_engine_ && src_pixels && byte_size >= expected_bytes) {
        if (!display_engine_->RegisterBindlessTexture2D(
                slot, width, height, VK_FORMAT_R8G8B8A8_UNORM, src_pixels, expected_bytes)) {
            return 0;
        }
    }
    std::fprintf(stdout,
                 "[GX12_T#] Bound Guest T# (GuestVA=0x%012llX, %ux%u) -> Bindless Slot #%u.\n",
                 static_cast<unsigned long long>(guest_va), width, height, slot);
    return slot;
}


void Gx12Context::SetGraphicsRoot32BitConstants(
    uint32_t root_parameter_index,
    uint32_t num_32bit_values,
    const void* src_data,
    uint32_t dest_offset_in_32bit_values) noexcept {
    (void)root_parameter_index;
    if (!src_data || num_32bit_values == 0) return;
    const auto* words = static_cast<const uint32_t*>(src_data);
    for (uint32_t i = 0; i < num_32bit_values; ++i) {
        const size_t sgpr_idx = static_cast<size_t>(dest_offset_in_32bit_values) + i;
        if (sgpr_idx < graphics_sgpr_bank_.size()) {
            graphics_sgpr_bank_[sgpr_idx] = words[i];
        }
    }
}

bool Gx12Context::DrawInstanced(
    uint32_t vertex_count_per_instance,
    uint32_t instance_count,
    uint32_t start_vertex_location,
    uint32_t start_instance_location,
    bool* out_cache_hit) {
    if (!display_engine_ || bound_vs_microcode_.empty() || bound_ps_microcode_.empty()) {
        return false;
    }
    return display_engine_->ExecuteGuestGraphicsDraw(
        bound_vs_microcode_,
        bound_ps_microcode_,
        vertex_count_per_instance,
        instance_count,
        start_vertex_location,
        start_instance_location,
        graphics_sgpr_bank_,
        out_cache_hit);
}


uint32_t Gx12Context::RegisterRdna2Buffer(
    uint64_t guest_gpu_va,
    const void* data,
    size_t byte_size) {
    const uint32_t slot = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    const void* src_bytes = data ? data : reinterpret_cast<const void*>(guest_gpu_va);
    if (display_engine_ && src_bytes && byte_size > 0) {
        if (!display_engine_->RegisterBindlessBuffer(slot, src_bytes, byte_size)) {
            return 0;
        }
    }
    std::fprintf(stdout, "[GX12_V#] Bound Guest V# Vertex Buffer (GuestVA=0x%012llX, %zu bytes) -> Bindless Slot #%u.\n",
                 static_cast<unsigned long long>(guest_gpu_va), byte_size, slot);
    return slot;
}


void Gx12Context::IASetIndexBuffer(
    uint64_t guest_gpu_va,
    const void* data,
    size_t byte_size,
    bool is_32bit_index) noexcept {
    bound_index_data_     = data ? data : reinterpret_cast<const void*>(guest_gpu_va);
    bound_index_bytes_    = byte_size;
    bound_index_is_32bit_ = is_32bit_index;
    std::fprintf(stdout, "[GX12_IB] Bound Guest Index Buffer (GuestVA=0x%012llX, %zu bytes, %s).\n",
                 static_cast<unsigned long long>(guest_gpu_va), byte_size, is_32bit_index ? "R32_UINT" : "R16_UINT");
}

bool Gx12Context::DrawIndexedInstanced(
    uint32_t index_count_per_instance,
    uint32_t instance_count,
    uint32_t start_index_location,
    int32_t base_vertex_location,
    uint32_t start_instance_location,
    bool* out_cache_hit) {
    if (!display_engine_ || bound_vs_microcode_.empty() || bound_ps_microcode_.empty() ||
        !bound_index_data_ || bound_index_bytes_ == 0) {
        return false;
    }
    return display_engine_->ExecuteGuestGraphicsDrawIndexed(
        bound_vs_microcode_,
        bound_ps_microcode_,
        bound_index_data_,
        bound_index_bytes_,
        bound_index_is_32bit_,
        index_count_per_instance,
        instance_count,
        start_index_location,
        base_vertex_location,
        start_instance_location,
        graphics_sgpr_bank_,
        out_cache_hit);
}


namespace {
std::vector<uint32_t> ReadGuestRdna2Microcode(uint64_t guest_va) {
    std::vector<uint32_t> words;
    if (guest_va == 0) return words;
    const auto* ptr = reinterpret_cast<const uint32_t*>(guest_va);
    for (size_t i = 0; i < 1024; ++i) {
        const uint32_t w = ptr[i];
        words.push_back(w);
        if (w == 0xBF8C0000U || w == 0xBF8C000CU) {
            break;
        }
    }
    return words;
}
} // namespace

bool Gx12Context::ExecutePm4CommandBuffer(
    std::span<const uint32_t> pm4_dwords,
    uint32_t* out_packets_executed) {
    if (pm4_dwords.empty()) return false;
    size_t cursor = 0;
    uint32_t pkt_count = 0;

    while (cursor < pm4_dwords.size()) {
        const uint32_t hdr = pm4_dwords[cursor];
        const uint32_t pkt_type = (hdr >> 30) & 0x3U;
        if (pkt_type != 3U) {
            std::fprintf(stderr, "[GX12_PM4] Unsupported PM4 packet type %u at dword %zu.\n", pkt_type, cursor);
            return false;
        }

        const uint32_t body_words = ((hdr >> 16) & 0x3FFFU) + 1U;
        const uint32_t opcode     = (hdr >> 8) & 0xFFU;
        const size_t   next_cursor = cursor + 1U + body_words;
        if (next_cursor > pm4_dwords.size()) {
            std::fprintf(stderr, "[GX12_PM4] Truncated Type-3 packet (op=0x%02X) at dword %zu.\n", opcode, cursor);
            return false;
        }

        const uint32_t* payload = pm4_dwords.data() + cursor + 1U;

        switch (opcode) {
            case 0x10U: { // IT_NOP
                break;
            }
            case 0x76U: { // IT_SET_SH_REG
                if (body_words < 2U) return false;
                const uint32_t base_reg = 0x2C00U + (payload[0] & 0xFFFFU);
                const uint32_t reg_cnt  = body_words - 1U;
                for (uint32_t r = 0; r < reg_cnt; ++r) {
                    const uint32_t reg = base_reg + r;
                    const uint32_t val = payload[1U + r];
                    if (reg == 0x2C08U) { // SPI_SHADER_PGM_LO_PS
                        pm4_ps_pgm_va_ = (pm4_ps_pgm_va_ & 0xFFFFFFFF00000000ULL) | (static_cast<uint64_t>(val) << 8);
                    } else if (reg == 0x2C09U) { // SPI_SHADER_PGM_HI_PS
                        pm4_ps_pgm_va_ = (pm4_ps_pgm_va_ & 0x000000FFFFFFFFFFULL) | (static_cast<uint64_t>(val) << 40);
                        bound_ps_microcode_ = ReadGuestRdna2Microcode(pm4_ps_pgm_va_);
                    } else if (reg >= 0x2C0CU && reg <= 0x2C2BU) { // SPI_SHADER_USER_DATA_PS_0..31
                        SetGraphicsRoot32BitConstants(0, 1, &val, reg - 0x2C0CU);
                    } else if (reg == 0x2C48U) { // SPI_SHADER_PGM_LO_VS
                        pm4_vs_pgm_va_ = (pm4_vs_pgm_va_ & 0xFFFFFFFF00000000ULL) | (static_cast<uint64_t>(val) << 8);
                    } else if (reg == 0x2C49U) { // SPI_SHADER_PGM_HI_VS
                        pm4_vs_pgm_va_ = (pm4_vs_pgm_va_ & 0x000000FFFFFFFFFFULL) | (static_cast<uint64_t>(val) << 40);
                        bound_vs_microcode_ = ReadGuestRdna2Microcode(pm4_vs_pgm_va_);
                    } else if (reg >= 0x2C4CU && reg <= 0x2C5BU) { // SPI_SHADER_USER_DATA_VS_0..15
                        SetGraphicsRoot32BitConstants(0, 1, &val, reg - 0x2C4CU);
                    } else if (reg == 0x2E00U) { // SPI_SHADER_PGM_LO_CS
                        pm4_cs_pgm_va_ = (pm4_cs_pgm_va_ & 0xFFFFFFFF00000000ULL) | (static_cast<uint64_t>(val) << 8);
                    } else if (reg == 0x2E01U) { // SPI_SHADER_PGM_HI_CS
                        pm4_cs_pgm_va_ = (pm4_cs_pgm_va_ & 0x000000FFFFFFFFFFULL) | (static_cast<uint64_t>(val) << 40);
                        bound_cs_microcode_ = ReadGuestRdna2Microcode(pm4_cs_pgm_va_);
                        bound_compute_microcode_ = bound_cs_microcode_;
                    } else if (reg >= 0x2E40U && reg <= 0x2E5FU) { // SPI_SHADER_USER_DATA_CS_0..31
                        SetComputeRoot32BitConstants(0, 1, &val, reg - 0x2E40U);
                    }
                }
                break;
            }
            case 0x27U: { // IT_DRAW_INDEX_2 (max_size, ib_lo, ib_hi, index_count, draw_initiator)
                if (body_words < 5U) return false;
                const uint32_t max_size    = payload[0];
                const uint64_t ib_va       = static_cast<uint64_t>(payload[1]) | (static_cast<uint64_t>(payload[2]) << 32);
                const uint32_t index_count = payload[3];
                const uint32_t initiator   = payload[4];
                const bool is_32bit        = ((initiator >> 21) & 0x1U) != 0;
                const size_t ib_bytes      = static_cast<size_t>(max_size) * (is_32bit ? 4U : 2U);
                IASetIndexBuffer(ib_va, nullptr, ib_bytes, is_32bit);
                std::fprintf(stdout, "[GX12_PM4] IT_DRAW_INDEX_2 -> IndexCount=%u, IB_VA=0x%012llX (%s).\n",
                             index_count, static_cast<unsigned long long>(ib_va), is_32bit ? "R32_UINT" : "R16_UINT");
                if (!bound_index_data_ || bound_index_bytes_ == 0U || index_count == 0U) return false;
                if (display_engine_) {
                    if (!DrawIndexedInstanced(index_count, 1, 0, 0, 0)) return false;
                }
                break;
            }
            case 0x2DU: { // IT_DRAW_INDEX_AUTO (vertex_count, draw_initiator)
                if (body_words < 2U) return false;
                const uint32_t vertex_count = payload[0];
                std::fprintf(stdout, "[GX12_PM4] IT_DRAW_INDEX_AUTO -> VertexCount=%u.\n", vertex_count);
                if (vertex_count == 0U) return false;
                if (display_engine_) {
                    if (!DrawInstanced(vertex_count, 1, 0, 0)) return false;
                }
                break;
            }
            case 0x15U: { // IT_DISPATCH_DIRECT (dim_x, dim_y, dim_z, dispatch_initiator)
                if (body_words < 4U) return false;
                const uint32_t dim_x = payload[0];
                const uint32_t dim_y = payload[1];
                const uint32_t dim_z = payload[2];
                std::fprintf(stdout, "[GX12_PM4] IT_DISPATCH_DIRECT -> ThreadGroups=(%u, %u, %u).\n", dim_x, dim_y, dim_z);
                if (display_engine_ && !bound_cs_microcode_.empty()) {
                    std::vector<uint32_t> pm4_cs_vgprs(16, 0);
                    if (!DispatchCompute(dim_x, dim_y, dim_z, pm4_cs_vgprs)) return false;
                }
                break;
            }
            default:
                std::fprintf(stderr, "[GX12_PM4] Unhandled Type-3 opcode 0x%02X (words=%u).\n", opcode, body_words);
                return false;
        }

        ++pkt_count;
        cursor = next_cursor;
    }

    if (out_packets_executed) *out_packets_executed = pkt_count;
    return true;
}

} // namespace scarlett::gx12

namespace scarlett::gx12 {
bool Gx12Context::PresentFrame(uint32_t sync_interval) {
    const uint32_t clamped_interval = (sync_interval > 4U) ? 4U : sync_interval;
    const auto now_ns = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (clamped_interval > 0U && last_present_ns_ > 0) {
        const int64_t target_period_ns = static_cast<int64_t>(clamped_interval) * 16666667LL;
        const int64_t elapsed_ns = now_ns - last_present_ns_;
        if (elapsed_ns > 0 && elapsed_ns < target_period_ns) {
            const int64_t rem_ns = target_period_ns - elapsed_ns;
            if (rem_ns > 0 && rem_ns < 5000000LL) {
                std::this_thread::sleep_for(std::chrono::nanoseconds(rem_ns));
            }        }    }
    last_present_ns_ = std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    std::atomic_thread_fence(std::memory_order_seq_cst);
    frame_pacing_waits_.fetch_add(1ULL, std::memory_order_acq_rel);
    const uint64_t count = present_count_.fetch_add(1ULL, std::memory_order_acq_rel) + 1ULL;
    const uint32_t next_idx = (current_frame_index_.load(std::memory_order_acquire) + 1U) % 3U;
    current_frame_index_.store(next_idx, std::memory_order_release);
    last_sync_interval_.store(clamped_interval, std::memory_order_release);
    std::fprintf(stdout, "[GX12_PRESENT] Frame=%u PresentCount=%llu SyncInterval=%u PacingWaits=%llu\n", next_idx, static_cast<unsigned long long>(count), clamped_interval, static_cast<unsigned long long>(frame_pacing_waits_.load(std::memory_order_acquire)));
    return true;
}
} // namespace scarlett::gx12
