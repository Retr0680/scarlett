#include <thread>
#include <chrono>
#include <atomic>
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/gx12/pso_cache.hpp"
#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::gx12 {

namespace {

uint64_t HashWordsFnv1a(std::span<const uint32_t> words) noexcept {
    uint64_t h = 14695981039346656037ULL;
    for (uint32_t w : words) {
        h ^= static_cast<uint64_t>(w);
        h *= 1099511628211ULL;
    }
    return h;
}

uint32_t ExpectedSpirvExecutionModel(SpirvShaderStage stage) noexcept {
    switch (stage) {
        case SpirvShaderStage::Vertex:  return 0U; // Vertex
        case SpirvShaderStage::Pixel:   return 4U; // Fragment
        case SpirvShaderStage::Compute: return 5U; // GLCompute
    }
    return 0xFFFFFFFFU;
}

} // namespace

bool ValidateSpirvStageBinary(
    std::span<const uint32_t> spirv_words,
    SpirvShaderStage expected_stage,
    std::string* out_entry_point) {
    if (spirv_words.size() < 5U || spirv_words[0] != 0x07230203U) {
        return false;
    }

    const uint32_t expected_exec_model = ExpectedSpirvExecutionModel(expected_stage);
    size_t idx = 5U;
    while (idx < spirv_words.size()) {
        const uint32_t inst       = spirv_words[idx];
        const uint32_t word_count = inst >> 16;
        const uint32_t opcode     = inst & 0xFFFFU;
        if (word_count == 0U || idx + word_count > spirv_words.size()) {
            return false;
        }

        // OpEntryPoint (opcode 15): [exec_model, entry_id, name_utf8...]
        if (opcode == 15U && word_count >= 4U) {
            const uint32_t exec_model = spirv_words[idx + 1U];
            if (exec_model == expected_exec_model) {
                const char* name_bytes = reinterpret_cast<const char*>(&spirv_words[idx + 3U]);
                const size_t max_chars = static_cast<size_t>(word_count - 3U) * sizeof(uint32_t);
                const size_t name_len  = strnlen(name_bytes, max_chars);
                if (name_len > 0U && name_len < max_chars) {
                    if (out_entry_point) {
                        out_entry_point->assign(name_bytes, name_len);
                    }
                    return true;
                }
            }
        }
        idx += word_count;
    }
    return false;
}

bool BoundSpirvShader::IsValid() const noexcept {
    if (entry_point.empty()) return false;
    return ValidateSpirvStageBinary(spirv_words, stage, nullptr);
}

bool Gx12ComputePipelineState::IsValid() const noexcept {
    return cs.stage == SpirvShaderStage::Compute && cs.IsValid();
}

bool Gx12GraphicsPipelineState::IsValid() const noexcept {
    return vs.stage == SpirvShaderStage::Vertex && vs.IsValid() &&
           ps.stage == SpirvShaderStage::Pixel  && ps.IsValid();
}

Gx12Context::Gx12Context() = default;
Gx12Context::~Gx12Context() = default;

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
    if (thread_group_count_x == 0U || thread_group_count_y == 0U || thread_group_count_z == 0U) {
        return false;
    }
    if (!EnsureComputeSpirvBound()) {
        return false;
    }
    validated_compute_dispatches_.fetch_add(1ULL, std::memory_order_relaxed);
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        if (bound_compute_pso_.IsValid()) {
            GuestBufferBinding uav0 = bound_cmp_uav0_;
            GuestBufferBinding cbv0 = bound_cmp_cbv0_;
            GuestBufferBinding srv0 = bound_cmp_srv0_;
            GuestTextureBinding srv_tex = bound_cmp_srv_tex_;
            if (uav0.guest_va != 0ULL && !uav0.host_data) uav0.host_data = reinterpret_cast<const void*>(uav0.guest_va);
            if (cbv0.guest_va != 0ULL && !cbv0.host_data) cbv0.host_data = reinterpret_cast<const void*>(cbv0.guest_va);
            if (srv0.guest_va != 0ULL && !srv0.host_data) srv0.host_data = reinterpret_cast<const void*>(srv0.guest_va);
            if (srv_tex.guest_va != 0ULL && !srv_tex.pixel_data) srv_tex.pixel_data = reinterpret_cast<const void*>(srv_tex.guest_va);
            return display_engine_->ExecuteGuestComputeDispatchSpirv(
                bound_compute_pso_.cs.spirv_words,
                bound_compute_pso_.cs.entry_point.c_str(),
                thread_group_count_x,
                thread_group_count_y,
                thread_group_count_z,
                compute_sgpr_bank_,
                vgpr_inout,
                out_cache_hit,
                uav0,
                cbv0,
                srv0,
                srv_tex,
                bound_cmp_sampler_);
        }
        if (!bound_compute_microcode_.empty()) {
            return display_engine_->ExecuteGuestComputeDispatch(
                bound_compute_microcode_,
                thread_group_count_x,
                thread_group_count_y,
                thread_group_count_z,
                compute_sgpr_bank_,
                vgpr_inout,
                out_cache_hit);
        }
        return false;
    }
    if (out_cache_hit) *out_cache_hit = false;
    return true;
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

    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE &&
        src_pixels && byte_size >= expected_bytes) {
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
    if (vertex_count_per_instance == 0U || instance_count == 0U) {
        return false;
    }
    if (!EnsureGraphicsSpirvBound()) {
        return false;
    }
    validated_graphics_draws_.fetch_add(1ULL, std::memory_order_relaxed);
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE &&
        !bound_vs_microcode_.empty() && !bound_ps_microcode_.empty()) {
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
    if (out_cache_hit) *out_cache_hit = false;
    return true;
}


uint32_t Gx12Context::RegisterRdna2Buffer(
    uint64_t guest_gpu_va,
    const void* data,
    size_t byte_size) {
    const uint32_t slot = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    const void* src_bytes = data ? data : reinterpret_cast<const void*>(guest_gpu_va);
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE &&
        src_bytes && byte_size > 0) {
        if (!display_engine_->RegisterBindlessBuffer(slot, src_bytes, byte_size)) {
            return 0;
        }
    }
    std::fprintf(stdout, "[GX12_V#] Bound Guest V# Vertex Buffer (GuestVA=0x%012llX, %zu bytes) -> Bindless Slot #%u.\n",
                 static_cast<unsigned long long>(guest_gpu_va), byte_size, slot);
    return slot;
}


