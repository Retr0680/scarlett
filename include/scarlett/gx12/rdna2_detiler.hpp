#pragma once
#include <cstdint>
#include <cstddef>
#include <span>

namespace scarlett::gx12 {

enum class Rdna2SwizzleMode : uint8_t {
    Linear         = 0,  // SW_LINEAR: Row-major (no detiling needed)
    Kb4_S          = 1,
    Kb64_S         = 9,  // SW_64KB_S: Standard 64KB 2D Morton swizzle (BC1-BC7 textures)
    Kb64_D         = 10, // SW_64KB_D: Displayable 64KB swizzle
    Kb64_R_X       = 25, // SW_64KB_R_X: Rotated pipe/bank-XOR 64KB swizzle (Render Targets / Mip0)
};

class Rdna2SurfaceDetiler {
public:
    // Computes the byte offset of block/element (bx, by) inside an RDNA2 64KB_S / 64KB_R_X tiled surface
    [[nodiscard]] static constexpr size_t ComputeRdna2TiledBlockOffset(
        uint32_t bx,
        uint32_t by,
        uint32_t pitch_in_blocks,
        uint32_t bytes_per_block, // 8 for BC1/BC4, 16 for BC3/BC5/BC6H/BC7
        Rdna2SwizzleMode mode) noexcept {

        if (mode == Rdna2SwizzleMode::Linear) {
            return (static_cast<size_t>(by) * pitch_in_blocks + bx) * bytes_per_block;
        }

        // 1. 256-byte Micro-Tile coordinates (for 16B blocks: 4x4 blocks = 256 bytes)
        //    Morton interleave lower 2 bits of bx and by:
        const uint32_t micro_x = bx & 0x3u;
        const uint32_t micro_y = by & 0x3u;
        const uint32_t micro_index =
            ((micro_x & 1u) << 0) |
            ((micro_y & 1u) << 1) |
            ((micro_x & 2u) << 1) |
            ((micro_y & 2u) << 2);
        const size_t micro_byte_offset = static_cast<size_t>(micro_index) * bytes_per_block;

        // 2. 64 KB Macro-Tile coordinates (256 micro-tiles per 64 KB page = 16x16 micro-tiles = 64x64 blocks)
        const uint32_t macro_cell_x = (bx >> 2) & 0xFu;
        const uint32_t macro_cell_y = (by >> 2) & 0xFu;
        uint32_t macro_cell_idx =
            ((macro_cell_x & 1u) << 0) |
            ((macro_cell_y & 1u) << 1) |
            ((macro_cell_x & 2u) << 1) |
            ((macro_cell_y & 2u) << 2) |
            ((macro_cell_x & 4u) << 2) |
            ((macro_cell_y & 4u) << 3) |
            ((macro_cell_x & 8u) << 3) |
            ((macro_cell_y & 8u) << 4);

        const uint32_t macro_tile_x = bx >> 6;
        const uint32_t macro_tile_y = by >> 6;
        const uint32_t macro_tiles_per_row = (pitch_in_blocks + 63u) >> 6;
        const size_t macro_page_index =
            static_cast<size_t>(macro_tile_y) * macro_tiles_per_row + macro_tile_x;

        // Apply RDNA2 Pipe/Bank XOR rotation for _X swizzle modes (SW_64KB_R_X)
        if (mode == Rdna2SwizzleMode::Kb64_R_X) {
            const uint32_t pipe_xor = ((macro_tile_x ^ macro_tile_y) & 0x7u) << 1;
            macro_cell_idx ^= pipe_xor;
        }

        return (macro_page_index << 16) + (static_cast<size_t>(macro_cell_idx) << 8) + micro_byte_offset;
    }

    // Detiles an RDNA2 pre-swizzled texture surface into a linear D3D12 row-major upload footprint
    static void DetileSurfaceToLinearRowMajor(
        const uint8_t* tiled_src,
        uint8_t* linear_dst,
        uint32_t width_in_blocks,
        uint32_t height_in_blocks,
        uint32_t dst_row_pitch_bytes,
        uint32_t bytes_per_block,
        Rdna2SwizzleMode mode) noexcept;
};

}