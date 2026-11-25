#include "scarlett/gx12/rdna2_detiler.hpp"
#include <cstring>

namespace scarlett::gx12 {

void Rdna2SurfaceDetiler::DetileSurfaceToLinearRowMajor(
    const uint8_t* tiled_src,
    uint8_t* linear_dst,
    uint32_t width_in_blocks,
    uint32_t height_in_blocks,
    uint32_t dst_row_pitch_bytes,
    uint32_t bytes_per_block,
    Rdna2SwizzleMode mode) noexcept {

    const uint32_t aligned_pitch_blocks = (width_in_blocks + 63u) & ~63u;

    for (uint32_t by = 0; by < height_in_blocks; ++by) {
        uint8_t* dst_row = linear_dst + (static_cast<size_t>(by) * dst_row_pitch_bytes);
        for (uint32_t bx = 0; bx < width_in_blocks; ++bx) {
            const size_t src_off = ComputeRdna2TiledBlockOffset(
                bx, by, aligned_pitch_blocks, bytes_per_block, mode);
            std::memcpy(
                dst_row + (static_cast<size_t>(bx) * bytes_per_block),
                tiled_src + src_off,
                bytes_per_block);
        }
    }
}

}