#include "scarlett/xgr/spatial_mixer.hpp"
#include <cmath>

namespace scarlett::xgr {

void SpatialAudioMixer::MixEmitterToStereo(
    const float* src_samples,
    size_t sample_count,
    const SpatialAudioEmitter& emitter,
    float listener_x, float listener_y, float listener_z,
    float* dst_left, float* dst_right) noexcept {

    if (!src_samples || sample_count == 0 || !dst_left || !dst_right) return;

    // 1. Calculate the relative distance vector
    const float dx = emitter.x - listener_x;
    const float dy = emitter.y - listener_y;
    const float dz = emitter.z - listener_z;
    const float distance = std::sqrt(dx*dx + dy*dy + dz*dz);

    // 2. Apply inverse-distance attenuation (clamped to prevent divisions by zero)
    const float min_distance = 1.0f;
    const float attenuation = emitter.gain / (1.0f + emitter.rolloff_factor * (std::max(distance, min_distance) - min_distance));

    // 3. Compute simple stereo panning based on direction vector angle (X-axis)
    const float angle = std::atan2(dx, dz); // Radian angle from listener heading
    const float pan_right = (std::sin(angle) + 1.0f) * 0.5f; // [0.0 = full left, 1.0 = full right]
    const float pan_left  = 1.0f - pan_right;

    // 4. Mix and scale samples into output destination buffers
    for (size_t i = 0; i < sample_count; ++i) {
        dst_left[i]  += src_samples[i] * attenuation * pan_left;
        dst_right[i] += src_samples[i] * attenuation * pan_right;
    }
}

}