void Gx12Context::IASetVertexBuffers(
    uint32_t start_slot,
    uint32_t num_views,
    const D3D12_VERTEX_BUFFER_VIEW* views) noexcept {
    if (!views || num_views == 0U) return;
    for (uint32_t i = 0; i < num_views; ++i) {
        const uint32_t slot = start_slot + i;
        if (slot >= bound_vertex_buffers_.size()) break;
        const auto& v = views[i];
        uint32_t bindless_slot = 0;
        if (v.BufferLocation != 0ULL && v.SizeInBytes > 0U) {
            bindless_slot = RegisterRdna2Buffer(v.BufferLocation, nullptr, v.SizeInBytes);
            if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
                (void)display_engine_->RegisterGuestVmemBuffer(
                    v.BufferLocation,
                    reinterpret_cast<const void*>(v.BufferLocation),
                    v.SizeInBytes);
            }
        }
        bound_vertex_buffers_[slot] = BoundVertexBufferView{
            .buffer_location = v.BufferLocation,
            .size_in_bytes   = v.SizeInBytes,
            .stride_in_bytes = v.StrideInBytes,
            .bindless_slot   = bindless_slot
        };
        std::fprintf(stdout, "[GX12_VB] Bound VertexBuffer[%u] (VA=0x%012llX, Size=%u, Stride=%u, Slot=#%u).\n",
                     slot, static_cast<unsigned long long>(v.BufferLocation),
                     v.SizeInBytes, v.StrideInBytes, bindless_slot);
    }
}

void Gx12Context::IASetIndexBuffer(
    uint64_t guest_gpu_va,
    const void* data,
    size_t byte_size,
    bool is_32bit_index) noexcept {
    bound_index_va_       = guest_gpu_va;
    bound_index_data_     = data ? data : reinterpret_cast<const void*>(guest_gpu_va);
    bound_index_bytes_    = byte_size;
    bound_index_is_32bit_ = is_32bit_index;
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE &&
        bound_index_data_ && byte_size > 0U) {
        (void)display_engine_->RegisterGuestVmemBuffer(guest_gpu_va, bound_index_data_, byte_size);
    }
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
    if (!bound_index_data_ || bound_index_bytes_ == 0 ||
        index_count_per_instance == 0 || instance_count == 0) {
        return false;
    }
    if (!EnsureGraphicsSpirvBound()) {
        return false;
    }
    validated_graphics_draws_.fetch_add(1ULL, std::memory_order_relaxed);
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        if (bound_graphics_pso_.IsValid()) {
            std::vector<GuestBufferBinding> vbs;
            for (const auto& vb : bound_vertex_buffers_) {
                if (vb.buffer_location == 0ULL || vb.size_in_bytes == 0U) break;
                vbs.push_back(GuestBufferBinding{
                    .guest_va  = vb.buffer_location,
                    .host_data = reinterpret_cast<const void*>(vb.buffer_location),
                    .byte_size = vb.size_in_bytes,
                    .stride    = vb.stride_in_bytes
                });
            }
            GuestBufferBinding cbv0 = bound_gfx_cbv0_;
            if (cbv0.guest_va != 0ULL && !cbv0.host_data) {
                cbv0.host_data = reinterpret_cast<const void*>(cbv0.guest_va);
            }
            GuestTextureBinding srv_tex = bound_gfx_srv_tex_;
            if (srv_tex.guest_va != 0ULL && !srv_tex.pixel_data) {
                srv_tex.pixel_data = reinterpret_cast<const void*>(srv_tex.guest_va);
            }
            return display_engine_->ExecuteGuestGraphicsDrawIndexedSpirv(
                bound_graphics_pso_.vs.spirv_words,
                bound_graphics_pso_.vs.entry_point.c_str(),
                bound_graphics_pso_.ps.spirv_words,
                bound_graphics_pso_.ps.entry_point.c_str(),
                bound_index_data_,
                bound_index_bytes_,
                bound_index_is_32bit_,
                index_count_per_instance,
                instance_count,
                start_index_location,
                base_vertex_location,
                start_instance_location,
                graphics_sgpr_bank_,
                out_cache_hit,
                vbs,
                cbv0,
                srv_tex,
                bound_gfx_sampler_,
                GetBoundRtvVa(0U),
                GetBoundDsvVa());
        }
        if (!bound_vs_microcode_.empty() && !bound_ps_microcode_.empty()) {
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
        return false;
    }
    if (out_cache_hit) *out_cache_hit = false;
    return true;
}

void Gx12Context::RegisterCommittedResource(const CommittedResourceRecord& record) {
    if (record.guest_va == 0ULL) return;
    {
        std::scoped_lock lock(resource_state_mutex_);
        committed_resources_[record.guest_va] = record;
    }
    if (record.dimension == D3D12_RESOURCE_DIMENSION_BUFFER && record.size_bytes > 0U &&
        display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        (void)display_engine_->RegisterGuestVmemBuffer(
            record.guest_va,
            reinterpret_cast<const void*>(record.guest_va),
            record.size_bytes);
    }
}

bool Gx12Context::TransitionResourceState(
    uint64_t guest_va,
    D3D12_RESOURCE_STATES before_state,
    D3D12_RESOURCE_STATES after_state) {
    (void)before_state;
    std::atomic_thread_fence(std::memory_order_seq_cst);
    resource_barrier_count_.fetch_add(1ULL, std::memory_order_relaxed);
    if (guest_va == 0ULL) return true;
    std::scoped_lock lock(resource_state_mutex_);
    if (auto it = committed_resources_.find(guest_va); it != committed_resources_.end()) {
        it->second.current_state = after_state;
        return true;
    }
    return false;
}

bool Gx12Context::TryGetCommittedResource(uint64_t guest_va, CommittedResourceRecord& out) const {
    std::scoped_lock lock(resource_state_mutex_);
    auto it = committed_resources_.find(guest_va);
    if (it == committed_resources_.end()) return false;
    out = it->second;
    return true;
}

void Gx12Context::RegisterRootSignature(uint64_t handle_id, uint64_t blob_hash, size_t blob_bytes) {
    if (handle_id == 0ULL) return;
    std::scoped_lock lock(resource_state_mutex_);
    root_signatures_[handle_id] = RootSignatureRecord{
        .handle_id  = handle_id,
        .blob_hash  = blob_hash,
        .blob_bytes = blob_bytes
    };
}

