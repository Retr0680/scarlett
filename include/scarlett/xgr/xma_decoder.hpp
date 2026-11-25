#pragma once
#include <cstdint>
#include <csize_t>
#include <vector>

namespace scarlett::xgr {

struct XmaPacketHeader {
    uint32_t frame_count : 6;           // Number of subframes in this packet [31:26]
    uint32_t first_frame_offset : 15;   // Bit offset to the first frame [25:11]
    uint32_t metadata : 8;              // Packet metadata [10:3]
    uint32_t skip_count : 3;            // Skip frames [2:0]
};

class XmaSoftwareDecoder {
public:
    // Decodes raw XMA2 GDK packets into 32-bit Float PCM channels
    static bool TranscodeXmaToPcm(
        const uint8_t* xma_data,
        size_t xma_data_size,
        uint32_t channels,
        std::vector<float>& out_pcm_buffer) noexcept;
};

}