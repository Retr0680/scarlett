#include <atomic>
#pragma once
#include "scarlett/gx12/vram_budget.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>
#include <cstdint>
#include <array>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>
#include <span>

namespace scarlett::shader_lifter {
class DxilSpirvCompiler;
}

namespace scarlett::gx12 {

class ScarlettDisplayEngine;
class PsoCacheManager;

struct GuestBufferBinding {
    uint64_t    guest_va  = 0;
    const void* host_data = nullptr;
    size_t      byte_size = 0;
    uint32_t    stride    = 0;
};

struct GuestTextureBinding {
    uint64_t    guest_va      = 0;
    const void* pixel_data    = nullptr;
    size_t      byte_size     = 0;
    uint32_t    width         = 0;
    uint32_t    height        = 0;
    uint32_t    mip_levels    = 1;
    DXGI_FORMAT format        = DXGI_FORMAT_R8G8B8A8_UNORM;
    uint32_t    bindless_slot = 0;
};

struct GuestSamplerBinding {
    uint64_t           sampler_key   = 0;
    uint32_t           bindless_slot = 0;
    D3D12_SAMPLER_DESC desc{};
};

enum class SpirvShaderStage : uint8_t {
    Compute = 0,
    Vertex  = 1,
    Pixel   = 2
};

struct BoundSpirvShader {
    SpirvShaderStage      stage = SpirvShaderStage::Compute;
    std::vector<uint32_t> spirv_words;
    std::string           entry_point;
    uint64_t              hash = 0;

    [[nodiscard]] bool IsValid() const noexcept;
};

struct Gx12ComputePipelineState {
    uint64_t         pipeline_hash = 0;
    BoundSpirvShader cs;

    [[nodiscard]] bool IsValid() const noexcept;
};

struct Gx12GraphicsPipelineState {
    uint64_t         pipeline_hash = 0;
    BoundSpirvShader vs;
    BoundSpirvShader ps;
    uint32_t         num_render_targets = 1;
    DXGI_FORMAT      rtv_formats[8]{};
    DXGI_FORMAT      dsv_format = DXGI_FORMAT_UNKNOWN;

    [[nodiscard]] bool IsValid() const noexcept;
};

// Validates SPIR-V magic (0x07230203) and OpEntryPoint ExecutionModel for the target stage.
[[nodiscard]] bool ValidateSpirvStageBinary(
    std::span<const uint32_t> spirv_words,
    SpirvShaderStage expected_stage,
    std::string* out_entry_point = nullptr);

class Gx12PipelineStateObject final : public detail::LinuxComStubBase<ID3D12PipelineState> {
public:
    explicit Gx12PipelineStateObject(Gx12ComputePipelineState compute_pso) noexcept
        : is_compute_(true), compute_pso_(std::move(compute_pso)) {}
    explicit Gx12PipelineStateObject(Gx12GraphicsPipelineState graphics_pso) noexcept
        : is_compute_(false), graphics_pso_(std::move(graphics_pso)) {}