void Gx12Context::SetGraphicsRootSignature(uint64_t handle_id) noexcept {
    bound_graphics_root_sig_ = handle_id;
}

void Gx12Context::SetComputeRootSignature(uint64_t handle_id) noexcept {
    bound_compute_root_sig_ = handle_id;
}

void Gx12Context::RegisterDescriptorHeap(const DescriptorHeapRecord& heap) {
    if (heap.handle_id == 0ULL) return;
    std::scoped_lock lock(resource_state_mutex_);
    descriptor_heaps_[heap.handle_id] = heap;
}

uint32_t Gx12Context::CreateConstantBufferView(
    uint64_t dest_cpu_ptr,
    uint64_t buffer_gpu_va,
    uint32_t size_bytes) {
    const uint32_t slot = (buffer_gpu_va != 0ULL && size_bytes > 0U)
                        ? RegisterRdna2Buffer(buffer_gpu_va, nullptr, size_bytes)
                        : next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    if (buffer_gpu_va != 0ULL && size_bytes > 0U &&
        display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        (void)display_engine_->RegisterGuestVmemBuffer(
            buffer_gpu_va,
            reinterpret_cast<const void*>(buffer_gpu_va),
            size_bytes);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::CBV,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = buffer_gpu_va,
            .size_bytes    = size_bytes,
            .bindless_slot = slot,
            .format        = DXGI_FORMAT_UNKNOWN
        };
    }
    return slot;
}

uint32_t Gx12Context::CreateShaderResourceView(
    uint64_t dest_cpu_ptr,
    uint64_t resource_va,
    size_t size_bytes,
    bool is_texture2d,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format,
    uint32_t mip_levels) {
    uint32_t slot = 0;
    const uint32_t w = (width > 0U) ? width : 1U;
    const uint32_t h = (height > 0U) ? height : 1U;
    const uint32_t mips = (mip_levels > 0U) ? mip_levels : 1U;
    if (is_texture2d) {
        Rdna2TextureDescriptor t_desc{};
        t_desc.base_address_256b = static_cast<uint32_t>(resource_va >> 8);
        t_desc.word2 = ((w - 1U) & 0x3FFFU) | (((h - 1U) & 0x3FFFU) << 14);
        slot = RegisterRdna2Texture(t_desc, reinterpret_cast<const void*>(resource_va), size_bytes);
        if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE &&
            resource_va != 0ULL && size_bytes > 0U) {
            (void)display_engine_->RegisterGuestTexture2D(
                resource_va, w, h, mips, format,
                reinterpret_cast<const void*>(resource_va), size_bytes,
                false, false);
        }
    } else {
        slot = RegisterRdna2Buffer(resource_va, reinterpret_cast<const void*>(resource_va), size_bytes);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::SRV,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = resource_va,
            .size_bytes    = size_bytes,
            .bindless_slot = slot,
            .width         = w,
            .height        = h,
            .mip_levels    = static_cast<uint16_t>(mips),
            .is_texture2d  = is_texture2d,
            .format        = format,
            .sampler_desc  = {}
        };
    }
    return slot;
}

uint32_t Gx12Context::CreateUnorderedAccessView(
    uint64_t dest_cpu_ptr,
    uint64_t resource_va,
    size_t size_bytes,
    DXGI_FORMAT format) {
    const uint32_t slot = RegisterRdna2Buffer(resource_va, reinterpret_cast<const void*>(resource_va), size_bytes);
    if (resource_va != 0ULL && size_bytes > 0U &&
        display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        (void)display_engine_->RegisterGuestVmemBuffer(
            resource_va,
            reinterpret_cast<const void*>(resource_va),
            size_bytes);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::UAV,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = resource_va,
            .size_bytes    = size_bytes,
            .bindless_slot = slot,
            .format        = format
        };
    }
    return slot;
}

uint32_t Gx12Context::CreateRenderTargetView(
    uint64_t dest_cpu_ptr,
    uint64_t resource_va,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format) {
    const uint32_t slot = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    const uint32_t w = (width > 0U) ? width : 256U;
    const uint32_t h = (height > 0U) ? height : 256U;
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE && resource_va != 0ULL) {
        (void)display_engine_->RegisterGuestTexture2D(
            resource_va, w, h, 1U, format, nullptr, 0U, true, false);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::RTV,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = resource_va,
            .size_bytes    = static_cast<size_t>(w) * h * 4U,
            .bindless_slot = slot,
            .width         = w,
            .height        = h,
            .mip_levels    = 1U,
            .is_texture2d  = true,
            .format        = format,
            .sampler_desc  = {}
        };
    }
    std::fprintf(stdout, "[GX12_RTV] Created RenderTargetView (ResVA=0x%012llX, %ux%u, Fmt=%u) -> Slot #%u.\n",
                 static_cast<unsigned long long>(resource_va), w, h, static_cast<unsigned int>(format), slot);
    return slot;
}

uint32_t Gx12Context::CreateDepthStencilView(
    uint64_t dest_cpu_ptr,
    uint64_t resource_va,
    uint32_t width,
    uint32_t height,
    DXGI_FORMAT format) {
    const uint32_t slot = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    const uint32_t w = (width > 0U) ? width : 256U;
    const uint32_t h = (height > 0U) ? height : 256U;
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE && resource_va != 0ULL) {
        (void)display_engine_->RegisterGuestTexture2D(
            resource_va, w, h, 1U, format, nullptr, 0U, false, true);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::DSV,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = resource_va,
            .size_bytes    = static_cast<size_t>(w) * h * 4U,
            .bindless_slot = slot,
            .width         = w,
            .height        = h,
            .mip_levels    = 1U,
            .is_texture2d  = true,
            .format        = format,
            .sampler_desc  = {}
        };
    }
    std::fprintf(stdout, "[GX12_DSV] Created DepthStencilView (ResVA=0x%012llX, %ux%u, Fmt=%u) -> Slot #%u.\n",
                 static_cast<unsigned long long>(resource_va), w, h, static_cast<unsigned int>(format), slot);
    return slot;
}

