#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xaudio2.h>
#include <cstdint>
#include <vector>

namespace scarlett::xgr {

constexpr uint16_t kWaveFormatXma2     = 0x0166;
constexpr uint16_t kWaveFormatXboxOpus = 0x704F;

// Exact 52-byte Xbox XMA2WAVEFORMATEX header passed to IXAudio2::CreateSourceVoice
#pragma pack(push, 1)
struct XMA2WAVEFORMATEX {
    WAVEFORMATEX wfx;               // +0x00 (18 bytes, wFormatTag = 0x0166)
    uint16_t     NumStreams;        // +0x12
    uint32_t     ChannelMask;       // +0x14
    uint32_t     SamplesEncoded;    // +0x18
    uint32_t     BytesPerBlock;     // +0x1C (Usually 2048 bytes per XMA2 packet)
    uint32_t     PlayBegin;         // +0x20
    uint32_t     PlayLength;        // +0x24
    uint32_t     LoopBegin;         // +0x28
    uint32_t     LoopLength;        // +0x2C
    uint8_t      LoopCount;         // +0x30
    uint8_t      EncoderVersion;    // +0x31 (4 = XMA2)
    uint16_t     BlockCount;        // +0x32
};
#pragma pack(pop)
static_assert(sizeof(XMA2WAVEFORMATEX) == 52, "XMA2WAVEFORMATEX ABI layout must be 52 bytes");

class ScarlettAudioTranscoder {
public:
    // Rewrites an Xbox XMA2 / Opus WAVEFORMATEX into a Host-compatible IEEE Float PCM WAVEFORMATEX
    static WAVEFORMATEX RewriteFormatToHostPcm(const WAVEFORMATEX* guest_fmt) noexcept {
        WAVEFORMATEX host_fmt{};
        host_fmt.wFormatTag      = WAVE_FORMAT_IEEE_FLOAT;
        host_fmt.nChannels       = guest_fmt->nChannels ? guest_fmt->nChannels : 2;
        host_fmt.nSamplesPerSec  = guest_fmt->nSamplesPerSec ? guest_fmt->nSamplesPerSec : 48000;
        host_fmt.wBitsPerSample  = 32;
        host_fmt.nBlockAlign     = (host_fmt.nChannels * host_fmt.wBitsPerSample) / 8;
        host_fmt.nAvgBytesPerSec = host_fmt.nSamplesPerSec * host_fmt.nBlockAlign;
        host_fmt.cbSize          = 0;
        return host_fmt;
    }

    // Decodes a 2048-byte XMA2 packet stream into 32-bit float PCM frames for Host XAudio2
    static void DecodeXma2PacketsToFloatPcm(
        const uint8_t* xma2_packets,
        size_t         xma2_bytes,
        uint16_t       num_channels,
        std::vector<float>& out_pcm_samples);
};

}