    [[nodiscard]] bool IsCompute() const noexcept { return is_compute_; }
    [[nodiscard]] const Gx12ComputePipelineState& ComputePso() const noexcept { return compute_pso_; }
    [[nodiscard]] const Gx12GraphicsPipelineState& GraphicsPso() const noexcept { return graphics_pso_; }

private:
    bool                       is_compute_ = false;
    Gx12ComputePipelineState   compute_pso_{};
    Gx12GraphicsPipelineState  graphics_pso_{};
};

struct CommittedResourceRecord {
    uint64_t                 guest_va      = 0;
    size_t                   size_bytes    = 0;
    D3D12_RESOURCE_DIMENSION dimension     = D3D12_RESOURCE_DIMENSION_BUFFER;
    uint32_t                 width         = 0;
    uint32_t                 height        = 1;
    uint16_t                 mip_levels    = 1;
    DXGI_FORMAT              format        = DXGI_FORMAT_UNKNOWN;
    D3D12_RESOURCE_STATES    current_state = D3D12_RESOURCE_STATE_COMMON;
    uint32_t                 bindless_slot = 0;
};

struct RootSignatureRecord {
    uint64_t handle_id  = 0;
    uint64_t blob_hash  = 0;
    size_t   blob_bytes = 0;
};

struct DescriptorHeapRecord {
    uint64_t                   handle_id       = 0;
    D3D12_DESCRIPTOR_HEAP_TYPE type            = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    uint32_t                   num_descriptors = 0;
    uint64_t                   cpu_start       = 0;
    uint64_t                   gpu_start       = 0;
    uint32_t                   increment_size  = 32;
};

enum class BoundDescriptorKind : uint8_t {
    Unknown = 0,
    CBV     = 1,
    SRV     = 2,
    UAV     = 3,
    Sampler = 4,
    RTV     = 5,
    DSV     = 6
};

struct BoundDescriptorView {
    BoundDescriptorKind kind          = BoundDescriptorKind::Unknown;
    uint64_t            cpu_ptr       = 0;
    uint64_t            resource_va   = 0;
    size_t              size_bytes    = 0;
    uint32_t            bindless_slot = 0;
    uint32_t            width         = 1;
    uint32_t            height        = 1;
    uint16_t            mip_levels    = 1;
    bool                is_texture2d  = false;
    DXGI_FORMAT         format        = DXGI_FORMAT_UNKNOWN;
    D3D12_SAMPLER_DESC  sampler_desc{};
};

struct BoundVertexBufferView {
    uint64_t buffer_location = 0;
    uint32_t size_in_bytes   = 0;
    uint32_t stride_in_bytes = 0;
    uint32_t bindless_slot   = 0;
};

using Microsoft::WRL::ComPtr;

// Clean-room layout of D3D12XBOX_CREATE_DEVICE_PARAMETERS (derived from symbol/ABI analysis)
struct D3D12XBOX_CREATE_DEVICE_PARAMETERS {
    uint32_t Version;                       // +0x00 (Typically 7..12 on GDK)
    uint32_t ProcessDebugFlags;             // +0x04
    uint32_t GraphicsCommandQueueRingSizeBytes; // +0x08
    uint32_t GraphicsScratchMemorySizeBytes;// +0x0C
    uint32_t ComputeScratchMemorySizeBytes; // +0x10
    void*    pGraphicsPreallocatedMemory;   // +0x18
    void*    pComputePreallocatedMemory;    // +0x20
    uint32_t AmplifyShaderRingSizeBytes;    // +0x28
    uint32_t Flags;                         // +0x2C
};
static_assert(sizeof(D3D12XBOX_CREATE_DEVICE_PARAMETERS) == 0x30,
              "D3D12XBOX_CREATE_DEVICE_PARAMETERS ABI layout mismatch");

// Clean-room RDNA2 64-byte Image Resource Descriptor (SQ_IMG_RSRC_WORD0..7 + Xbox Software Metadata)
struct Rdna2TextureDescriptor {
    uint64_t base_address_256b : 40; // [39:0]  256-byte aligned physical/virtual address
    uint64_t min_lod_hi        : 8;  // [47:40]
    uint64_t data_format       : 6;  // [53:48] IMG_FMT
    uint64_t num_format        : 4;  // [57:54] NUM_FMT
    uint64_t meta_pipe_aligned : 1;  // [58]
    uint64_t compression_en    : 1;  // [59] DCC enabled
    uint64_t                   : 4;  // [63:60]
    uint32_t word2;                  // Width / Height bitfields
    uint32_t word3;                  // Swizzle (DST_SEL_X/Y/Z/W), BaseLevel, LastLevel, SwizzleMode
    uint32_t word4;                  // Depth / Pitch / Array slices
    uint32_t word5;
    uint64_t meta_data_address;      // DCC / HTILE GPU VA
    uint64_t xbox_ext_qword[4];      // Extra 32 bytes in 64-byte extended descriptor mode
};
static_assert(sizeof(Rdna2TextureDescriptor) == 64, "Rdna2TextureDescriptor must be 64 bytes");

// O(1) radix/flat page table mapping Guest Unified VA -> Host D3D12 Resource + GPU VA
struct GpuPageMapping {
    ID3D12Heap*                host_heap   = nullptr;
    ID3D12Resource*            placed_buf  = nullptr;
    D3D12_GPU_VIRTUAL_ADDRESS  host_gpu_va = 0;
    uintptr_t                  guest_base  = 0;
};

class Gx12Context {
  public:
    bool PresentFrame(uint32_t sync_interval = 1U);
    uint64_t GetPresentCount() const noexcept { return present_count_.load(std::memory_order_acquire); }
    uint64_t GetFramePacingWaits() const noexcept { return frame_pacing_waits_.load(std::memory_order_acquire); }
    uint32_t GetCurrentFrameIndex() const noexcept { return current_frame_index_.load(std::memory_order_acquire); }
    uint32_t GetLastSyncInterval() const noexcept { return last_sync_interval_.load(std::memory_order_acquire); }
  private:
    std::atomic<uint64_t> present_count_{0ULL};
    std::atomic<uint64_t> frame_pacing_waits_{0ULL};
    std::atomic<uint32_t> current_frame_index_{0U};
    std::atomic<uint32_t> last_sync_interval_{1U};
    int64_t last_present_ns_{0};
public:
    static constexpr size_t kArenaPages64K = (64ULL * 1024 * 1024 * 1024) / (64ULL * 1024); // 1,048,576 entries

