#include "scarlett/gx12/rdna2_descriptor.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::gx12 {

static constexpr uint32_t kScarlettDescriptorMagic = 0x5343524CU; // 'SCRL'
static constexpr uint16_t kScarlettSamplerMagic16  = 0x534DU;     // 'SM'

static uint64_t HashRdna2HwWords(const void* data_32b) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data_32b);
    uint64_t hash = 14695981039346656037ULL;
    for (size_t i = 0; i < 32; ++i) {
        hash ^= static_cast<uint64_t>(bytes[i]);
        hash *= 1099511628211ULL;
    }
    return hash;
}

Rdna2DescriptorMaterializer::Rdna2DescriptorMaterializer(Gx12Context* gx12_ctx) noexcept
    : gx12_ctx_(gx12_ctx) {}

DXGI_FORMAT Rdna2DescriptorMaterializer::TranslateFormatToDxgi(
    Rdna2ImgDataFormat dfmt, Rdna2ImgNumFormat nfmt) noexcept {

    switch (dfmt) {
        case Rdna2ImgDataFormat::Format_8:
            if (nfmt == Rdna2ImgNumFormat::Uint) return DXGI_FORMAT_R8_UINT;
            return DXGI_FORMAT_R8_UNORM;

        case Rdna2ImgDataFormat::Format_32:
            if (nfmt == Rdna2ImgNumFormat::Uint) return DXGI_FORMAT_R32_UINT;
            return DXGI_FORMAT_R32_FLOAT;

        case Rdna2ImgDataFormat::Format_8_8_8_8:
            if (nfmt == Rdna2ImgNumFormat::Srgb) return DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
            if (nfmt == Rdna2ImgNumFormat::Uint) return DXGI_FORMAT_R8G8B8A8_UINT;
            return DXGI_FORMAT_R8G8B8A8_UNORM;

        case Rdna2ImgDataFormat::Format_10_10_10_2:
        case Rdna2ImgDataFormat::Format_2_10_10_10:
            return DXGI_FORMAT_R10G10B10A2_UNORM;

        case Rdna2ImgDataFormat::Format_10_11_11:
        case Rdna2ImgDataFormat::Format_11_11_10:
            return DXGI_FORMAT_R11G11B10_FLOAT;

        case Rdna2ImgDataFormat::Format_16_16_16_16:
            if (nfmt == Rdna2ImgNumFormat::Float) return DXGI_FORMAT_R16G16B16A16_FLOAT;
            return DXGI_FORMAT_R16G16B16A16_UNORM;

        case Rdna2ImgDataFormat::Format_32_32_32_32:
            if (nfmt == Rdna2ImgNumFormat::Uint) return DXGI_FORMAT_R32G32B32A32_UINT;
            return DXGI_FORMAT_R32G32B32A32_FLOAT;

        case Rdna2ImgDataFormat::Format_Bc1:
            return (nfmt == Rdna2ImgNumFormat::Srgb) ? DXGI_FORMAT_BC1_UNORM_SRGB : DXGI_FORMAT_BC1_UNORM;

        case Rdna2ImgDataFormat::Format_Bc3:
            return (nfmt == Rdna2ImgNumFormat::Srgb) ? DXGI_FORMAT_BC3_UNORM_SRGB : DXGI_FORMAT_BC3_UNORM;

        case Rdna2ImgDataFormat::Format_Bc4:
            return (nfmt == Rdna2ImgNumFormat::Snorm) ? DXGI_FORMAT_BC4_SNORM : DXGI_FORMAT_BC4_UNORM;

        case Rdna2ImgDataFormat::Format_Bc5:
            return (nfmt == Rdna2ImgNumFormat::Snorm) ? DXGI_FORMAT_BC5_SNORM : DXGI_FORMAT_BC5_UNORM;

        case Rdna2ImgDataFormat::Format_Bc6:
            return (nfmt == Rdna2ImgNumFormat::Snorm) ? DXGI_FORMAT_BC6H_SF16 : DXGI_FORMAT_BC6H_UF16;

        case Rdna2ImgDataFormat::Format_Bc7:
            return (nfmt == Rdna2ImgNumFormat::Srgb) ? DXGI_FORMAT_BC7_UNORM_SRGB : DXGI_FORMAT_BC7_UNORM;

        default:
            return DXGI_FORMAT_R8G8B8A8_UNORM;
    }
}

