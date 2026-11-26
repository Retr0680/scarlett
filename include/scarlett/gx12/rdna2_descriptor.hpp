#pragma once
#include "scarlett/d3d12_compat.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace scarlett::gx12 {

// -----------------------------------------------------------------------------
// 1. AMD RDNA2 (GFX10.3) Hardware Image & Buffer Descriptor Bitfield Definitions
// -----------------------------------------------------------------------------
enum class Rdna2ImgDataFormat : uint8_t {
    Invalid             = 0,
    Format_8            = 1,
    Format_16           = 2,
    Format_8_8          = 3,
    Format_32           = 4,
    Format_16_16        = 5,
    Format_10_11_11     = 6,
    Format_11_11_10     = 7,
    Format_10_10_10_2   = 8,
    Format_2_10_10_10   = 9,
    Format_8_8_8_8      = 10,
    Format_32_32        = 11,
    Format_16_16_16_16  = 12,
    Format_32_32_32     = 13,
    Format_32_32_32_32  = 14,
    Format_5_6_5        = 16,
    Format_1_5_5_5      = 17,
    Format_5_5_5_1      = 18,
    Format_4_4_4_4      = 19,
    Format_8_24         = 20,
    Format_24_8         = 21,
    Format_X24_8_32     = 22,
    Format_Bc1          = 35,
    Format_Bc2          = 36,
    Format_Bc3          = 37,
    Format_Bc4          = 38,
    Format_Bc5          = 39,
    Format_Bc6          = 40,
    Format_Bc7          = 41
};

enum class Rdna2ImgNumFormat : uint8_t {
    Unorm   = 0,
    Snorm   = 1,
    Uscaled = 2,
    Sscaled = 3,
    Uint    = 4,
    Sint    = 5,
    Float   = 7,
    Srgb    = 9
};

enum class Rdna2ResourceType : uint8_t {
    Buffer        = 0,
    Tex1D         = 8,
    Tex2D         = 9,
    Tex3D         = 10,
    TexCube       = 11,
    Tex1DArray    = 12,
    Tex2DArray    = 13,
    Tex2DMsaa     = 14,
    Tex2DMsaaArray= 15
};

enum class Rdna2ChannelSwizzle : uint8_t {
    Zero = 0,
    One  = 1,
    R    = 4,
    G    = 5,
    B    = 6,
    A    = 7
};

#pragma pack(push, 1)
// 32-Byte Hardware Buffer Descriptor (V# / SQ_BUF_RSRC_WORD0..3) + 32-Byte Scarlett Sideband
struct Rdna2BufferDescriptor64 {
    uint32_t word0_base_lo;        // [31:0]  Base address bits [31:0]
    uint32_t word1_base_hi_stride; // [15:0]  Base address bits [47:32], [29:16] Stride (14b), [30] CacheSwizzle, [31] SwizzleEnable
    uint32_t word2_num_records;    // [31:0]  NumRecords (byte size or element count on GFX10)
    uint32_t word3_flags;          // [11:0]  DstSel, [14:12] NumFormat, [20:15] DataFormat, [31:28] Type (0 = Buffer)
    uint32_t reserved_hw[4];       // Padding to 32 bytes
    uint32_t scarlett_magic;       // +0x20: 'SCRL' (0x5343524C)
    uint32_t host_bindless_index;  // +0x24: Host SM 6.6 ResourceDescriptorHeap index!
    uint64_t decoded_gpu_va;       // +0x28: Full 48-bit GPU VA
    uint64_t reserved_sideband[2]; // +0x30..+0x3F
};
static_assert(sizeof(Rdna2BufferDescriptor64) == 64, "Rdna2BufferDescriptor64 must be 64 bytes");

