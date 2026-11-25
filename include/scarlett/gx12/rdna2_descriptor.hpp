#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <cstdint>
#include <expected>
#include <unordered_map>
#include <mutex>

namespace scarlett::gx12 {

// Exact RDNA2 (GFX10.3 / Scarlett) SQ_BUF_RSRC_WORD0..3 (16 bytes + 16 bytes Xbox padding = 32 bytes)
struct Rdna2BufferDescriptor {
    uint64_t base_address : 48; // [47:0] Byte-aligned GPU virtual address
    uint64_t stride       : 14; // [61:48] Byte stride (0 for raw ByteAddressBuffer)
    uint64_t swizzle_en   : 1;  // [62]
    uint64_t              : 1;  // [63]
    uint32_t num_records;       // WORD2: Size in bytes (if stride==0) or element count
    uint32_t dst_sel_x    : 3;  // WORD3 [2:0]
    uint32_t dst_sel_y    : 3;  // [5:3]
    uint32_t dst_sel_z    : 3;  // [8:6]
    uint32_t dst_sel_w    : 3;  // [11:9]
    uint32_t num_format   : 3;  // [14:12]
    uint32_t data_format  : 4;  // [18:15]
    uint32_t              : 13; // [31:19]

    // Clean-Room Tag embedded in trailing 16-byte Xbox software extension region:
    uint32_t hle_magic;         // 0x53434152 ('SCAR')
    uint32_t bindless_srv_idx;  // Index into Host 1M SM 6.6 ResourceDescriptorHeap
    uint32_t bindless_uav_idx;  // Index into Host 1M SM 6.6 ResourceDescriptorHeap (UAV)
    uint32_t reserved;
};
static_assert(sizeof(Rdna2BufferDescriptor) == 32, "Rdna2BufferDescriptor must be 32 bytes");

// Exact RDNA2 (GFX10.3 / Scarlett) SQ_IMG_RSRC_WORD0..7 (32 bytes HW + 32 bytes Xbox = 64 bytes)
struct Rdna2ImageDescriptor {
    // WORD0 & WORD1
    uint64_t base_address_256b : 40; // [39:0] Address >> 8 (256-byte aligned)
    uint64_t max_mip           : 4;  // [43:40]
    uint64_t min_lod_hi        : 4;  // [47:44]
    uint64_t data_format       : 6;  // [53:48] RDNA2 IMG_DATA_FORMAT
    uint64_t num_format        : 4;  // [57:54] RDNA2 IMG_NUM_FORMAT
    uint64_t                   : 1;  // [58]
    uint64_t compression_en    : 1;  // [59] DCC enabled
    uint64_t meta_pipe_aligned : 1;  // [60]
    uint64_t                   : 3;  // [63:61]

    // WORD2
    uint32_t width_lo          : 2;  // [1:0]  Width bits [1:0] ( rest in WORD1/WORD2 )
    uint32_t width_hi          : 12; // [13:2] (Width - 1) total 14 bits (up to 16384)
    uint32_t height            : 14; // [27:14] (Height - 1) up to 16384
    uint32_t                   : 4;  // [31:28]

    // WORD3
    uint32_t dst_sel_x         : 3;  // [2:0]
    uint32_t dst_sel_y         : 3;  // [5:3]
    uint32_t dst_sel_z         : 3;  // [8:6]
    uint32_t dst_sel_w         : 3;  // [11:9]
    uint32_t base_level        : 4;  // [15:12]
    uint32_t last_level        : 4;  // [19:16]
    uint32_t swizzle_mode      : 5;  // [24:20] Tile Swizzle Mode
    uint32_t bc_swizzle        : 3;  // [27:25]
    uint32_t rsrc_type         : 4;  // [31:28] 8=1D, 9=2D, 10=3D, 11=Cube, 13=2D_Array

    // WORD4 & WORD5
    uint32_t depth             : 13; // [12:0] (Depth - 1) or Array Slice Count - 1
    uint32_t base_array        : 13; // [25:13]
    uint32_t                   : 6;
    uint32_t word5;

    // WORD6 & WORD7 (Metadata / DCC address)
    uint64_t meta_data_addr_256b;

    // Clean-Room Tag embedded in trailing 32-byte Xbox software extension region (+32 bytes):
    uint32_t hle_magic;              // +0x20: 0x53434152 ('SCAR')
    uint32_t bindless_srv_idx;       // +0x24: Host SM 6.6 ResourceDescriptorHeap SRV index
    uint32_t bindless_uav_idx;       // +0x28: Host SM 6.6 ResourceDescriptorHeap UAV index
    uint32_t dxgi_format;            // +0x2C: Translated DXGI_FORMAT
    uint64_t guest_base_va;          // +0x30: Full 64-bit Guest Unified VA
    uint64_t reserved_pad;           // +0x38
};
static_assert(sizeof(Rdna2ImageDescriptor) == 64, "Rdna2ImageDescriptor must be 64 bytes");

class Rdna2DescriptorMaterializer {
public:
    explicit Rdna2DescriptorMaterializer(Gx12Context* ctx) : ctx_(ctx) {}

    // Translates RDNA2 IMG_DATA_FORMAT + IMG_NUM_FORMAT to standard DXGI_FORMAT
    static DXGI_FORMAT TranslateRdna2Format(uint32_t img_data_fmt, uint32_t img_num_fmt) noexcept;

    // Materializes a Host D3D12 SRV inside the 1M Bindless Heap and stamps the index at +0x24
    // inside the guest's 64-byte descriptor in MEM_GRAPHICS so any guest memcpy preserves it.
    uint32_t MaterializeImageSrvInPlace(Rdna2ImageDescriptor* guest_desc);

    uint32_t MaterializeBufferSrvInPlace(Rdna2BufferDescriptor* guest_desc);

private:
    Gx12Context* ctx_;
    std::mutex   cache_mtx_;
    std::unordered_map<uint64_t, ComPtr<ID3D12Resource>> materialized_textures_;
};

}