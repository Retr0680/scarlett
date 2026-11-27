#pragma once
#include "scarlett/win32_compat.hpp"
#include "scarlett/d3d12_compat.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace scarlett::gx12 {

enum class Rdna2ResourceType : uint8_t {
    Buffer         = 0,
    Tex1D          = 8,
    Tex2D          = 9,
    Tex3D          = 10,
    TexCube        = 11,
    Tex1DArray     = 12,
    Tex2DArray     = 13,
    Tex2DMsaa      = 14,
    Tex2DMsaaArray = 15
};

enum class Rdna2ImgDataFormat : uint8_t {
    Invalid            = 0,
    Format_8           = 1,
    Format_16          = 2,
    Format_8_8         = 3,
    Format_32          = 4,
    Format_16_16       = 5,
    Format_10_11_11    = 6,
    Format_11_11_10    = 7,
    Format_10_10_10_2  = 8,
    Format_2_10_10_10  = 9,
    Format_8_8_8_8     = 10,
    Format_32_32       = 11,
    Format_16_16_16_16 = 12,
    Format_32_32_32    = 13,
    Format_32_32_32_32 = 14,
    Format_5_6_5       = 16,
    Format_1_5_5_5     = 17,
    Format_5_5_5_1     = 18,
    Format_4_4_4_4     = 19,
    Format_8_24        = 20,
    Format_24_8        = 21,
    Format_X24_8_32    = 22,
    Format_Bc1         = 32,
    Format_Bc2         = 33,
    Format_Bc3         = 34,
    Format_Bc4         = 35,
    Format_Bc5         = 36,
    Format_Bc6         = 37,
    Format_Bc7         = 38
};

enum class Rdna2ImgNumFormat : uint8_t {
    Unorm   = 0,
    Snorm   = 1,
    Uscaled = 2,
    Sscaled = 3,
    Uint    = 4,
    Sint    = 5,
    Srgb    = 6,
    Float   = 7
};

enum class Rdna2ChannelSwizzle : uint8_t {
    Zero = 0,
    One  = 1,
    R    = 4,
    G    = 5,
    B    = 6,
    A    = 7
};

// -----------------------------------------------------------------------------
// GFX10.3 S# (SQ_IMG_SAMP_WORD0..3) 16-Byte Hardware Sampler State
// -----------------------------------------------------------------------------
enum class Rdna2ClampMode : uint8_t {
    Wrap             = 0,
    Mirror           = 1,
    ClampLastTexel   = 2,
    MirrorOnceLast   = 3,
    ClampHalfBorder  = 4,
    MirrorOnceHalf   = 5,
    ClampBorder      = 6,
    MirrorOnceBorder = 7
};

enum class Rdna2XyFilter : uint8_t {
    Point       = 0,
    Bilinear    = 1,
    AnisoPoint  = 2,
    AnisoLinear = 3
};

enum class Rdna2ZFilter : uint8_t {
    None   = 0,
    Point  = 1,
    Linear = 2
};

struct alignas(16) Rdna2SamplerDescriptor16 {
    uint32_t word0_clamp_aniso;    // [2:0] clamp_x, [5:3] clamp_y, [8:6] clamp_z, [11:9] max_aniso_ratio, [14:12] depth_compare_func
    uint32_t word1_lod_bounds;     // [11:0] min_lod (U4.8), [23:12] max_lod (U4.8), [27:24] perf_mip
    uint32_t word2_LodBiasFilter;  // [13:0] lod_bias (S6.8), [15:14] xy_mag_filter, [17:16] xy_min_filter, [19:18] z_filter, [21:20] mip_filter
    uint32_t word3_bindless_stamp; // [15:0] 'SM' (0x534D), [31:16] Host SamplerDescriptorHeap Index
};
static_assert(sizeof(Rdna2SamplerDescriptor16) == 16, "RDNA2 S# Sampler Descriptor must be 16 bytes");

