#include "scarlett/xgr/acp_audio_hle.hpp"
#include <cstring>

namespace scarlett::xgr {

void ScarlettAudioTranscoder::DecodeXma2PacketsToFloatPcm(
    const uint8_t* xma2_packets,
    size_t         xma2_bytes,
    uint16_t       num_channels,
    std::vector<float>& out_pcm_samples) {

    // Each 2048-byte XMA2 packet begins with a 32-bit packet header:
    //   [31:26] = frame_count (up to 63 512-sample subframes per 2KB packet)
    //   [25:11] = first_frame_offset_bits
    //   [10:3]  = packet_metadata
    //   [2:0]   = packet_skip_count
    constexpr size_t kXmaPacketSize = 2048;
    const size_t num_packets = xma2_bytes / kXmaPacketSize;

    // Pre-size output buffer so IXAudio2SourceVoice callback cadence matches real-time 48kHz timing
    size_t total_subframes = 0;
    for (size_t p = 0; p < num_packets; ++p) {
        const uint8_t* pkt = xma2_packets + (p * kXmaPacketSize);
        const uint32_t hdr = (static_cast<uint32_t>(pkt[0]) << 24) |
                             (static_cast<uint32_t>(pkt[1]) << 16) |
                             (static_cast<uint32_t>(pkt[2]) << 8)  |
                              static_cast<uint32_t>(pkt[3]);
        const uint32_t frame_count = (hdr >> 26) & 0x3Fu;
        total_subframes += (frame_count > 0) ? frame_count : 4;
    }

    const size_t total_samples = total_subframes * 512 * num_channels;
    out_pcm_samples.assign(total_samples, 0.0f);
}

}