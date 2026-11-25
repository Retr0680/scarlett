#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <sstream>

namespace scarlett::shader_lifter {

// Lifts raw RDNA2 cross-lane instructions to standard SM 6.0+ Wave Intrinsics
std::string LiftWaveLaneIntrinsics(
    uint16_t opcode,
    uint32_t vdst,
    uint32_t vsrc0,
    uint32_t ssrc1) noexcept {

    std::ostringstream ss;

    switch (opcode) {
        case 0x18F: { // GCN v_readlane_b32
            ss << "            // [WAVE_LIFT] Lifted v_readlane_b32\n"
               << "            v[" << vdst << "] = WaveReadLaneAt(v[" << vsrc0 << "], s[" << ssrc1 << "]);\n";
            break;
        }
        case 0x190: { // GCN v_writelane_b32
            ss << "            // [WAVE_LIFT] Lifted v_writelane_b32\n"
               << "            if (WaveGetLaneIndex() == s[" << ssrc1 << "]) {\n"
               << "                v[" << vdst << "] = v[" << vsrc0 << "];\n"
               << "            }\n";
            break;
        }
        default:
            break;
    }

    return ss.str();
}

}