uint32_t Gx12Context::CreateSampler(
    uint64_t dest_cpu_ptr,
    const D3D12_SAMPLER_DESC& desc) {
    const uint32_t slot = next_bindless_idx_.fetch_add(1, std::memory_order_relaxed);
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE && dest_cpu_ptr != 0ULL) {
        (void)display_engine_->RegisterGuestSampler(dest_cpu_ptr, desc);
    }
    if (dest_cpu_ptr != 0ULL) {
        std::scoped_lock lock(resource_state_mutex_);
        descriptor_views_[dest_cpu_ptr] = BoundDescriptorView{
            .kind          = BoundDescriptorKind::Sampler,
            .cpu_ptr       = dest_cpu_ptr,
            .resource_va   = dest_cpu_ptr,
            .size_bytes    = 0U,
            .bindless_slot = slot,
            .width         = 0U,
            .height        = 0U,
            .mip_levels    = 0U,
            .is_texture2d  = false,
            .format        = DXGI_FORMAT_UNKNOWN,
            .sampler_desc  = desc
        };
    }
    std::fprintf(stdout, "[GX12_SAMPLER] Created Sampler (Filter=%u, AddrU=%u, AddrV=%u) -> Slot #%u.\n",
                 desc.Filter, desc.AddressU, desc.AddressV, slot);
    return slot;
}

void Gx12Context::OMSetRenderTargets(
    uint32_t num_rtvs,
    const uint64_t* rtv_cpu_ptrs,
    uint64_t dsv_cpu_ptr) noexcept {
    bound_rtv_vas_.fill(0ULL);
    bound_rtv_count_ = 0U;
    if (rtv_cpu_ptrs && num_rtvs > 0U) {
        const uint32_t cnt = std::min<uint32_t>(num_rtvs, static_cast<uint32_t>(bound_rtv_vas_.size()));
        for (uint32_t i = 0; i < cnt; ++i) {
            BoundDescriptorView view{};
            if (rtv_cpu_ptrs[i] != 0ULL && TryGetDescriptorView(rtv_cpu_ptrs[i], view) &&
                view.kind == BoundDescriptorKind::RTV) {
                bound_rtv_vas_[i] = view.resource_va;
            }
        }
        bound_rtv_count_ = cnt;
    }
    bound_dsv_va_ = 0ULL;
    if (dsv_cpu_ptr != 0ULL) {
        BoundDescriptorView view{};
        if (TryGetDescriptorView(dsv_cpu_ptr, view) && view.kind == BoundDescriptorKind::DSV) {
            bound_dsv_va_ = view.resource_va;
        }
    }
    std::fprintf(stdout, "[GX12_OM] OMSetRenderTargets(NumRTVs=%u, RTV0_VA=0x%012llX, DSV_VA=0x%012llX).\n",
                 bound_rtv_count_,
                 static_cast<unsigned long long>(bound_rtv_vas_[0]),
                 static_cast<unsigned long long>(bound_dsv_va_));
}

void Gx12Context::ClearRenderTargetView(uint64_t rtv_cpu_ptr, const float color_rgba[4]) noexcept {
    clear_rtv_count_.fetch_add(1ULL, std::memory_order_relaxed);
    uint64_t rtv_va = bound_rtv_vas_[0];
    BoundDescriptorView view{};
    if (rtv_cpu_ptr != 0ULL && TryGetDescriptorView(rtv_cpu_ptr, view) &&
        view.kind == BoundDescriptorKind::RTV) {
        rtv_va = view.resource_va;
    }
    const float fallback[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    const float* col = color_rgba ? color_rgba : fallback;
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        (void)display_engine_->ClearRenderTarget(rtv_va, col);
    }
}

void Gx12Context::ClearDepthStencilView(
    uint64_t dsv_cpu_ptr,
    uint32_t clear_flags,
    float depth,
    uint8_t stencil) noexcept {
    (void)clear_flags;
    clear_dsv_count_.fetch_add(1ULL, std::memory_order_relaxed);
    uint64_t dsv_va = bound_dsv_va_;
    BoundDescriptorView view{};
    if (dsv_cpu_ptr != 0ULL && TryGetDescriptorView(dsv_cpu_ptr, view) &&
        view.kind == BoundDescriptorKind::DSV) {
        dsv_va = view.resource_va;
    }
    if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
        (void)display_engine_->ClearDepthTarget(dsv_va, depth, stencil);
    }
}

void Gx12Context::SetDescriptorHeaps(uint64_t srv_heap_id, uint64_t sampler_heap_id) noexcept {
    bound_srv_heap_id_     = srv_heap_id;
    bound_sampler_heap_id_ = sampler_heap_id;
}

void Gx12Context::SetGraphicsRootDescriptorTable(
    uint32_t root_parameter_index,
    uint64_t base_gpu_desc_ptr,
    uint32_t resolved_slot) noexcept {
    uint32_t slot = resolved_slot;
    BoundDescriptorView view{};
    if (base_gpu_desc_ptr != 0ULL && TryGetDescriptorView(base_gpu_desc_ptr, view)) {
        if (slot == 0U) {
            slot = view.bindless_slot;
        }
        if (view.kind == BoundDescriptorKind::CBV && view.resource_va != 0ULL) {
            bound_gfx_cbv0_ = GuestBufferBinding{
                .guest_va  = view.resource_va,
                .host_data = reinterpret_cast<const void*>(view.resource_va),
                .byte_size = view.size_bytes,
                .stride    = 0U
            };
        } else if (view.kind == BoundDescriptorKind::SRV && view.is_texture2d && view.resource_va != 0ULL) {
            bound_gfx_srv_tex_ = GuestTextureBinding{
                .guest_va      = view.resource_va,
                .pixel_data    = reinterpret_cast<const void*>(view.resource_va),
                .byte_size     = view.size_bytes,
                .width         = view.width,
                .height        = view.height,
                .mip_levels    = view.mip_levels,
                .format        = view.format,
                .bindless_slot = slot
            };
        } else if (view.kind == BoundDescriptorKind::Sampler) {
            bound_gfx_sampler_ = GuestSamplerBinding{
                .sampler_key   = view.cpu_ptr,
                .bindless_slot = slot,
                .desc          = view.sampler_desc
            };
        }
    }
    if (root_parameter_index < bound_gfx_descriptor_tables_.size()) {
        bound_gfx_descriptor_tables_[root_parameter_index] = slot;
    }
    if (slot != 0U) {
        SetGraphicsRoot32BitConstants(root_parameter_index, 1U, &slot, root_parameter_index);
    }
}

