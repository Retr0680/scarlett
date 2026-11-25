#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <vector>

namespace scarlett::gx12 {

// Metadata attached to every wrapped ID3D12CommandSignature
struct XboxCommandSignatureMeta {
    ComPtr<ID3D12CommandSignature> host_signature;
    uint32_t                       byte_stride = 0;
    // Byte offsets within each command struct that hold a 64-bit Guest GPU VA requiring translation
    std::vector<uint32_t>          gpu_va_field_offsets;
};

// Constants passed to the GPU Indirect VA Patcher Compute Shader
struct IndirectPatcherRootConstants {
    uint64_t guest_arena_base_va; // e.g., 0x0000020000000000ULL
    uint32_t command_byte_stride; // Byte stride of one indirect command
    uint32_t max_command_count;   // MaxCommandCount passed to ExecuteIndirect
    uint32_t num_va_offsets;      // Number of 64-bit GPU VA fields per command (up to 8)
    uint32_t va_field_offsets[8]; // Byte offset of each 64-bit GPU VA inside the command struct
};

class Gx12IndirectVaPatcher {
public:
    Gx12IndirectVaPatcher() = default;
    ~Gx12IndirectVaPatcher() = default;

    HRESULT Initialize(ID3D12Device10* device, uintptr_t guest_arena_base);

    // Updates the 8 MB GPU-resident page table whenever RegisterGraphicsMemoryRange maps a new heap
    void UpdateGpuPageTableEntries(
        uint32_t start_page_64k,
        uint32_t num_pages_64k,
        D3D12_GPU_VIRTUAL_ADDRESS host_base_gpu_va);

    // Inspects D3D12_COMMAND_SIGNATURE_DESC and records every 64-bit GPU VA field offset
    HRESULT CreateTrackedCommandSignature(
        const D3D12_COMMAND_SIGNATURE_DESC* pDesc,
        ID3D12RootSignature* pRootSignature,
        XboxCommandSignatureMeta* out_meta);

    // Dispatches in-place GPU VA translation on pArgumentBuffer, then invokes host ExecuteIndirect
    void PatchAndExecuteIndirect(
        ID3D12GraphicsCommandList7* cmd_list,
        const XboxCommandSignatureMeta* sig_meta,
        UINT MaxCommandCount,
        ID3D12Resource* pArgumentBuffer,
        UINT64 ArgumentBufferOffset,
        ID3D12Resource* pCountBuffer,
        UINT64 CountBufferOffset);

    // HLSL source for the GPU-side Indirect Argument Buffer VA Translator
    static const char* GetPatcherComputeShaderHlsl() noexcept;

private:
    ID3D12Device10*             device_             = nullptr;
    uintptr_t                   guest_arena_base_   = 0;
    ComPtr<ID3D12Resource>      gpu_page_table_buf_; // 1M x uint64_t (8 MB UPLOAD/CUSTOM heap)
    uint64_t*                   mapped_page_table_  = nullptr;
    ComPtr<ID3D12RootSignature> patcher_root_sig_;
    ComPtr<ID3D12PipelineState> patcher_pso_;
};

}