#include "scarlett/gx12/rdna2_descriptor.hpp"
#include <cstdio>

namespace scarlett::gx12 {

// RDNA2 (GFX10.3) IMG_DATA_FORMAT & IMG_NUM_FORMAT -> DXGI_FORMAT translation table
DXGI_FORMAT Rdna2DescriptorMaterializer::TranslateRdna2Format(
    uint32_t data_fmt, uint32_t num_fmt) noexcept {
    // RDNA2 IMG_NUM_FORMAT: 0=UNORM, 1=SNORM, 4=UINT, 5=SINT, 7=FLOAT, 9=SRGB
    switch (data_fmt) {
        case 0x01: // 8
            return (num_fmt == 4) ? DXGI_FORMAT_R8_UINT : DXGI_FORMAT_R8_UNORM;
        case 0x04: // 32
            return (num_fmt == 7) ? DXGI_FORMAT_R32_FLOAT : DXGI_FORMAT_R32_UINT;
        case 0x0A: // 8_8_8_8
            if (num_fmt == 9) return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            if (num_fmt == 4) return DXGI_FORMAT_R8G8B8A8_UINT;
            return DXGI_FORMAT_R8G8B8A8_UNORM;
        case 0x0C: // 10_11_11
            return DXGI_FORMAT_R11G11B10_FLOAT;
        case 0x0E: // 10_10_10_2
            return DXGI_FORMAT_R10G10B10A2_UNORM;
        case 0x12: // 16_16_16_16
            return (num_fmt == 7) ? DXGI_FORMAT_R16G16B16A16_FLOAT : DXGI_FORMAT_R16G16B16A16_UNORM;
        case 0x14: // 32_32_32_32
            return (num_fmt == 7) ? DXGI_FORMAT_R32G32B32A32_FLOAT : DXGI_FORMAT_R32G32B32A32_UINT;
        case 0x23: // BC1
            return (num_fmt == 9) ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;
        case 0x25: // BC3
            return (num_fmt == 9) ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;
        case 0x26: // BC4
            return (num_fmt == 1) ? DXGI_FORMAT_BC4_SNORM : DXGI_FORMAT_BC4_UNORM;
        case 0x27: // BC5
            return (num_fmt == 1) ? DXGI_FORMAT_BC5_SNORM : DXGI_FORMAT_BC5_UNORM;
        case 0x28: // BC6H
            return (num_fmt == 1) ? DXGI_FORMAT_BC6H_SF16 : DXGI_FORMAT_BC6H_UF16;
        case 0x29: // BC7
            return (num_fmt == 9) ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;
        default:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

uint32_t Rdna2DescriptorMaterializer::MaterializeImageSrvInPlace(Rdna2ImageDescriptor* desc) {
    if (!desc) return 0;
    if (desc->hle_magic == 0x53434152 && desc->bindless_srv_idx != 0) {
        return desc->bindless_srv_idx;
    }

    const uint64_t guest_va = static_cast<uint64_t>(desc->base_address_256b) << 8;
    const uint32_t width    = ((desc->width_hi << 2) | desc->width_lo) + 1;
    const uint32_t height   = desc->height + 1;
    const uint32_t mips     = (desc->last_level >= desc->base_level)
                                ? (desc->last_level - desc->base_level + 1) : 1;
    const DXGI_FORMAT fmt   = TranslateRdna2Format(desc->data_format, desc->num_format);

    ComPtr<ID3D12Resource> tex_res;
    {
        std::scoped_lock lock(cache_mtx_);
        auto it = materialized_textures_.find(guest_va);
        if (it != materialized_textures_.end()) {
            tex_res = it->second;
        } else {
            D3D12_RESOURCE_DESC tex_desc{
                .Dimension          = D3D12_RESOURCE_DIMENSION_TEXTURE2D,
                .Alignment          = 0,
                .Width              = width,
                .Height             = height,
                .DepthOrArraySize   = static_cast<UINT16>(desc->depth + 1),
                .MipLevels          = static_cast<UINT16>(mips),
                .Format             = fmt,
                .SampleDesc         = {1, 0},
                .Layout             = D3D12_TEXTURE_LAYOUT_UNKNOWN,
                .Flags              = D3D12_RESOURCE_FLAG_NONE
            };

            D3D12_HEAP_PROPERTIES heap_props{
                .Type                 = D3D12_HEAP_TYPE_DEFAULT,
                .CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
                .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
                .CreationNodeMask     = 1,
                .VisibleNodeMask      = 1
            };

            ctx_->GetHostDevice()->CreateCommittedResource(
                &heap_props,
                D3D12_HEAP_FLAG_NONE,
                &tex_desc,
                D3D12_RESOURCE_STATE_COMMON,
                nullptr,
                IID_PPV_ARGS(&tex_res));

            if (tex_res) {
                materialized_textures_.emplace(guest_va, tex_res);
            }
        }
    }

    D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle{};
    const uint32_t bindless_idx = ctx_->AllocateBindlessSrvSlot(&cpu_handle);

    if (tex_res) {
        D3D12_SHADER_RESOURCE_VIEW_DESC srv_desc{
            .Format                  = fmt,
            .ViewDimension           = D3D12_SRV_DIMENSION_TEXTURE2D,
            .Shader4ComponentMapping = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING,
            .Texture2D               = {.MostDetailedMip = 0, .MipLevels = mips, .PlaneSlice = 0, .ResourceMinLODClamp = 0.0f}
        };
        ctx_->GetHostDevice()->CreateShaderResourceView(tex_res.Get(), &srv_desc, cpu_handle);
    }

    // Stamp the SM 6.6 bindless handle directly into the guest's 64-byte descriptor at +0x20..+0x30
    desc->hle_magic        = 0x53434152; // 'SCAR'
    desc->bindless_srv_idx = bindless_idx;
    desc->dxgi_format      = static_cast<uint32_t>(fmt);
    desc->guest_base_va    = guest_va;

    return bindless_idx;
}

}