void Gx12Context::SetComputeRootDescriptorTable(
    uint32_t root_parameter_index,
    uint64_t base_gpu_desc_ptr,
    uint32_t resolved_slot) noexcept {
    uint32_t slot = resolved_slot;
    BoundDescriptorView view{};
    if (base_gpu_desc_ptr != 0ULL && TryGetDescriptorView(base_gpu_desc_ptr, view)) {
        if (slot == 0U) {
            slot = view.bindless_slot;
        }
        if (view.kind == BoundDescriptorKind::UAV && view.resource_va != 0ULL) {
            bound_cmp_uav0_ = GuestBufferBinding{
                .guest_va  = view.resource_va,
                .host_data = reinterpret_cast<const void*>(view.resource_va),
                .byte_size = view.size_bytes,
                .stride    = 0U
            };
        } else if (view.kind == BoundDescriptorKind::CBV && view.resource_va != 0ULL) {
            bound_cmp_cbv0_ = GuestBufferBinding{
                .guest_va  = view.resource_va,
                .host_data = reinterpret_cast<const void*>(view.resource_va),
                .byte_size = view.size_bytes,
                .stride    = 0U
            };
        } else if (view.kind == BoundDescriptorKind::SRV && view.is_texture2d && view.resource_va != 0ULL) {
            bound_cmp_srv_tex_ = GuestTextureBinding{
                .guest_va      = view.resource_va,
                .pixel_data    = reinterpret_cast<const void*>(view.resource_va),
                .byte_size     = view.size_bytes,
                .width         = view.width,
                .height        = view.height,
                .mip_levels    = view.mip_levels,
                .format        = view.format,
                .bindless_slot = slot
            };
        } else if (view.kind == BoundDescriptorKind::SRV && view.resource_va != 0ULL) {
            bound_cmp_srv0_ = GuestBufferBinding{
                .guest_va  = view.resource_va,
                .host_data = reinterpret_cast<const void*>(view.resource_va),
                .byte_size = view.size_bytes,
                .stride    = 0U
            };
        } else if (view.kind == BoundDescriptorKind::Sampler) {
            bound_cmp_sampler_ = GuestSamplerBinding{
                .sampler_key   = view.cpu_ptr,
                .bindless_slot = slot,
                .desc          = view.sampler_desc
            };
        }
    }
    if (root_parameter_index < bound_cmp_descriptor_tables_.size()) {
        bound_cmp_descriptor_tables_[root_parameter_index] = slot;
    }
    if (slot != 0U) {
        SetComputeRoot32BitConstants(root_parameter_index, 1U, &slot, root_parameter_index);
    }
}

void Gx12Context::SetGraphicsConstantBuffer(uint64_t guest_va, const void* data, size_t size_bytes) noexcept {
    bound_gfx_cbv0_ = GuestBufferBinding{
        .guest_va  = guest_va,
        .host_data = data ? data : reinterpret_cast<const void*>(guest_va),
        .byte_size = size_bytes,
        .stride    = 0U
    };
}

void Gx12Context::SetComputeConstantBuffer(uint64_t guest_va, const void* data, size_t size_bytes) noexcept {
    bound_cmp_cbv0_ = GuestBufferBinding{
        .guest_va  = guest_va,
        .host_data = data ? data : reinterpret_cast<const void*>(guest_va),
        .byte_size = size_bytes,
        .stride    = 0U
    };
}

void Gx12Context::SetComputeUnorderedAccessBuffer(uint64_t guest_va, void* data, size_t size_bytes) noexcept {
    bound_cmp_uav0_ = GuestBufferBinding{
        .guest_va  = guest_va,
        .host_data = data ? data : reinterpret_cast<const void*>(guest_va),
        .byte_size = size_bytes,
        .stride    = 0U
    };
}

PsoCacheManager& Gx12Context::GetOrCreatePsoCache() {
    std::scoped_lock lock(resource_state_mutex_);
    if (!pso_cache_) {
        pso_cache_ = std::make_unique<PsoCacheManager>(this);
    }
    return *pso_cache_;
}

bool Gx12Context::TryGetDescriptorView(uint64_t cpu_or_gpu_ptr, BoundDescriptorView& out) const {
    std::scoped_lock lock(resource_state_mutex_);
    auto it = descriptor_views_.find(cpu_or_gpu_ptr);
    if (it == descriptor_views_.end()) return false;
    out = it->second;
    return true;
}

uint32_t Gx12Context::GetBoundGraphicsDescriptorSlot(uint32_t root_parameter_index) const noexcept {
    if (root_parameter_index >= bound_gfx_descriptor_tables_.size()) return 0U;
    return bound_gfx_descriptor_tables_[root_parameter_index];
}

uint32_t Gx12Context::GetBoundComputeDescriptorSlot(uint32_t root_parameter_index) const noexcept {
    if (root_parameter_index >= bound_cmp_descriptor_tables_.size()) return 0U;
    return bound_cmp_descriptor_tables_[root_parameter_index];
}

BoundVertexBufferView Gx12Context::GetBoundVertexBuffer(uint32_t slot) const noexcept {
    if (slot >= bound_vertex_buffers_.size()) return BoundVertexBufferView{};
    return bound_vertex_buffers_[slot];
}


namespace {
std::vector<uint32_t> ReadGuestRdna2Microcode(uint64_t guest_va) {
    std::vector<uint32_t> words;
    if (guest_va == 0) return words;
    const auto* ptr = reinterpret_cast<const uint32_t*>(guest_va);
    for (size_t i = 0; i < 1024; ++i) {
        const uint32_t w = ptr[i];
        words.push_back(w);
        if (w == 0xBF810000U || w == 0xBF8C0000U || w == 0xBF8C000CU) {
            break;
        }
    }
    return words;
}
} // namespace