struct DecodedRdna2Sampler {
    Rdna2ClampMode clamp_x = Rdna2ClampMode::Wrap;
    Rdna2ClampMode clamp_y = Rdna2ClampMode::Wrap;
    Rdna2ClampMode clamp_z = Rdna2ClampMode::Wrap;
    uint32_t       max_anisotropy = 1;
    Rdna2XyFilter  mag_filter = Rdna2XyFilter::Bilinear;
    Rdna2XyFilter  min_filter = Rdna2XyFilter::Bilinear;
    Rdna2ZFilter   mip_filter = Rdna2ZFilter::Linear;
    float          min_lod    = 0.0f;
    float          max_lod    = 16.0f;
    float          mip_lod_bias = 0.0f;
    uint32_t       host_sampler_index = 0;
};

struct alignas(32) Rdna2BufferDescriptor32 {
    uint32_t word0_base_lo;
    uint32_t word1_base_hi_stride;
    uint32_t word2_num_records;
    uint32_t word3_flags_format;
    uint32_t scarlett_magic;
    uint32_t host_bindless_index;
    uint64_t decoded_gpu_va;
};
static_assert(sizeof(Rdna2BufferDescriptor32) == 32, "RDNA2 V# Buffer Descriptor must be 32 bytes");

struct alignas(64) Rdna2ImageDescriptor64 {
    uint32_t word0_base_256b_lo;
    uint32_t word1_base_hi_format;
    uint32_t word2_width_height;
    uint32_t word3_swizzle_type;
    uint32_t word4_depth_pitch;
    uint32_t word5_array_msaa;
    uint32_t word6_min_lod_meta;
    uint32_t word7_meta_addr_hi;
    uint32_t scarlett_magic;
    uint32_t host_bindless_index;
    uint64_t decoded_gpu_va;
    uint32_t decoded_dxgi_format;
    uint32_t decoded_swizzle_mode;
    uint32_t reserved_pad[2];
};
static_assert(sizeof(Rdna2ImageDescriptor64) == 64, "RDNA2 T# Image Descriptor must be 64 bytes");

struct DecodedRdna2Descriptor {
    bool                 is_buffer           = false;
    Rdna2ResourceType    resource_type       = Rdna2ResourceType::Tex2D;
    uint64_t             base_gpu_va         = 0;
    uint32_t             width               = 1;
    uint32_t             height              = 1;
    uint32_t             depth_or_array_size = 1;
    uint32_t             mip_levels          = 1;
    uint32_t             base_mip_level      = 0;
    uint32_t             byte_stride         = 0;
    uint32_t             num_records         = 0;
    uint8_t              swizzle_mode        = 0;
    Rdna2ImgDataFormat   data_format         = Rdna2ImgDataFormat::Format_8_8_8_8;
    Rdna2ImgNumFormat    num_format          = Rdna2ImgNumFormat::Unorm;
    DXGI_FORMAT          dxgi_format         = DXGI_FORMAT_R8G8B8A8_UNORM;
    uint32_t             d3d12_shader_4_comp = 0x1688;
};

class Rdna2DescriptorMaterializer {
public:
    explicit Rdna2DescriptorMaterializer(Gx12Context* gx12_ctx) noexcept;

    static DecodedRdna2Descriptor DecodeRawDescriptor(const void* guest_descriptor_64b) noexcept;
    static DecodedRdna2Sampler    DecodeRawSampler(const void* guest_sampler_16b) noexcept;

    static DXGI_FORMAT TranslateFormatToDxgi(Rdna2ImgDataFormat dfmt, Rdna2ImgNumFormat nfmt) noexcept;
    static void TranslateDxgiToRdna2Format(DXGI_FORMAT dxgi_fmt, Rdna2ImgDataFormat* out_dfmt, Rdna2ImgNumFormat* out_nfmt) noexcept;
    static uint32_t TranslateSwizzleToD3D12(uint32_t dst_sel_12b) noexcept;

    uint32_t MaterializeSrvInGuestMemory(
        ID3D12Resource* resource,
        const D3D12_SHADER_RESOURCE_VIEW_DESC* srv_desc,
        void* guest_descriptor_dest_64b);

    uint32_t MaterializeRawConsoleDescriptorInPlace(void* guest_descriptor_64b);
    uint32_t MaterializeRawSamplerInPlace(void* guest_sampler_16b);

private:
    Gx12Context* gx12_ctx_;
    std::mutex   cache_mtx_;
    std::unordered_map<uint64_t, uint32_t> descriptor_hash_cache_;
    std::unordered_map<uint64_t, uint32_t> sampler_hash_cache_;
};

}