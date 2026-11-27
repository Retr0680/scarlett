#pragma once
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include <cstdint>
#include <vector>
#include <string>
#include <memory>
#include <unordered_map>

namespace scarlett::shader_lifter {

// Represents a hardware-equivalent divergent branch save state on the stack
struct DivergentStackFrame {
    uint32_t saved_exec_reg_idx = 0; // The scalar register where EXEC was saved (e.g. s[4:5])
    uint32_t fork_block_id = 0;      // The basic block ID where the fork occurred
    uint32_t merge_block_id = 0;     // The targeted basic block ID where paths merge
    bool     is_else_path_active = false;
};

class Xs2DivergenceEmulator {
public:
    Xs2DivergenceEmulator() noexcept = default;

    // Analyzes and transforms GFX10.3 EXEC manipulation sequences inside blocks
    // to output structured HLSL SM 6.6 control structures.
    std::string EmulateDivergence(
        const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks);

    // Lifts decoded RDNA2 Vertex Shader CFG blocks (VOP1/VOP2/EXP) into HLSL LiftedVertexEntry().
    std::string LiftVertexShader(
        const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks);

    // Lifts decoded RDNA2 Pixel Shader CFG blocks (VINTRP/MIMG/VOP/EXP) into HLSL LiftedPixelEntry().
    std::string LiftPixelShader(
        const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks);

    // Wraps lifted RDNA2 HLSL body in a complete SM 6.6 Wave64 compute shader
    // with SGPR/VGPR register banks and bindless descriptor heaps for DXC -> SPIR-V.
    [[nodiscard]] static std::string WrapForSm66Compilation(const std::string& lifted_body);

    // Wraps lifted RDNA2 VS instructions (exp pos0 / exp param0) into SM 6.6 vs_6_6 HLSL.
    [[nodiscard]] static std::string WrapForSm66VertexShader(const std::string& lifted_body);

    // Wraps lifted RDNA2 PS instructions (v_interp / MIMG / exp mrt0) into SM 6.6 ps_6_6 HLSL.
    [[nodiscard]] static std::string WrapForSm66PixelShader(const std::string& lifted_body);

private:
    std::vector<DivergentStackFrame> divergence_stack_;
    uint32_t indent_level_ = 2;

    std::string GetIndent() const noexcept {
        return std::string(indent_level_ * 4, ' ');
}

// Helper to translate scalar/vector GFX10 register indices to variable strings
std::string MapRegisterToVariable(uint32_t reg_idx, bool is_vector) const;
};

} // namespace scarlett::shader_lifter