bool Gx12Context::BindComputeShaderSpirv(
    std::span<const uint32_t> cs_spirv_words,
    std::string_view entry_point) {
    std::string parsed_entry;
    if (!ValidateSpirvStageBinary(cs_spirv_words, SpirvShaderStage::Compute, &parsed_entry)) {
        return false;
    }
    if (!entry_point.empty() && parsed_entry != entry_point) {
        return false;
    }
    bound_compute_pso_.cs.stage       = SpirvShaderStage::Compute;
    bound_compute_pso_.cs.spirv_words.assign(cs_spirv_words.begin(), cs_spirv_words.end());
    bound_compute_pso_.cs.entry_point = parsed_entry;
    bound_compute_pso_.cs.hash        = HashWordsFnv1a(cs_spirv_words);
    bound_compute_pso_.pipeline_hash  = bound_compute_pso_.cs.hash;
    compute_spirv_bound_              = true;
    cs_microcode_dirty_               = false;
    return true;
}

bool Gx12Context::BindGraphicsShadersSpirv(
    std::span<const uint32_t> vs_spirv_words,
    std::span<const uint32_t> ps_spirv_words,
    std::string_view vs_entry,
    std::string_view ps_entry) {
    std::string parsed_vs;
    std::string parsed_ps;
    if (!ValidateSpirvStageBinary(vs_spirv_words, SpirvShaderStage::Vertex, &parsed_vs) ||
        !ValidateSpirvStageBinary(ps_spirv_words, SpirvShaderStage::Pixel, &parsed_ps)) {
        return false;
    }
    if ((!vs_entry.empty() && parsed_vs != vs_entry) ||
        (!ps_entry.empty() && parsed_ps != ps_entry)) {
        return false;
    }
    bound_graphics_pso_.vs.stage       = SpirvShaderStage::Vertex;
    bound_graphics_pso_.vs.spirv_words.assign(vs_spirv_words.begin(), vs_spirv_words.end());
    bound_graphics_pso_.vs.entry_point = parsed_vs;
    bound_graphics_pso_.vs.hash        = HashWordsFnv1a(vs_spirv_words);

    bound_graphics_pso_.ps.stage       = SpirvShaderStage::Pixel;
    bound_graphics_pso_.ps.spirv_words.assign(ps_spirv_words.begin(), ps_spirv_words.end());
    bound_graphics_pso_.ps.entry_point = parsed_ps;
    bound_graphics_pso_.ps.hash        = HashWordsFnv1a(ps_spirv_words);

    bound_graphics_pso_.pipeline_hash  =
        bound_graphics_pso_.vs.hash ^ (bound_graphics_pso_.ps.hash * 0x9E3779B97F4A7C15ULL);
    vs_spirv_bound_     = true;
    ps_spirv_bound_     = true;
    vs_microcode_dirty_ = false;
    ps_microcode_dirty_ = false;
    return true;
}

bool Gx12Context::BindComputePipelineState(const Gx12ComputePipelineState& pso) {
    if (!pso.IsValid()) return false;
    bound_compute_pso_  = pso;
    compute_spirv_bound_ = true;
    cs_microcode_dirty_  = false;
    return true;
}

bool Gx12Context::BindGraphicsPipelineState(const Gx12GraphicsPipelineState& pso) {
    if (!pso.IsValid()) return false;
    bound_graphics_pso_ = pso;
    vs_spirv_bound_     = true;
    ps_spirv_bound_     = true;
    vs_microcode_dirty_ = false;
    ps_microcode_dirty_ = false;
    return true;
}

bool Gx12Context::SetPipelineState(ID3D12PipelineState* pso) {
    auto* gx_pso = dynamic_cast<Gx12PipelineStateObject*>(pso);
    if (!gx_pso) return false;
    if (gx_pso->IsCompute()) {
        return BindComputePipelineState(gx_pso->ComputePso());
    }
    return BindGraphicsPipelineState(gx_pso->GraphicsPso());
}

bool Gx12Context::LiftMicrocodeToSpirv(
    std::span<const uint32_t> microcode,
    SpirvShaderStage stage,
    BoundSpirvShader& out_shader) {
    if (microcode.empty()) return false;

    const uint64_t key = HashWordsFnv1a(microcode) ^ (static_cast<uint64_t>(stage) * 0x9E3779B97F4A7C15ULL);
    if (auto it = lifted_spirv_cache_.find(key); it != lifted_spirv_cache_.end()) {
        out_shader = it->second;
        return true;
    }

    if (!spirv_compiler_) {
        spirv_compiler_ = std::make_unique<shader_lifter::DxilSpirvCompiler>();
    }
    if (!spirv_compiler_->IsAvailable()) {
        return false;
    }

    shader_lifter::Xs2CfgParser cfg_parser;
    auto blocks = cfg_parser.BuildControlFlowGraph(
        reinterpret_cast<const uint8_t*>(microcode.data()), microcode.size_bytes());
    if (blocks.empty()) {
        return false;
    }

    shader_lifter::Xs2DivergenceEmulator lifter;
    std::string hlsl;
    const wchar_t* entry_w = L"";
    const wchar_t* profile_w = L"";
    if (stage == SpirvShaderStage::Compute) {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(
            lifter.EmulateDivergence(blocks));
        entry_w = L"ScarlettWave64ComputeMain";
        profile_w = L"cs_6_6";
    } else if (stage == SpirvShaderStage::Vertex) {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(
            lifter.LiftVertexShader(blocks));
        entry_w = L"ScarlettVertexMain";
        profile_w = L"vs_6_6";
    } else {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(
            lifter.LiftPixelShader(blocks));
        entry_w = L"ScarlettPixelMain";
        profile_w = L"ps_6_6";
    }

    auto spv = spirv_compiler_->CompileHlslToSpirv(hlsl, entry_w, profile_w);
    if (!spv.success) {
        std::fprintf(stderr, "[GX12_SPIRV] Compilation failed (%s): %s\n",
                     (stage == SpirvShaderStage::Compute) ? "cs_6_6" :
                     (stage == SpirvShaderStage::Vertex) ? "vs_6_6" : "ps_6_6",
                     spv.diagnostics.c_str());
        return false;
    }

    std::string parsed_entry;
    if (!ValidateSpirvStageBinary(spv.spirv_words, stage, &parsed_entry)) {
        return false;
    }

    out_shader.stage       = stage;
    out_shader.spirv_words = std::move(spv.spirv_words);
    out_shader.entry_point = std::move(parsed_entry);
    out_shader.hash        = key;
    lifted_spirv_cache_.emplace(key, out_shader);
    return true;
}