void Rdna2DescriptorMaterializer::TranslateDxgiToRdna2Format(
    DXGI_FORMAT dxgi_fmt, Rdna2ImgDataFormat* out_dfmt, Rdna2ImgNumFormat* out_nfmt) noexcept {

    Rdna2ImgDataFormat dfmt = Rdna2ImgDataFormat::Format_8_8_8_8;
    Rdna2ImgNumFormat  nfmt = Rdna2ImgNumFormat::Unorm;

    switch (dxgi_fmt) {
        case DXGI_FORMAT_R8_UNORM:            dfmt = Rdna2ImgDataFormat::Format_8;            nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_R8_UINT:             dfmt = Rdna2ImgDataFormat::Format_8;            nfmt = Rdna2ImgNumFormat::Uint;  break;
        case DXGI_FORMAT_R32_FLOAT:           dfmt = Rdna2ImgDataFormat::Format_32;           nfmt = Rdna2ImgNumFormat::Float; break;
        case DXGI_FORMAT_R32_UINT:            dfmt = Rdna2ImgDataFormat::Format_32;           nfmt = Rdna2ImgNumFormat::Uint;  break;
        case DXGI_FORMAT_R8G8B8A8_UNORM:      dfmt = Rdna2ImgDataFormat::Format_8_8_8_8;      nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB: dfmt = Rdna2ImgDataFormat::Format_8_8_8_8;      nfmt = Rdna2ImgNumFormat::Srgb;  break;
        case DXGI_FORMAT_R8G8B8A8_UINT:       dfmt = Rdna2ImgDataFormat::Format_8_8_8_8;      nfmt = Rdna2ImgNumFormat::Uint;  break;
        case DXGI_FORMAT_R10G10B10A2_UNORM:   dfmt = Rdna2ImgDataFormat::Format_10_10_10_2;   nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_R11G11B10_FLOAT:     dfmt = Rdna2ImgDataFormat::Format_10_11_11;     nfmt = Rdna2ImgNumFormat::Float; break;
        case DXGI_FORMAT_R16G16B16A16_FLOAT:  dfmt = Rdna2ImgDataFormat::Format_16_16_16_16;  nfmt = Rdna2ImgNumFormat::Float; break;
        case DXGI_FORMAT_R16G16B16A16_UNORM:  dfmt = Rdna2ImgDataFormat::Format_16_16_16_16;  nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_R32G32B32A32_FLOAT:  dfmt = Rdna2ImgDataFormat::Format_32_32_32_32;  nfmt = Rdna2ImgNumFormat::Float; break;
        case DXGI_FORMAT_R32G32B32A32_UINT:   dfmt = Rdna2ImgDataFormat::Format_32_32_32_32;  nfmt = Rdna2ImgNumFormat::Uint;  break;
        case DXGI_FORMAT_BC1_UNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc1;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC1_UNORM_SRGB:      dfmt = Rdna2ImgDataFormat::Format_Bc1;          nfmt = Rdna2ImgNumFormat::Srgb;  break;
        case DXGI_FORMAT_BC3_UNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc3;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC3_UNORM_SRGB:      dfmt = Rdna2ImgDataFormat::Format_Bc3;          nfmt = Rdna2ImgNumFormat::Srgb;  break;
        case DXGI_FORMAT_BC4_UNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc4;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC4_SNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc4;          nfmt = Rdna2ImgNumFormat::Snorm; break;
        case DXGI_FORMAT_BC5_UNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc5;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC5_SNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc5;          nfmt = Rdna2ImgNumFormat::Snorm; break;
        case DXGI_FORMAT_BC6H_UF16:           dfmt = Rdna2ImgDataFormat::Format_Bc6;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC6H_SF16:           dfmt = Rdna2ImgDataFormat::Format_Bc6;          nfmt = Rdna2ImgNumFormat::Snorm; break;
        case DXGI_FORMAT_BC7_UNORM:           dfmt = Rdna2ImgDataFormat::Format_Bc7;          nfmt = Rdna2ImgNumFormat::Unorm; break;
        case DXGI_FORMAT_BC7_UNORM_SRGB:      dfmt = Rdna2ImgDataFormat::Format_Bc7;          nfmt = Rdna2ImgNumFormat::Srgb;  break;
        default: break;
    }

    if (out_dfmt) *out_dfmt = dfmt;
    if (out_nfmt) *out_nfmt = nfmt;
}