// 64-Byte Hardware Image Descriptor (T# / SQ_IMG_RSRC_WORD0..7 + Scarlett Bindless Stamp at +0x24)
struct Rdna2ImageDescriptor64 {
    uint32_t word0_base_256b_lo;   // [31:0]  256-byte aligned base address bits [39:8]
    uint32_t word1_base_hi_format; // [7:0]   Base address bits [47:40], [19:8] MinLod, [25:20] DataFormat(6b), [29:26] NumFormat(4b)
    uint32_t word2_width_height;   // [13:0]  Width[1:0] or Width-1, [27:14] Height-1 (14b)
    uint32_t word3_swizzle_type;   // [2:0] DstSelX, [5:3] DstSelY, [8:6] DstSelZ, [11:9] DstSelW, [15:12] BaseLevel, [19:16] LastLevel, [24:20] SwizzleMode(5b), [31:28] Type(4b)
    uint32_t word4_depth_pitch;    // [12:0]  Depth-1 / ArrayPitch (13b), [29:16] BaseArray (14b)
    uint32_t word5_array_maa;      // [12:0]  ArrayPitch / MaxMip
    uint32_t word6_meta_lo;        // [31:0]  DCC / Metadata state
    uint32_t word7_meta_addr_hi;   // [31:0]  Metadata base address high
    uint32_t scarlett_magic;       // +0x20 (WORD8): 'SCRL' (0x5343524C)
    uint32_t host_bindless_index;  // +0x24 (WORD9): Host SM 6.6 ResourceDescriptorHeap index!
    uint64_t decoded_gpu_va;       // +0x28: Full 48-bit GPU VA
    uint32_t decoded_dxgi_format;  // +0x30: Translated DXGI_FORMAT
    uint32_t decoded_swizzle_mode; // +0x34: RDNA2 5-bit ADDR_SW_* mode
    uint64_t reserved_pad;         // +0x38..+0x3F
};
static_assert(sizeof(Rdna2ImageDescriptor64) == 64, "Rdna2ImageDescriptor64 must be 64 bytes");
static_assert(offsetof(Rdna2ImageDescriptor64, host_bindless_index) == 0x24,
              "Bindless index stamp must sit strictly at byte offset +0x24");
#pragma pack(pop)

// Decoded logical representation of either an RDNA2 T# or V# descriptor
struct DecodedRdna2Descriptor {
    bool                is_buffer           = false;
    uint64_t            base_gpu_va         = 0;
    uint32_t            width               = 1;
    uint32_t            height              = 1;
    uint32_t            depth_or_array_size = 1;
    uint32_t            base_mip_level      = 0;
    uint32_t            mip_levels          = 1;
    uint32_t            byte_stride         = 0;
    uint32_t            num_records         = 0;
    uint8_t             swizzle_mode        = 0;
    Rdna2ResourceType   resource_type       = Rdna2ResourceType::Tex2D;
    Rdna2ImgDataFormat  data_format         = Rdna2ImgDataFormat::Invalid;
    Rdna2ImgNumFormat   num_format          = Rdna2ImgNumFormat::Unorm;
    DXGI_FORMAT         dxgi_format         = DXGI_FORMAT_UNKNOWN;
    uint32_t            d3d12_shader_4_comp = D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING;
};

class Rdna2DescriptorMaterializer {
public:
    explicit Rdna2DescriptorMaterializer(Gx12Context* gx12_ctx) noexcept;

    // Decode raw 64-byte guest memory block containing SQ_IMG_RSRC_WORD0..7 or SQ_BUF_RSRC_WORD0..3
    static DecodedRdna2Descriptor DecodeRawDescriptor(const void* guest_descriptor_64b) noexcept;

    // Encode a guest D3D12_SHADER_RESOURCE_VIEW_DESC + ID3D12Resource into a 64B RDNA2 hardware descriptor
    // and materialize a host bindless index at offset +0x24
    uint32_t MaterializeSrvInGuestMemory(
        ID3D12Resource* resource,
        const D3D12_SHADER_RESOURCE_VIEW_DESC* srv_desc,
        void* guest_descriptor_dest_64b);

    // Materialize a raw console-written 64B RDNA2 descriptor in-place, stamping +0x24 with the bindless index
    uint32_t MaterializeRawConsoleDescriptorInPlace(void* guest_descriptor_64b);

    // Translate RDNA2 (6-bit DataFormat, 4-bit NumFormat) pair -> DXGI_FORMAT
    static DXGI_FORMAT TranslateFormatToDxgi(Rdna2ImgDataFormat dfmt, Rdna2ImgNumFormat nfmt) noexcept;

    // Reverse-translate DXGI_FORMAT -> RDNA2 (DataFormat, NumFormat) pair
    static void TranslateDxgiToRdna2Format(
        DXGI_FORMAT dxgi_fmt, Rdna2ImgDataFormat* out_dfmt, Rdna2ImgNumFormat* out_nfmt) noexcept;

    // Translate RDNA2 12-bit DST_SEL_XYZW swizzle mask -> D3D12_SHADER_4_COMPONENT_MAPPING
    static uint32_t TranslateSwizzleToD3D12(uint32_t dst_sel_12b) noexcept;

private:
    Gx12Context*                        gx12_ctx_ = nullptr;
    std::mutex                          cache_mtx_;
    std::unordered_map<uint64_t, uint32_t> descriptor_hash_cache_;
};

}