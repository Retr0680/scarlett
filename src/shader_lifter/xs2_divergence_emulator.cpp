#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include <sstream>
#include <cstdio>

namespace scarlett::shader_lifter {

std::string Xs2DivergenceEmulator::MapRegisterToVariable(uint32_t reg_idx, bool is_vector) const {
    char buf[32];
    if (is_vector) {
        std::snprintf(buf, sizeof(buf), "v%u", reg_idx);
    } else {
        std::snprintf(buf, sizeof(buf), "s%u", reg_idx);
    }
    return std::string(buf);
}

std::string Xs2DivergenceEmulator::EmulateDivergence(
    const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) {

    std::ostringstream hlsl;
    hlsl << "void LiftedShaderEntry() {\n";
    hlsl << "    // Base 64-bit Execution Mask (Wave64 Active-lane tracking)\n";
    hlsl << "    uint2 EXEC = uint2(0xFFFFFFFF, 0xFFFFFFFF);\n\n";

    divergence_stack_.clear();

    for (size_t i = 0; i < cfg_blocks.size(); ++i) {
        const auto& block = cfg_blocks[i];
        
        // 1. Check if we have hit a merge (reconvergence) point for the top stack frame
        if (!divergence_stack_.empty() && block->id == divergence_stack_.back().merge_block_id) {
            indent_level_--;
            hlsl << GetIndent() << "} // Reconverge at Block #" << block->id << "\n\n";
            divergence_stack_.pop_back();
        }

        hlsl << GetIndent() << "// Basic Block #" << block->id << " [PC: 0x" 
             << std::hex << block->start_pc << " - 0x" << block->end_pc << std::dec << "]\n";

        for (const auto& inst : block->instructions) {
            // Emulate divergent fork: s_and_saveexec_b64 (usually saves mask to s[4:5], vcc)
            if (inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {
                // Determine target scalar register range index (e.g. s[4] at offset 4)
                uint32_t saved_s_reg = 4; // Default fallback to s[4:5]
                
                // Track dynamic GFX10 opcode fields to extract source variables
                uint32_t src_vcc = 106; // Standard VCC register alias in GFX10.3
                
                hlsl << GetIndent() << "uint2 " << MapRegisterToVariable(saved_s_reg, false) 
                     << "_" << MapRegisterToVariable(saved_s_reg + 1, false) << " = EXEC;\n";
                
                hlsl << GetIndent() << "EXEC = EXEC & " << MapRegisterToVariable(src_vcc, false) << ";\n";
                hlsl << GetIndent() << "if (any(EXEC != 0)) {\n";
                
                // Push onto emulated compiler divergence stack
                DivergentStackFrame frame{};
                frame.saved_exec_reg_idx = saved_s_reg;
                frame.fork_block_id = block->id;
                frame.merge_block_id = block->merge_block_id;
                frame.is_else_path_active = false;
                divergence_stack_.push_back(frame);
                
                indent_level_++;
            }
            // Emulate divergent join/else: s_or_b64 / s_xor_b64 exec, exec, saved_s_reg
            else if (!divergence_stack_.empty() && 
                     inst.disassembly == "s_andn2_b64" && 
                     !divergence_stack_.back().is_else_path_active) {
                
                // Turn the path inside the divergence frame into an 'else' block
                indent_level_--;
                hlsl << GetIndent() << "} else {\n";
                indent_level_++;
                
                uint32_t saved_s_reg = divergence_stack_.back().saved_exec_reg_idx;
                hlsl << GetIndent() << "EXEC = " << MapRegisterToVariable(saved_s_reg, false) 
                     << "_" << MapRegisterToVariable(saved_s_reg + 1, false) << " & ~EXEC;\n";
                
                divergence_stack_.back().is_else_path_active = true;
            }
            // Emit normal scalar/vector instruction stubs
            else if (inst.op_type == Rdna2OpcodeType::Generic) {
                hlsl << GetIndent() << "/* Emulated GFX10 ISA: 0x" << std::hex << inst.raw_bytes << std::dec << " */\n";
            }
            // Terminate program
            else if (inst.op_type == Rdna2OpcodeType::EndProgram) {
                hlsl << GetIndent() << "return;\n";
            }
        }
    }

    // Clean up any remaining unclosed stack frames
    while (!divergence_stack_.empty()) {
        indent_level_--;
        hlsl << GetIndent() << "} // Forced Reconverge on Stack Exit\n";
        divergence_stack_.pop_back();
    }

    hlsl << "}\n";
    return hlsl.str();
}

}