static uint32_t MapSingleRdna2ChannelToD3D12(uint32_t sel_3b, uint32_t default_comp) noexcept {
    switch (static_cast<Rdna2ChannelSwizzle>(sel_3b & 0x7U)) {
        case Rdna2ChannelSwizzle::R:    return 0;
        case Rdna2ChannelSwizzle::G:    return 1;
        case Rdna2ChannelSwizzle::B:    return 2;
        case Rdna2ChannelSwizzle::A:    return 3;
        case Rdna2ChannelSwizzle::Zero: return 4;
        case Rdna2ChannelSwizzle::One:  return 5;
        default:                        return default_comp;
    }
}

uint32_t Rdna2DescriptorMaterializer::TranslateSwizzleToD3D12(uint32_t dst_sel_12b) noexcept {
    const uint32_t sx = MapSingleRdna2ChannelToD3D12((dst_sel_12b >> 0) & 0x7U, 0);
    const uint32_t sy = MapSingleRdna2ChannelToD3D12((dst_sel_12b >> 3) & 0x7U, 1);
    const uint32_t sz = MapSingleRdna2ChannelToD3D12((dst_sel_12b >> 6) & 0x7U, 2);
    const uint32_t sw = MapSingleRdna2ChannelToD3D12((dst_sel_12b >> 9) & 0x7U, 3);
    return (sx & 0x7U) | ((sy & 0x7U) << 3) | ((sz & 0x7U) << 6) | ((sw & 0x7U) << 9) | (1U << 12);
}

DecodedRdna2Descriptor Rdna2DescriptorMaterializer::DecodeRawDescriptor(
    const void* guest_descriptor_64b) noexcept {

    DecodedRdna2Descriptor out{};
    if (!guest_descriptor_64b) return out;

    const auto* words = static_cast<const uint32_t*>(guest_descriptor_64b);
    const uint8_t rsrc_type = static_cast<uint8_t>((words[3] >> 28) & 0xFU);
    out.resource_type = static_cast<Rdna2ResourceType>(rsrc_type);

    if (rsrc_type == static_cast<uint8_t>(Rdna2ResourceType::Buffer)) {
        out.is_buffer    = true;
        out.base_gpu_va  = static_cast<uint64_t>(words[0]) |
                           (static_cast<uint64_t>(words[1] & 0xFFFFU) << 32);
        out.byte_stride  = (words[1] >> 16) & 0x3FFFU;
        out.num_records  = words[2];
        out.num_format   = static_cast<Rdna2ImgNumFormat>((words[3] >> 12) & 0x7U);
        out.data_format  = static_cast<Rdna2ImgDataFormat>((words[3] >> 15) & 0x3FU);
        out.dxgi_format  = TranslateFormatToDxgi(out.data_format, out.num_format);
        out.d3d12_shader_4_comp = TranslateSwizzleToD3D12(words[3] & 0xFFFU);
        return out;
    }

    const uint64_t addr_256b = static_cast<uint64_t>(words[0]) |
                               (static_cast<uint64_t>(words[1] & 0xFFU) << 32);
    out.is_buffer   = false;
    out.base_gpu_va = addr_256b << 8;

    out.data_format = static_cast<Rdna2ImgDataFormat>((words[1] >> 20) & 0x3FU);
    out.num_format  = static_cast<Rdna2ImgNumFormat>((words[1] >> 26) & 0x0FU);
    out.dxgi_format = TranslateFormatToDxgi(out.data_format, out.num_format);

    out.width  = (words[2] & 0x3FFFU) + 1U;
    out.height = ((words[2] >> 14) & 0x3FFFU) + 1U;

    out.d3d12_shader_4_comp = TranslateSwizzleToD3D12(words[3] & 0xFFFU);
    out.base_mip_level      = (words[3] >> 12) & 0x0FU;
    const uint32_t last_mip = (words[3] >> 16) & 0x0FU;
    out.mip_levels          = (last_mip >= out.base_mip_level) ? (last_mip - out.base_mip_level + 1U) : 1U;
    out.swizzle_mode        = static_cast<uint8_t>((words[3] >> 20) & 0x1FU);

    out.depth_or_array_size = (words[4] & 0x1FFFU) + 1U;
    return out;
}

