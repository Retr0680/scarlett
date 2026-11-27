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

} // namespace scarlett::gx12