bool Gx12Context::EnsureComputeSpirvBound() {
    if (!spirv_compiler_) {
        spirv_compiler_ = std::make_unique<shader_lifter::DxilSpirvCompiler>();
    }

    if (cs_microcode_dirty_) {
        const auto& ucode = !bound_cs_microcode_.empty() ? bound_cs_microcode_ : bound_compute_microcode_;
        if (ucode.empty()) return false;

        if (spirv_compiler_->IsAvailable()) {
            if (!LiftMicrocodeToSpirv(ucode, SpirvShaderStage::Compute, bound_compute_pso_.cs)) {
                return false;
            }
            bound_compute_pso_.pipeline_hash = bound_compute_pso_.cs.hash;
            compute_spirv_bound_ = true;
            cs_microcode_dirty_  = false;
        } else {
            // Headless ICD-less and DXC-less fallback: validate RDNA2 microcode presence
            return true;
        }
    }

    if (compute_spirv_bound_) {
        return bound_compute_pso_.IsValid();
    }

    const auto& ucode = !bound_cs_microcode_.empty() ? bound_cs_microcode_ : bound_compute_microcode_;
    if (ucode.empty()) {
        return false;
    }
    if (spirv_compiler_->IsAvailable()) {
        if (!LiftMicrocodeToSpirv(ucode, SpirvShaderStage::Compute, bound_compute_pso_.cs)) {
            return false;
        }
        bound_compute_pso_.pipeline_hash = bound_compute_pso_.cs.hash;
        compute_spirv_bound_ = true;
        return bound_compute_pso_.IsValid();
    }
    return true;
}