uint32_t Rdna2DescriptorMaterializer::MaterializeSrvInGuestMemory(
    ID3D12Resource* resource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* srv_desc,
    void* guest_descriptor_dest_64b) {

    if (!guest_descriptor_dest_64b) return 0;

    auto* img = static_cast<Rdna2ImageDescriptor64*>(guest_descriptor_dest_64b);
    std::memset(img, 0, sizeof(Rdna2ImageDescriptor64));

    const uint64_t gpu_va = resource ? resource->GetGPUVirtualAddress() : 0x20000010000ULL;
    const uint64_t base_256b = gpu_va >> 8;

    const DXGI_FORMAT fmt = srv_desc ? srv_desc->Format : DXGI_FORMAT_R8G8B8A8_UNORM;
    Rdna2ImgDataFormat dfmt{};
    Rdna2ImgNumFormat  nfmt{};
    TranslateDxgiToRdna2Format(fmt, &dfmt, &nfmt);

    const uint32_t mip_levels = (srv_desc && srv_desc->Texture2D.MipLevels > 0)
                                ? srv_desc->Texture2D.MipLevels : 1U;
    const uint32_t base_mip   = srv_desc ? srv_desc->Texture2D.MostDetailedMip : 0U;
    const uint32_t last_mip   = base_mip + mip_levels - 1U;

    const uint32_t dst_sel_identity = 4U | (5U << 3) | (6U << 6) | (7U << 9);
    const uint32_t swizzle_mode     = 25U; // ADDR_SW_64KB_S_X
    const uint32_t rsrc_type        = static_cast<uint32_t>(Rdna2ResourceType::Tex2D);

    img->word0_base_256b_lo   = static_cast<uint32_t>(base_256b & 0xFFFFFFFFULL);
    img->word1_base_hi_format = static_cast<uint32_t>((base_256b >> 32) & 0xFFULL) |
                                (static_cast<uint32_t>(dfmt) << 20) |
                                (static_cast<uint32_t>(nfmt) << 26);
    img->word2_width_height   = ((1920U - 1U) & 0x3FFFU) | (((1080U - 1U) & 0x3FFFU) << 14);
    img->word3_swizzle_type   = dst_sel_identity |
                                ((base_mip & 0xFU) << 12) |
                                ((last_mip & 0xFU) << 16) |
                                ((swizzle_mode & 0x1FU) << 20) |
                                ((rsrc_type & 0xFU) << 28);
    img->word4_depth_pitch    = 0;

    return MaterializeRawConsoleDescriptorInPlace(guest_descriptor_dest_64b);
}

uint32_t Rdna2DescriptorMaterializer::MaterializeRawConsoleDescriptorInPlace(
    void* guest_descriptor_64b) {

    if (!guest_descriptor_64b) return 0;

    auto* raw_img = static_cast<Rdna2ImageDescriptor64*>(guest_descriptor_64b);

    if (raw_img->scarlett_magic == kScarlettDescriptorMagic && raw_img->host_bindless_index != 0) {
        return raw_img->host_bindless_index;
    }

    const DecodedRdna2Descriptor decoded = DecodeRawDescriptor(guest_descriptor_64b);
    const uint64_t hw_hash = HashRdna2HwWords(guest_descriptor_64b);

    uint32_t bindless_idx = 0;
    {
        std::scoped_lock lock(cache_mtx_);
        if (auto it = descriptor_hash_cache_.find(hw_hash); it != descriptor_hash_cache_.end()) {
            bindless_idx = it->second;
        } else {
            D3D12_CPU_DESCRIPTOR_HANDLE cpu_handle{};
            bindless_idx = gx12_ctx_ ? gx12_ctx_->AllocateBindlessSrvSlot(&cpu_handle)
                                     : static_cast<uint32_t>(descriptor_hash_cache_.size() + 1);
            descriptor_hash_cache_.emplace(hw_hash, bindless_idx);
        }
    }

    raw_img->scarlett_magic      = kScarlettDescriptorMagic;
    raw_img->host_bindless_index = bindless_idx;
    raw_img->decoded_gpu_va      = decoded.base_gpu_va;
    raw_img->decoded_dxgi_format = static_cast<uint32_t>(decoded.dxgi_format);
    raw_img->decoded_swizzle_mode= decoded.swizzle_mode;

    std::fprintf(stdout,
        "[RDNA2_DESC] Materialized %s Descriptor -> BindlessIdx=%u | GPU_VA=0x%012llX | %ux%ux%u (Mips:%u) | DXGI_FMT=%u | Swizzle=%u\n",
        decoded.is_buffer ? "V# Buffer" : "T# Image",
        bindless_idx,
        static_cast<unsigned long long>(decoded.base_gpu_va),
        decoded.width, decoded.height, decoded.depth_or_array_size,
        decoded.mip_levels,
        static_cast<uint32_t>(decoded.dxgi_format),
        decoded.swizzle_mode);

    return bindless_idx;
}