    Gx12Context();
    ~Gx12Context();

    HRESULT Initialize(uintptr_t vmem_arena_base, const D3D12XBOX_CREATE_DEVICE_PARAMETERS* params);

    // Imports a 64KB-aligned MEM_GRAPHICS region into D3D12 via OpenExistingHeapFromAddress
    HRESULT RegisterGraphicsMemoryRange(void* guest_cpu_va, size_t size_bytes);

    // Translates a Guest CPU/GPU unified address into a Host D3D12_GPU_VIRTUAL_ADDRESS in O(1)
    [[nodiscard]] D3D12_GPU_VIRTUAL_ADDRESS TranslateGpuVa(uint64_t guest_va) const noexcept {
        if (guest_va < vmem_arena_base_) return guest_va;
        const size_t page_idx = (guest_va - vmem_arena_base_) >> 16; // Divide by 64 KB
        if (page_idx >= kArenaPages64K) return guest_va;

        const auto& entry = page_table_[page_idx];
        if (!entry.host_gpu_va) return guest_va;
        return entry.host_gpu_va + (guest_va - entry.guest_base);
    }

    // Allocates a slot in the global 1M SM 6.6 Bindless Resource Heap and returns the heap index
    uint32_t AllocateBindlessSrvSlot(D3D12_CPU_DESCRIPTOR_HANDLE* out_cpu_handle);

    // Parses an RDNA2 V# Buffer Descriptor (guest GPU VA + stride/records) and binds a ByteAddressBuffer in ResourceDescriptorHeap
    [[nodiscard]] uint32_t RegisterRdna2Buffer(
        uint64_t guest_gpu_va,
        const void* data,
        size_t byte_size);

    // Parses an RDNA2 T# Image Descriptor, allocates a bindless SRV slot, and uploads guest texels to Vulkan 1.3 ResourceDescriptorHeap
    [[nodiscard]] uint32_t RegisterRdna2Texture(
        const Rdna2TextureDescriptor& t_desc,
        const void* override_pixel_data = nullptr,
        size_t override_byte_size = 0);

    void AttachDisplayEngine(ScarlettDisplayEngine* display_engine) noexcept {
        display_engine_ = display_engine;
    }

    // D3D12X Compute Command List ABI equivalents (Root Constants -> SGPRs, PSO Microcode, Dispatch)
    void SetComputeRoot32BitConstants(
        uint32_t root_parameter_index,
        uint32_t num_32bit_values,
        const void* src_data,
        uint32_t dest_offset_in_32bit_values) noexcept;

    void SetComputeShaderMicrocode(std::span<const uint32_t> rdna2_microcode) {
        bound_compute_microcode_.assign(rdna2_microcode.begin(), rdna2_microcode.end());
        bound_cs_microcode_ = bound_compute_microcode_;
        cs_microcode_dirty_ = !bound_cs_microcode_.empty();
    }

    void SetGraphicsRoot32BitConstants(
        uint32_t root_parameter_index,
        uint32_t num_32bit_values,
        const void* src_data,
        uint32_t dest_offset_in_32bit_values) noexcept;

    void SetGraphicsShaderMicrocode(
        std::span<const uint32_t> vs_microcode,
        std::span<const uint32_t> ps_microcode) {
        bound_vs_microcode_.assign(vs_microcode.begin(), vs_microcode.end());
        bound_ps_microcode_.assign(ps_microcode.begin(), ps_microcode.end());
        vs_microcode_dirty_ = !bound_vs_microcode_.empty();
        ps_microcode_dirty_ = !bound_ps_microcode_.empty();
    }

    // Explicit SPIR-V shader & pipeline state binding (from DxilSpirvCompiler or PsoCacheManager)
    bool BindComputeShaderSpirv(
        std::span<const uint32_t> cs_spirv_words,
        std::string_view entry_point = "");