bool Gx12Context::EnsureGraphicsSpirvBound() {
    if (!spirv_compiler_) {
        spirv_compiler_ = std::make_unique<shader_lifter::DxilSpirvCompiler>();
    }

    if (vs_microcode_dirty_) {
        if (bound_vs_microcode_.empty()) return false;
        if (spirv_compiler_->IsAvailable()) {
            if (!LiftMicrocodeToSpirv(bound_vs_microcode_, SpirvShaderStage::Vertex, bound_graphics_pso_.vs)) {
                return false;
            }
            vs_spirv_bound_     = true;
            vs_microcode_dirty_ = false;
        }
    }

    if (ps_microcode_dirty_) {
        if (bound_ps_microcode_.empty()) return false;
        if (spirv_compiler_->IsAvailable()) {
            if (!LiftMicrocodeToSpirv(bound_ps_microcode_, SpirvShaderStage::Pixel, bound_graphics_pso_.ps)) {
                return false;
            }
            ps_spirv_bound_     = true;
            ps_microcode_dirty_ = false;
        }
    }

    if (vs_spirv_bound_ && ps_spirv_bound_) {
        bound_graphics_pso_.pipeline_hash =
            bound_graphics_pso_.vs.hash ^ (bound_graphics_pso_.ps.hash * 0x9E3779B97F4A7C15ULL);
        return bound_graphics_pso_.IsValid();
    }

    if (bound_vs_microcode_.empty() || bound_ps_microcode_.empty()) {
        return false;
    }

    if (spirv_compiler_->IsAvailable()) {
        if (!vs_spirv_bound_) {
            if (!LiftMicrocodeToSpirv(bound_vs_microcode_, SpirvShaderStage::Vertex, bound_graphics_pso_.vs)) {
                return false;
            }
            vs_spirv_bound_ = true;
        }
        if (!ps_spirv_bound_) {
            if (!LiftMicrocodeToSpirv(bound_ps_microcode_, SpirvShaderStage::Pixel, bound_graphics_pso_.ps)) {
                return false;
            }
            ps_spirv_bound_ = true;
        }
        bound_graphics_pso_.pipeline_hash =
            bound_graphics_pso_.vs.hash ^ (bound_graphics_pso_.ps.hash * 0x9E3779B97F4A7C15ULL);
        return bound_graphics_pso_.IsValid();
    }

    // Headless ICD-less and DXC-less fallback: both VS & PS microcode are bound
    return true;
}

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
                        ps_microcode_dirty_ = !bound_ps_microcode_.empty();
                        ps_spirv_bound_     = false;
                    } else if (reg >= 0x2C0CU && reg <= 0x2C2BU) { // SPI_SHADER_USER_DATA_PS_0..31
                        SetGraphicsRoot32BitConstants(0, 1, &val, reg - 0x2C0CU);
                    } else if (reg == 0x2C48U) { // SPI_SHADER_PGM_LO_VS
                        pm4_vs_pgm_va_ = (pm4_vs_pgm_va_ & 0xFFFFFFFF00000000ULL) | (static_cast<uint64_t>(val) << 8);
                    } else if (reg == 0x2C49U) { // SPI_SHADER_PGM_HI_VS
                        pm4_vs_pgm_va_ = (pm4_vs_pgm_va_ & 0x000000FFFFFFFFFFULL) | (static_cast<uint64_t>(val) << 40);
                        bound_vs_microcode_ = ReadGuestRdna2Microcode(pm4_vs_pgm_va_);
                        vs_microcode_dirty_ = !bound_vs_microcode_.empty();
                        vs_spirv_bound_     = false;
                    } else if (reg >= 0x2C4CU && reg <= 0x2C5BU) { // SPI_SHADER_USER_DATA_VS_0..15
                        SetGraphicsRoot32BitConstants(0, 1, &val, reg - 0x2C4CU);
                    } else if (reg == 0x2E00U) { // SPI_SHADER_PGM_LO_CS
                        pm4_cs_pgm_va_ = (pm4_cs_pgm_va_ & 0xFFFFFFFF00000000ULL) | (static_cast<uint64_t>(val) << 8);
                    } else if (reg == 0x2E01U) { // SPI_SHADER_PGM_HI_CS
                        pm4_cs_pgm_va_ = (pm4_cs_pgm_va_ & 0x000000FFFFFFFFFFULL) | (static_cast<uint64_t>(val) << 40);
                        bound_cs_microcode_ = ReadGuestRdna2Microcode(pm4_cs_pgm_va_);
                        bound_compute_microcode_ = bound_cs_microcode_;
                        cs_microcode_dirty_      = !bound_cs_microcode_.empty();
                        compute_spirv_bound_     = false;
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
                if (!EnsureGraphicsSpirvBound()) {
                    std::fprintf(stderr, "[GX12_PM4] IT_DRAW_INDEX_2 rejected: missing or invalid VS/PS SPIR-V shader stages.\n");
                    return false;
                }
                validated_graphics_draws_.fetch_add(1ULL, std::memory_order_relaxed);
                if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
                    if (bound_graphics_pso_.IsValid()) {
                        std::vector<GuestBufferBinding> vbs;
                        for (const auto& vb : bound_vertex_buffers_) {
                            if (vb.buffer_location == 0ULL || vb.size_in_bytes == 0U) break;
                            vbs.push_back(GuestBufferBinding{
                                .guest_va  = vb.buffer_location,
                                .host_data = reinterpret_cast<const void*>(vb.buffer_location),
                                .byte_size = vb.size_in_bytes,
                                .stride    = vb.stride_in_bytes
                            });
                        }
                        GuestBufferBinding cbv0 = bound_gfx_cbv0_;
                        if (cbv0.guest_va != 0ULL && !cbv0.host_data) {
                            cbv0.host_data = reinterpret_cast<const void*>(cbv0.guest_va);
                        }
                        GuestTextureBinding srv_tex = bound_gfx_srv_tex_;
                        if (srv_tex.guest_va != 0ULL && !srv_tex.pixel_data) {
                            srv_tex.pixel_data = reinterpret_cast<const void*>(srv_tex.guest_va);
                        }
                        if (!display_engine_->ExecuteGuestGraphicsDrawIndexedSpirv(
                                bound_graphics_pso_.vs.spirv_words,
                                bound_graphics_pso_.vs.entry_point.c_str(),
                                bound_graphics_pso_.ps.spirv_words,
                                bound_graphics_pso_.ps.entry_point.c_str(),
                                bound_index_data_,
                                bound_index_bytes_,
                                bound_index_is_32bit_,
                                index_count, 1, 0, 0, 0,
                                graphics_sgpr_bank_,
                                nullptr,
                                vbs,
                                cbv0,
                                srv_tex,
                                bound_gfx_sampler_,
                                GetBoundRtvVa(0U),
                                GetBoundDsvVa())) {
                            return false;
                        }
                    } else if (!DrawIndexedInstanced(index_count, 1, 0, 0, 0)) {
                        return false;
                    }
                }
                break;
            }
            case 0x2DU: { // IT_DRAW_INDEX_AUTO (vertex_count, draw_initiator)
                if (body_words < 2U) return false;
                const uint32_t vertex_count = payload[0];
                std::fprintf(stdout, "[GX12_PM4] IT_DRAW_INDEX_AUTO -> VertexCount=%u.\n", vertex_count);
                if (vertex_count == 0U) return false;
                if (!EnsureGraphicsSpirvBound()) {
                    std::fprintf(stderr, "[GX12_PM4] IT_DRAW_INDEX_AUTO rejected: missing or invalid VS/PS SPIR-V shader stages.\n");
                    return false;
                }
                validated_graphics_draws_.fetch_add(1ULL, std::memory_order_relaxed);
                if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
                    if (!DrawInstanced(vertex_count, 1, 0, 0)) return false;
                }
                break;
            }
            case 0x15U: { // IT_DISPATCH_DIRECT (dim_x, dim_y, dim_z, dispatch_initiator)
                if (body_words < 4U) return false;
                const uint32_t dim_x = payload[0];
                const uint32_t dim_y = payload[1];
                const uint32_t dim_z = payload[2];
                if (dim_x == 0U || dim_y == 0U || dim_z == 0U) return false;
                std::fprintf(stdout, "[GX12_PM4] IT_DISPATCH_DIRECT -> ThreadGroups=(%u, %u, %u).\n", dim_x, dim_y, dim_z);
                if (!EnsureComputeSpirvBound()) {
                    std::fprintf(stderr, "[GX12_PM4] IT_DISPATCH_DIRECT rejected: missing or invalid CS SPIR-V shader stage.\n");
                    return false;
                }
                validated_compute_dispatches_.fetch_add(1ULL, std::memory_order_relaxed);
                if (display_engine_ && display_engine_->Device() != VK_NULL_HANDLE) {
                    std::vector<uint32_t> pm4_cs_vgprs(16, 0);
                    if (bound_compute_pso_.IsValid()) {
                        GuestBufferBinding uav0 = bound_cmp_uav0_;
                        GuestBufferBinding cbv0 = bound_cmp_cbv0_;
                        GuestBufferBinding srv0 = bound_cmp_srv0_;
                        GuestTextureBinding srv_tex = bound_cmp_srv_tex_;
                        if (uav0.guest_va != 0ULL && !uav0.host_data) uav0.host_data = reinterpret_cast<const void*>(uav0.guest_va);
                        if (cbv0.guest_va != 0ULL && !cbv0.host_data) cbv0.host_data = reinterpret_cast<const void*>(cbv0.guest_va);
                        if (srv0.guest_va != 0ULL && !srv0.host_data) srv0.host_data = reinterpret_cast<const void*>(srv0.guest_va);
                        if (srv_tex.guest_va != 0ULL && !srv_tex.pixel_data) srv_tex.pixel_data = reinterpret_cast<const void*>(srv_tex.guest_va);
                        if (!display_engine_->ExecuteGuestComputeDispatchSpirv(
                                bound_compute_pso_.cs.spirv_words,
                                bound_compute_pso_.cs.entry_point.c_str(),
                                dim_x, dim_y, dim_z,
                                compute_sgpr_bank_,
                                pm4_cs_vgprs,
                                nullptr,
                                uav0,
                                cbv0,
                                srv0,
                                srv_tex,
                                bound_cmp_sampler_)) {
                            return false;
                        }
                    } else if (!DispatchCompute(dim_x, dim_y, dim_z, pm4_cs_vgprs)) {
                        return false;
                    }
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
    if (display_engine_) {
        (void)display_engine_->PresentX(0, nullptr, nullptr);
    }
    std::fprintf(stdout, "[GX12_PRESENT] Frame=%u PresentCount=%llu SyncInterval=%u PacingWaits=%llu\n", next_idx, static_cast<unsigned long long>(count), clamped_interval, static_cast<unsigned long long>(frame_pacing_waits_.load(std::memory_order_acquire)));
    return true;
}
} // namespace scarlett::gx12
