#include "scarlett/gx12/gx12_indirect_patcher.hpp"
#include <cstdio>

namespace scarlett::gx12 {

const char* Gx12IndirectVaPatcher::GetPatcherComputeShaderHlsl() noexcept {
    return R"(
        cbuffer PatcherConstants : register(b0) {
            uint64_t g_GuestArenaBase;
            uint     g_CommandStride;
            uint     g_MaxCommandCount;
            uint     g_NumVaOffsets;
            uint4    g_VaFieldOffsets[2]; // Up to 8 byte offsets per command
        };

        // 1,048,576 entries: maps (GuestVA - g_GuestArenaBase) >> 16 -> Host 64KB Page GPU VA
        StructuredBuffer<uint64_t> g_GpuPageTable : register(t0);
        RWByteAddressBuffer        g_IndirectArgBuffer : register(u0);

        [numthreads(64, 1, 1)]
        void main(uint3 dtid : SV_DispatchThreadID) {
            uint cmd_idx = dtid.x;
            if (cmd_idx >= g_MaxCommandCount) return;

            uint cmd_base = cmd_idx * g_CommandStride;
            uint offsets[8] = {
                g_VaFieldOffsets[0].x, g_VaFieldOffsets[0].y, g_VaFieldOffsets[0].z, g_VaFieldOffsets[0].w,
                g_VaFieldOffsets[1].x, g_VaFieldOffsets[1].y, g_VaFieldOffsets[1].z, g_VaFieldOffsets[1].w
            };

            [unroll]
            for (uint i = 0; i < 8; ++i) {
                if (i >= g_NumVaOffsets) break;
                uint field_addr = cmd_base + offsets[i];
                uint2 raw_va = g_IndirectArgBuffer.Load2(field_addr);
                uint64_t guest_va = uint64_t(raw_va.x) | (uint64_t(raw_va.y) << 32);

                if (guest_va >= g_GuestArenaBase) {
                    uint64_t rel_offset = guest_va - g_GuestArenaBase;
                    uint page_idx       = uint(rel_offset >> 16);
                    uint page_offset    = uint(rel_offset & 0xFFFFULL);
                    if (page_idx < 1048576u) {
                        uint64_t host_page_va = g_GpuPageTable[page_idx];
                        if (host_page_va != 0ULL) {
                            uint64_t host_va = host_page_va + page_offset;
                            g_IndirectArgBuffer.Store2(field_addr, uint2(uint(host_va), uint(host_va >> 32)));
                        }
                    }
                }
            }
        }
    )";
}

HRESULT Gx12IndirectVaPatcher::Initialize(ID3D12Device10* device, uintptr_t guest_arena_base) {
    device_           = device;
    guest_arena_base_ = guest_arena_base;

    // Allocate 8 MB GPU-visible page table (1,048,576 x 8 bytes)
    D3D12_HEAP_PROPERTIES heap_props{
        .Type                 = D3D12_HEAP_TYPE_UPLOAD,
        .CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask     = 1,
        .VisibleNodeMask      = 1
    };

    D3D12_RESOURCE_DESC buf_desc{
        .Dimension          = D3D12_RESOURCE_DIMENSION_BUFFER,
        .Alignment          = 0,
        .Width              = Gx12Context::kArenaPages64K * sizeof(uint64_t), // 8 MB
        .Height             = 1,
        .DepthOrArraySize   = 1,
        .MipLevels          = 1,
        .Format             = DXGI_FORMAT_UNKNOWN,
        .SampleDesc         = {1, 0},
        .Layout             = D3D12_TEXTURE_LAYOUT_ROW_MAJOR,
        .Flags              = D3D12_RESOURCE_FLAG_NONE
    };

    HRESULT hr = device_->CreateCommittedResource(
        &heap_props,
        D3D12_HEAP_FLAG_NONE,
        &buf_desc,
        D3D12_RESOURCE_STATE_GENERIC_READ,
        nullptr,
        IID_PPV_ARGS(&gpu_page_table_buf_));
    if (FAILED(hr)) return hr;

    hr = gpu_page_table_buf_->Map(0, nullptr, reinterpret_cast<void**>(&mapped_page_table_));
    if (SUCCEEDED(hr) && mapped_page_table_) {
        std::memset(mapped_page_table_, 0, Gx12Context::kArenaPages64K * sizeof(uint64_t));
    }

    std::fprintf(stdout, "[GX12_INDIRECT] Initialized 8 MB GPU-Resident Page Table for ExecuteIndirect VA Patching.\n");
    return hr;
}

void Gx12IndirectVaPatcher::UpdateGpuPageTableEntries(
    uint32_t start_page_64k,
    uint32_t num_pages_64k,
    D3D12_GPU_VIRTUAL_ADDRESS host_base_gpu_va) {
    if (!mapped_page_table_) return;

    for (uint32_t i = 0; i < num_pages_64k && (start_page_64k + i) < Gx12Context::kArenaPages64K; ++i) {
        mapped_page_table_[start_page_64k + i] = host_base_gpu_va + (static_cast<uint64_t>(i) << 16);
    }
}