    bool BindGraphicsShadersSpirv(
        std::span<const uint32_t> vs_spirv_words,
        std::span<const uint32_t> ps_spirv_words,
        std::string_view vs_entry = "",
        std::string_view ps_entry = "");

    bool BindComputePipelineState(const Gx12ComputePipelineState& pso);
    bool BindGraphicsPipelineState(const Gx12GraphicsPipelineState& pso);
    bool SetPipelineState(ID3D12PipelineState* pso);

    [[nodiscard]] const Gx12ComputePipelineState& GetBoundComputePipelineState() const noexcept {
        return bound_compute_pso_;
    }
    [[nodiscard]] const Gx12GraphicsPipelineState& GetBoundGraphicsPipelineState() const noexcept {
        return bound_graphics_pso_;
    }
    [[nodiscard]] uint64_t GetValidatedComputeDispatches() const noexcept {
        return validated_compute_dispatches_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t GetValidatedGraphicsDraws() const noexcept {
        return validated_graphics_draws_.load(std::memory_order_acquire);
    }

    void IASetVertexBuffers(
        uint32_t start_slot,
        uint32_t num_views,
        const D3D12_VERTEX_BUFFER_VIEW* views) noexcept;

    void IASetIndexBuffer(
        uint64_t guest_gpu_va,
        const void* data,
        size_t byte_size,
        bool is_32bit_index) noexcept;

    // Host resource, root signature, descriptor heap & view tracking
    void RegisterCommittedResource(const CommittedResourceRecord& record);
    bool TransitionResourceState(
        uint64_t guest_va,
        D3D12_RESOURCE_STATES before_state,
        D3D12_RESOURCE_STATES after_state);
    [[nodiscard]] bool TryGetCommittedResource(uint64_t guest_va, CommittedResourceRecord& out) const;

    void RegisterRootSignature(uint64_t handle_id, uint64_t blob_hash, size_t blob_bytes);
    void SetGraphicsRootSignature(uint64_t handle_id) noexcept;
    void SetComputeRootSignature(uint64_t handle_id) noexcept;

    void RegisterDescriptorHeap(const DescriptorHeapRecord& heap);
    uint32_t CreateConstantBufferView(uint64_t dest_cpu_ptr, uint64_t buffer_gpu_va, uint32_t size_bytes);
    uint32_t CreateShaderResourceView(
        uint64_t dest_cpu_ptr,
        uint64_t resource_va,
        size_t size_bytes,
        bool is_texture2d,
        uint32_t width,
        uint32_t height,
        DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM,
        uint32_t mip_levels = 1);
    uint32_t CreateUnorderedAccessView(
        uint64_t dest_cpu_ptr,
        uint64_t resource_va,
        size_t size_bytes,
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN);
    uint32_t CreateRenderTargetView(
        uint64_t dest_cpu_ptr,
        uint64_t resource_va,
        uint32_t width,
        uint32_t height,
        DXGI_FORMAT format = DXGI_FORMAT_B8G8R8A8_UNORM);
    uint32_t CreateDepthStencilView(
        uint64_t dest_cpu_ptr,
        uint64_t resource_va,
        uint32_t width,
        uint32_t height,
        DXGI_FORMAT format = DXGI_FORMAT_D32_FLOAT);
    uint32_t CreateSampler(
        uint64_t dest_cpu_ptr,
        const D3D12_SAMPLER_DESC& desc);

    void OMSetRenderTargets(
        uint32_t num_rtvs,
        const uint64_t* rtv_cpu_ptrs,
        uint64_t dsv_cpu_ptr) noexcept;
    void ClearRenderTargetView(uint64_t rtv_cpu_ptr, const float color_rgba[4]) noexcept;
    void ClearDepthStencilView(
        uint64_t dsv_cpu_ptr,
        uint32_t clear_flags,
        float depth,
        uint8_t stencil) noexcept;

    [[nodiscard]] GuestTextureBinding GetBoundGraphicsTexture() const noexcept { return bound_gfx_srv_tex_; }
    [[nodiscard]] GuestSamplerBinding GetBoundGraphicsSampler() const noexcept { return bound_gfx_sampler_; }
    [[nodiscard]] uint64_t GetBoundRtvVa(uint32_t idx = 0) const noexcept {
        return (idx < bound_rtv_vas_.size()) ? bound_rtv_vas_[idx] : 0ULL;
    }
    [[nodiscard]] uint64_t GetBoundDsvVa() const noexcept { return bound_dsv_va_; }
    [[nodiscard]] uint64_t GetClearRtvCount() const noexcept {
        return clear_rtv_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t GetClearDsvCount() const noexcept {
        return clear_dsv_count_.load(std::memory_order_acquire);
    }

    void SetDescriptorHeaps(uint64_t srv_heap_id, uint64_t sampler_heap_id) noexcept;
    void SetGraphicsRootDescriptorTable(
        uint32_t root_parameter_index,
        uint64_t base_gpu_desc_ptr,
        uint32_t resolved_slot = 0) noexcept;
    void SetComputeRootDescriptorTable(
        uint32_t root_parameter_index,
        uint64_t base_gpu_desc_ptr,
        uint32_t resolved_slot = 0) noexcept;

    void SetGraphicsConstantBuffer(uint64_t guest_va, const void* data, size_t size_bytes) noexcept;
    void SetComputeConstantBuffer(uint64_t guest_va, const void* data, size_t size_bytes) noexcept;
    void SetComputeUnorderedAccessBuffer(uint64_t guest_va, void* data, size_t size_bytes) noexcept;
    PsoCacheManager& GetOrCreatePsoCache();

    [[nodiscard]] bool TryGetDescriptorView(uint64_t cpu_or_gpu_ptr, BoundDescriptorView& out) const;
    [[nodiscard]] uint64_t GetBoundGraphicsRootSignature() const noexcept { return bound_graphics_root_sig_; }
    [[nodiscard]] uint64_t GetBoundComputeRootSignature() const noexcept { return bound_compute_root_sig_; }
    [[nodiscard]] uint32_t GetBoundGraphicsDescriptorSlot(uint32_t root_parameter_index) const noexcept;
    [[nodiscard]] uint32_t GetBoundComputeDescriptorSlot(uint32_t root_parameter_index) const noexcept;
    [[nodiscard]] BoundVertexBufferView GetBoundVertexBuffer(uint32_t slot) const noexcept;
    [[nodiscard]] uint64_t GetBoundIndexBufferVa() const noexcept { return bound_index_va_; }
    [[nodiscard]] size_t GetBoundIndexBufferBytes() const noexcept { return bound_index_bytes_; }
    [[nodiscard]] bool IsBoundIndexBuffer32Bit() const noexcept { return bound_index_is_32bit_; }
    [[nodiscard]] uint64_t GetResourceBarrierCount() const noexcept {
        return resource_barrier_count_.load(std::memory_order_acquire);
    }

    // Parses and executes an RDNA2 Type-3 PM4 command ring buffer (IT_SET_SH_REG, IT_DRAW_INDEX_2, IT_DRAW_INDEX_AUTO, IT_DISPATCH_DIRECT)
    [[nodiscard]] bool ExecutePm4CommandBuffer(
        std::span<const uint32_t> pm4_dwords,
        uint32_t* out_packets_executed = nullptr);

    [[nodiscard]] bool DrawIndexedInstanced(
        uint32_t index_count_per_instance,
        uint32_t instance_count,
        uint32_t start_index_location,
        int32_t base_vertex_location,
        uint32_t start_instance_location,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] bool DrawInstanced(
        uint32_t vertex_count_per_instance,
        uint32_t instance_count,
        uint32_t start_vertex_location,
        uint32_t start_instance_location,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] bool DispatchCompute(
        uint32_t thread_group_count_x,
        uint32_t thread_group_count_y,
        uint32_t thread_group_count_z,
        std::vector<uint32_t>& vgpr_inout,
        bool* out_cache_hit = nullptr);

    [[nodiscard]] ID3D12Device10* GetHostDevice() const noexcept { return device_.Get(); }
    [[nodiscard]] ID3D12DescriptorHeap* GetGlobalResourceHeap() const noexcept { return global_srv_uav_heap_.Get(); }

private:
    uintptr_t                        vmem_arena_base_ = 0;
    ComPtr<IDXGIFactory7>            dxgi_factory_;
    ComPtr<IDXGIAdapter4>            adapter_;
    ComPtr<ID3D12Device10>           device_;
    ComPtr<ID3D12CommandQueue>       direct_queue_;
    ComPtr<ID3D12DescriptorHeap>     global_srv_uav_heap_;
    ComPtr<ID3D12DescriptorHeap>     global_sampler_heap_;
    uint32_t                         srv_descriptor_size_ = 0;
    std::atomic<uint32_t>            next_bindless_idx_{1};
    std::mutex                       heap_mutex_;
    std::vector<ComPtr<ID3D12Heap>>  imported_heaps_;
    std::vector<ComPtr<ID3D12Resource>> placed_buffers_;
    std::unique_ptr<GpuPageMapping[]> page_table_;
    ScarlettDisplayEngine*           display_engine_ = nullptr;
    std::vector<uint32_t>            compute_sgpr_bank_ = std::vector<uint32_t>(128, 0u);
    std::vector<uint32_t>            graphics_sgpr_bank_ = std::vector<uint32_t>(128, 0u);
    std::vector<uint32_t>            bound_vs_microcode_;
    std::vector<uint32_t>            bound_ps_microcode_;
    uint64_t                         bound_index_va_       = 0;
    const void*                      bound_index_data_     = nullptr;
    size_t                           bound_index_bytes_    = 0;
    bool                             bound_index_is_32bit_ = false;
    std::array<BoundVertexBufferView, 16> bound_vertex_buffers_{};
    uint64_t                         bound_graphics_root_sig_ = 0;
    uint64_t                         bound_compute_root_sig_  = 0;
    uint64_t                         bound_srv_heap_id_       = 0;
    uint64_t                         bound_sampler_heap_id_   = 0;
    std::array<uint32_t, 16>         bound_gfx_descriptor_tables_{};
    std::array<uint32_t, 16>         bound_cmp_descriptor_tables_{};
    GuestBufferBinding               bound_gfx_cbv0_{};
    GuestTextureBinding              bound_gfx_srv_tex_{};
    GuestSamplerBinding              bound_gfx_sampler_{};
    GuestBufferBinding               bound_cmp_cbv0_{};
    GuestBufferBinding               bound_cmp_uav0_{};
    GuestBufferBinding               bound_cmp_srv0_{};
    GuestTextureBinding              bound_cmp_srv_tex_{};
    GuestSamplerBinding              bound_cmp_sampler_{};
    std::array<uint64_t, 8>          bound_rtv_vas_{};
    uint32_t                         bound_rtv_count_ = 0;
    uint64_t                         bound_dsv_va_    = 0;
    std::atomic<uint64_t>            clear_rtv_count_{0ULL};
    std::atomic<uint64_t>            clear_dsv_count_{0ULL};
    mutable std::mutex               resource_state_mutex_;
    std::unordered_map<uint64_t, CommittedResourceRecord> committed_resources_;
    std::unordered_map<uint64_t, RootSignatureRecord>     root_signatures_;
    std::unordered_map<uint64_t, DescriptorHeapRecord>    descriptor_heaps_;
    std::unordered_map<uint64_t, BoundDescriptorView>     descriptor_views_;
    std::atomic<uint64_t>            resource_barrier_count_{0ULL};
    uint64_t                         pm4_vs_pgm_va_        = 0;
    uint64_t                         pm4_ps_pgm_va_        = 0;
    uint64_t                         pm4_cs_pgm_va_        = 0;
    std::vector<uint32_t>            bound_cs_microcode_;
    std::vector<uint32_t>            bound_compute_microcode_;
    bool                             cs_microcode_dirty_ = false;
    bool                             vs_microcode_dirty_ = false;
    bool                             ps_microcode_dirty_ = false;
    bool                             compute_spirv_bound_ = false;
    bool                             vs_spirv_bound_ = false;
    bool                             ps_spirv_bound_ = false;
    Gx12ComputePipelineState         bound_compute_pso_{};
    Gx12GraphicsPipelineState        bound_graphics_pso_{};
    std::unordered_map<uint64_t, BoundSpirvShader> lifted_spirv_cache_;
    std::unique_ptr<shader_lifter::DxilSpirvCompiler> spirv_compiler_;
    std::unique_ptr<PsoCacheManager> pso_cache_;
    std::atomic<uint64_t>            validated_compute_dispatches_{0ULL};
    std::atomic<uint64_t>            validated_graphics_draws_{0ULL};
    VramBudgetManager vram_budget_; // Added line
    uint64_t frame_index_ = 0; // Added line

    bool EnsureComputeSpirvBound();
    bool EnsureGraphicsSpirvBound();
    bool LiftMicrocodeToSpirv(
        std::span<const uint32_t> microcode,
        SpirvShaderStage stage,
        BoundSpirvShader& out_shader);
};

}

