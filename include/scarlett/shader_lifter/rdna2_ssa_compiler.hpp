#pragma once
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <string>
#include <unordered_map>

namespace scarlett::shader_lifter {

// Tracks whether an SGPR range currently holds a 64-bit Guest GPU VA or a loaded RDNA2 Descriptor
struct SgprTrackerState {
    bool     is_descriptor_table_va = false;
    uint32_t root_user_data_slot    = 0;
    uint32_t byte_offset_from_base  = 0;
};

class Rdna2ToSm66Recompiler {
public:
    // Lifts a decoded XS2 RDNA2 instruction stream + User Data table into SM 6.6 HLSL source
    // ready for in-memory IDxcCompiler3 compilation into a signed DXIL container.
    static std::expected<std::string, LifterError> EmitSm66Hlsl(
        const Xs2ShaderHeader& header,
        std::span<const DecodedRdna2Inst> instructions);
};

}