DecodedRdna2Sampler Rdna2DescriptorMaterializer::DecodeRawSampler(
    const void* guest_sampler_16b) noexcept {

    DecodedRdna2Sampler out{};
    if (!guest_sampler_16b) return out;

    const auto* samp = static_cast<const Rdna2SamplerDescriptor16*>(guest_sampler_16b);

    out.clamp_x = static_cast<Rdna2ClampMode>((samp->word0_clamp_aniso >> 0) & 0x7U);
    out.clamp_y = static_cast<Rdna2ClampMode>((samp->word0_clamp_aniso >> 3) & 0x7U);
    out.clamp_z = static_cast<Rdna2ClampMode>((samp->word0_clamp_aniso >> 6) & 0x7U);

    const uint32_t aniso_log2 = (samp->word0_clamp_aniso >> 9) & 0x7U;
    out.max_anisotropy = 1U << (aniso_log2 > 4U ? 4U : aniso_log2);

    const uint32_t min_lod_u4_8 = (samp->word1_lod_bounds >> 0) & 0xFFFU;
    const uint32_t max_lod_u4_8 = (samp->word1_lod_bounds >> 12) & 0xFFFU;
    out.min_lod = static_cast<float>(min_lod_u4_8) / 256.0f;
    out.max_lod = static_cast<float>(max_lod_u4_8) / 256.0f;

    int16_t bias_s6_8 = static_cast<int16_t>((samp->word2_LodBiasFilter & 0x3FFFU) << 2) >> 2;
    out.mip_lod_bias = static_cast<float>(bias_s6_8) / 256.0f;

    out.mag_filter = static_cast<Rdna2XyFilter>((samp->word2_LodBiasFilter >> 14) & 0x3U);
    out.min_filter = static_cast<Rdna2XyFilter>((samp->word2_LodBiasFilter >> 16) & 0x3U);
    out.mip_filter = static_cast<Rdna2ZFilter>((samp->word2_LodBiasFilter >> 20) & 0x3U);

    if ((samp->word3_bindless_stamp & 0xFFFFU) == kScarlettSamplerMagic16) {
        out.host_sampler_index = samp->word3_bindless_stamp >> 16;
    }

    return out;
}

uint32_t Rdna2DescriptorMaterializer::MaterializeRawSamplerInPlace(void* guest_sampler_16b) {
    if (!guest_sampler_16b) return 0;

    auto* raw_samp = static_cast<Rdna2SamplerDescriptor16*>(guest_sampler_16b);
    if ((raw_samp->word3_bindless_stamp & 0xFFFFU) == kScarlettSamplerMagic16 &&
        (raw_samp->word3_bindless_stamp >> 16) != 0) {
        return raw_samp->word3_bindless_stamp >> 16;
    }

    const DecodedRdna2Sampler decoded = DecodeRawSampler(guest_sampler_16b);
    const uint64_t hash = (static_cast<uint64_t>(raw_samp->word0_clamp_aniso) << 32) |
                          static_cast<uint64_t>(raw_samp->word1_lod_bounds ^ raw_samp->word2_LodBiasFilter);

    uint32_t sampler_idx = 0;
    {
        std::scoped_lock lock(cache_mtx_);
        if (auto it = sampler_hash_cache_.find(hash); it != sampler_hash_cache_.end()) {
            sampler_idx = it->second;
        } else {
            sampler_idx = static_cast<uint32_t>(sampler_hash_cache_.size() + 1);
            sampler_hash_cache_.emplace(hash, sampler_idx);
        }
    }

    raw_samp->word3_bindless_stamp = static_cast<uint32_t>(kScarlettSamplerMagic16) |
                                     (sampler_idx << 16);

    std::fprintf(stdout,
        "[RDNA2_SAMP] Materialized S# Sampler -> SamplerHeapIdx=%u | Aniso=%ux | LOD=[%.1f..%.1f] | Bias=%.2f\n",
        sampler_idx, decoded.max_anisotropy, decoded.min_lod, decoded.max_lod, decoded.mip_lod_bias);

    return sampler_idx;
}

}