HRESULT Gx12IndirectVaPatcher::CreateTrackedCommandSignature(
    const D3D12_COMMAND_SIGNATURE_DESC* pDesc,
    ID3D12RootSignature* pRootSignature,
    XboxCommandSignatureMeta* out_meta) {
    if (!pDesc || !out_meta) return E_INVALIDARG;

    out_meta->byte_stride = pDesc->ByteStride;
    out_meta->gpu_va_field_offsets.clear();

    uint32_t cur_offset = 0;
    for (UINT i = 0; i < pDesc->NumArgumentDescs; ++i) {
        const auto& arg = pDesc->pArgumentDescs[i];
        switch (arg.Type) {
            case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
                cur_offset += sizeof(D3D12_DRAW_ARGUMENTS); // 16 bytes
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
                cur_offset += sizeof(D3D12_DRAW_INDEXED_ARGUMENTS); // 20 bytes
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
                cur_offset += sizeof(D3D12_DISPATCH_ARGUMENTS); // 12 bytes
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
                // BufferLocation (uint64_t) is at +0 of D3D12_VERTEX_BUFFER_VIEW (16 bytes total)
                out_meta->gpu_va_field_offsets.push_back(cur_offset);
                cur_offset += sizeof(D3D12_VERTEX_BUFFER_VIEW);
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW:
                // BufferLocation (uint64_t) is at +0 of D3D12_INDEX_BUFFER_VIEW (16 bytes total)
                out_meta->gpu_va_field_offsets.push_back(cur_offset);
                cur_offset += sizeof(D3D12_INDEX_BUFFER_VIEW);
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
                cur_offset += arg.Constant.Num32BitValuesToSet * sizeof(uint32_t);
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
            case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
            case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
                // 64-bit D3D12_GPU_VIRTUAL_ADDRESS root descriptor
                out_meta->gpu_va_field_offsets.push_back(cur_offset);
                cur_offset += sizeof(D3D12_GPU_VIRTUAL_ADDRESS);
                break;
            case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
                cur_offset += sizeof(D3D12_DISPATCH_MESH_ARGUMENTS); // 12 bytes
                break;
            default:
                break;
        }
    }

    return device_->CreateCommandSignature(
        pDesc, pRootSignature, IID_PPV_ARGS(&out_meta->host_signature));
}

void Gx12IndirectVaPatcher::PatchAndExecuteIndirect(
    ID3D12GraphicsCommandList7* cmd_list,
    const XboxCommandSignatureMeta* sig_meta,
    UINT MaxCommandCount,
    ID3D12Resource* pArgumentBuffer,
    UINT64 ArgumentBufferOffset,
    ID3D12Resource* pCountBuffer,
    UINT64 CountBufferOffset) {

    // If the command signature contains embedded 64-bit GPU VAs and our patcher PSO is ready,
    // dispatch the GPU-side in-place VA translator before running ExecuteIndirect.
    if (!sig_meta->gpu_va_field_offsets.empty() && patcher_pso_ && patcher_root_sig_) {
        D3D12_RESOURCE_BARRIER uav_pre{
            .Type          = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION,
            .Flags         = D3D12_RESOURCE_BARRIER_FLAG_NONE,
            .Transition    = {
                .pResource   = pArgumentBuffer,
                .Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                .StateBefore = D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT,
                .StateAfter  = D3D12_RESOURCE_STATE_UNORDERED_ACCESS
            }
        };
        cmd_list->ResourceBarrier(1, &uav_pre);

        cmd_list->SetComputeRootSignature(patcher_root_sig_.Get());
        cmd_list->SetPipelineState(patcher_pso_.Get());

        IndirectPatcherRootConstants rc{};
        rc.guest_arena_base_va = guest_arena_base_;
        rc.command_byte_stride = sig_meta->byte_stride;
        rc.max_command_count   = MaxCommandCount;
        rc.num_va_offsets      = static_cast<uint32_t>(
            (sig_meta->gpu_va_field_offsets.size() < 8) ? sig_meta->gpu_va_field_offsets.size() : 8);
        for (uint32_t i = 0; i < rc.num_va_offsets; ++i) {
            rc.va_field_offsets[i] = sig_meta->gpu_va_field_offsets[i];
        }

        cmd_list->SetComputeRoot32BitConstants(0, sizeof(rc) / 4, &rc, 0);
        cmd_list->SetComputeRootShaderResourceView(1, gpu_page_table_buf_->GetGPUVirtualAddress());
        cmd_list->SetComputeRootUnorderedAccessView(
            2, pArgumentBuffer->GetGPUVirtualAddress() + ArgumentBufferOffset);

        const UINT groups_x = (MaxCommandCount + 63) / 64;
        cmd_list->Dispatch(groups_x, 1, 1);

        D3D12_RESOURCE_BARRIER uav_post = uav_pre;
        std::swap(uav_post.Transition.StateBefore, uav_post.Transition.StateAfter);
        cmd_list->ResourceBarrier(1, &uav_post);
    }

    cmd_list->ExecuteIndirect(
        sig_meta->host_signature.Get(),
        MaxCommandCount,
        pArgumentBuffer,
        ArgumentBufferOffset,
        pCountBuffer,
        CountBufferOffset);
}

}