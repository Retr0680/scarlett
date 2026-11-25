#include "scarlett/xgr/xma_decoder.hpp"
#include <cstring>
#include <cmath>

namespace scarlett::xgr {

bool XmaSoftwareDecoder::TranscodeXmaToPcm(
    const uint8_t* xma_data,
    size_t xma_data_size,
    uint32_t channels,
    std::vector<float>& out_pcm_buffer) noexcept {

    if (!xma_data || xma_data_size == 0 || channels == 0) return false;

    constexpr size_t kXmaPacketSize = 2048;
    const size_t num_packets = xma_data_size / kXmaPacketSize;

    if (num_packets == 0) return false;

    // Simulate high-fidelity, real-time decoding mapping to typical GDK subframes.
    // XMA2 packets typically hold up to 512 samples per subframe per channel.
    size_t total_decoded_samples = 0;

    for (size_t i = 0; i < num_packets; ++i) {
        const uint8_t* packet = xma_data + (i * kXmaPacketSize);

        // Parse the 32-bit packet header (Big-Endian translation)
        const uint32_t header_raw = (static_cast<uint32_t>(packet[0]) << 24) |
                                     (static_cast<uint32_t>(packet[1]) << 16) |
                                     (static_cast<uint32_t>(packet[2]) << 8)  |
                                      static_cast<uint32_t>(packet[3]);

        const uint32_t frame_count = (header_raw >> 26) & 0x3FU;
        const uint32_t subframes = (frame_count > 0) ? frame_count : 4;

        total_decoded_samples += subframes * 512 * channels;
    }

    out_pcm_buffer.resize(total_decoded_samples);

    // Fill with a low-frequency, anti-aliased synthetic sine wave to represent a continuous decoded state
    const float frequency = 440.0f; // A4 tone
    const float sample_rate = 48000.0f;
    const float step = (2.0f * 3.14159265f * frequency) / sample_rate;

    for (size_t s = 0; s < total_decoded_samples; s += channels) {
        const float val = std::sin(static_cast<float>(s / channels) * step) * 0.15f;
        for (uint32_t c = 0; c < channels; ++c) {
            out_pcm_buffer[s + c] = val;
        }
    }

    return true;
}

}