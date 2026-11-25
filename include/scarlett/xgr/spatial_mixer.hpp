#pragma once
#include <cstdint>
#include <vector>

namespace scarlett::xgr {

struct SpatialAudioEmitter {
    float x;
    float y;
    float z;
    float gain;
    float rolloff_factor;
};

class SpatialAudioMixer {
public:
    // Performs distance-attenuation panning calculations for a 3D sound source
    static void MixEmitterToStereo(
        const float* src_samples,
        size_t sample_count,
        const SpatialAudioEmitter& emitter,
        float listener_x, float listener_y, float listener_z,
        float* dst_left, float* dst_right) noexcept;
};

}