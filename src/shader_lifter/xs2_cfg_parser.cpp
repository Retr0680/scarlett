#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include <cstdio>
#include <algorithm>

namespace scarlett::shader_lifter {

// -----------------------------------------------------------------------------
// 1. GFX10.3 RDNA2 Instruction Bitfield Decoder Stub
// -----------------------------------------------------------------------------
Rdna2Instruction Xs2CfgParser::DecodeInstruction(
    const uint8_t* raw_rdna2_isa, uint32_t pc, size_t max_bytes) const noexcept {

    Rdna2Instruction inst{};
    inst.pc_offset = pc;

    if (max_bytes < 4) {
        inst.op_type = Rdna2OpcodeType::EndProgram;
        return inst;
    }

    // Load first 32-bit word
    uint32_t word0 = 0;
    std::memcpy(&word0, raw_rdna2_isa + pc, 4);
    inst.raw_bytes = word0;

    // Check if the instruction is a 64-bit encoding (VOP3, etc.)
    // In GFX10, instructions with specific MSB patterns or multi-word prefixes are 64-bit
    const bool is_64 = ((word0 & 0xF0000000U) == 0xD0000000U) || // VOP3
                       ((word0 & 0xFC000000U) == 0xF0000000U) || // SDWA
                       ((word0 & 0xFC000000U) == 0xF4000000U);   // DPP
    
    if (is_64 && max_bytes >= 8) {
        inst.is_64bit = true;
        uint32_t word1 = 0;
        std::memcpy(&word1, raw_rdna2_isa + pc + 4, 4);
        inst.raw_bytes |= (static_cast<uint64_t>(word1) << 32);
    }

    // Parse standard GFX10 SOPP (Scalar Operation Program Control) branches
    // SOPP format is 32-bit: [31:23] = 101111111 (0xBF800000 mask), [22:16] = Opcode, [15:0] = Simm16
    if ((word0 & 0xFF800000U) == 0xBF800000U) {
        const uint32_t op = (word0 >> 16) & 0x7FU;
        const int16_t simm16 = static_cast<int16_t>(word0 & 0xFFFFU);
        const int32_t target = static_cast<int32_t>(pc) + 4 + (simm16 * 4); // SOPP targets are relative dwords from next PC

        switch (op) {
            case 0x00: // s_branch
                inst.op_type = Rdna2OpcodeType::BranchUnconditional;
                inst.target_pc = target;
                inst.disassembly = "s_branch " + std::to_string(target);
                break;

            case 0x01: // s_cbranch_scc0
            case 0x02: // s_cbranch_scc1
            case 0x03: // s_cbranch_vccz
            case 0x04: // s_cbranch_vccnz
            case 0x05: // s_cbranch_execz
            case 0x06: // s_cbranch_execnz
                inst.op_type = Rdna2OpcodeType::BranchConditional;
                inst.target_pc = target;
                inst.disassembly = "s_cbranch_op " + std::to_string(target);
                break;

            case 0x0C: // s_endpgm
                inst.op_type = Rdna2OpcodeType::EndProgram;
                inst.disassembly = "s_endpgm";
                break;

            default:
                inst.op_type = Rdna2OpcodeType::Generic;
                break;
        }
    }
    // Parse SOP2 execution mask saving (divergent divergence markers)
    // s_and_saveexec_b64 (usually Opcode 0x24/0x1C depending on sub-generation) is used to fork lanes
    else if ((word0 & 0xFF800000U) == 0xBE800000U) { // SOP1/SOP2 markers
        const uint32_t op = (word0 >> 16) & 0x7FU;
        if (op == 0x24 || op == 0x1C) { // s_and_saveexec_b64 / s_or_saveexec_b64
            inst.op_type = Rdna2OpcodeType::BranchDivergentFork;
            inst.disassembly = "s_and_saveexec_b64";
        }
    }
    // Parse standard s_endpgm (0xBF800000 | (0x0C << 16) = 0xBF8C0000)
    else if (word0 == 0xBF8C0000U) {
        inst.op_type = Rdna2OpcodeType::EndProgram;
        inst.disassembly = "s_endpgm";
    }

    return inst;
}

// -----------------------------------------------------------------------------
// 2. Find PC offsets that split the instruction list into Basic Blocks
// -----------------------------------------------------------------------------
std::set<uint32_t> Xs2CfgParser::FindBasicBlockBoundaries(
    const std::vector<Rdna2Instruction>& instructions) const {

    std::set<uint32_t> boundaries;
    if (instructions.empty()) return boundaries;

    // The first instruction always starts a block
    boundaries.insert(instructions[0].pc_offset);

    for (size_t i = 0; i < instructions.size(); ++i) {
        const auto& inst = instructions[i];

        if (inst.op_type == Rdna2OpcodeType::BranchUnconditional ||
            inst.op_type == Rdna2OpcodeType::BranchConditional ||
            inst.op_type == Rdna2OpcodeType::BranchDivergentFork ||
            inst.op_type == Rdna2OpcodeType::EndProgram) {

            // Rule 1: The instruction *after* any branch/end starts a new block
            if (i + 1 < instructions.size()) {
                boundaries.insert(instructions[i + 1].pc_offset);
            }

            // Rule 2: The jump target PC itself starts a new block
            if (inst.target_pc >= 0) {
                boundaries.insert(static_cast<uint32_t>(inst.target_pc));
            }
        }
    }

    return boundaries;
}

// -----------------------------------------------------------------------------
// 3. Build Control Flow Graph from Raw Instruction Bytes
// -----------------------------------------------------------------------------
std::vector<std::unique_ptr<BasicBlock>> Xs2CfgParser::BuildControlFlowGraph(
    const uint8_t* raw_rdna2_isa, size_t size_bytes) {

    std::vector<Rdna2Instruction> instructions;
    uint32_t pc = 0;

    // 1. Linear pass decoding the flat AMD RDNA2 program stream
    while (pc < size_bytes) {
        Rdna2Instruction inst = DecodeInstruction(raw_rdna2_isa, pc, size_bytes - pc);
        instructions.push_back(inst);
        pc += inst.is_64bit ? 8 : 4;
        if (inst.op_type == Rdna2OpcodeType::EndProgram) {
            // Include final nop/padding words up to 0x100 alignment or end of file
            break;
        }
    }

    // 2. Identify all basic block boundary offsets
    std::set<uint32_t> boundaries = FindBasicBlockBoundaries(instructions);

    // 3. Assemble instructions into BasicBlock nodes
    std::vector<std::unique_ptr<BasicBlock>> blocks;
    std::unordered_map<uint32_t, uint32_t> pc_to_block_index; // Maps start PC -> Block ID
    uint32_t block_counter = 0;

    auto b_it = boundaries.begin();
    while (b_it != boundaries.end()) {
        const uint32_t start_pc = *b_it;
        auto next_it = b_it;
        ++next_it;
        const uint32_t end_pc = (next_it != boundaries.end()) ? *next_it : pc;

        auto block = std::make_unique<BasicBlock>();
        block->id = block_counter++;
        block->start_pc = start_pc;
        block->end_pc = end_pc;

        // Populate block's instruction list
        for (const auto& inst : instructions) {
            if (inst.pc_offset >= start_pc && inst.pc_offset < end_pc) {
                block->instructions.push_back(inst);
            }
        }

        pc_to_block_index[start_pc] = block->id;
        blocks.push_back(std::move(block));
        b_it = next_it;
    }

    // 4. Map edges (predecessors & successors) across blocks
    for (size_t i = 0; i < blocks.size(); ++i) {
        auto& block = blocks[i];
        if (block->instructions.empty()) continue;

        const auto& last_inst = block->instructions.back();

        // Path A: Unconditional Jump
        if (last_inst.op_type == Rdna2OpcodeType::BranchUnconditional) {
            if (last_inst.target_pc >= 0) {
                const uint32_t target = pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)];
                block->successors.insert(target);
                blocks[target]->predecessors.insert(block->id);
            }
        }
        // Path B: Conditional Jump (edges point to BOTH target AND next fallthrough block)
        else if (last_inst.op_type == Rdna2OpcodeType::BranchConditional ||
                 last_inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {
            
            // Branch target edge
            if (last_inst.target_pc >= 0) {
                const uint32_t target = pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)];
                block->successors.insert(target);
                blocks[target]->predecessors.insert(block->id);
            }

            // Fallthrough edge
            if (i + 1 < blocks.size()) {
                block->successors.insert(blocks[i + 1]->id);
                blocks[i + 1]->predecessors.insert(block->id);
            }

            if (last_inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {
                block->is_divergent_split = true;
                // Identify convergence (merge) block where successors join back
                block->merge_block_id = (last_inst.target_pc >= 0) 
                                        ? pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)]
                                        : 0;
            }
        }
        // Path C: Standard Fallthrough
        else if (last_inst.op_type != Rdna2OpcodeType::EndProgram) {
            if (i + 1 < blocks.size()) {
                block->successors.insert(blocks[i + 1]->id);
                blocks[i + 1]->predecessors.insert(block->id);
            }
        }
    }

    return blocks;
}

// -----------------------------------------------------------------------------
// 4. Diagnostics: Print CFG Block layout
// -----------------------------------------------------------------------------
void Xs2CfgParser::DumpCfg(const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) const {
    std::fprintf(stdout, "[XS2_CFG] Compiled Control Flow Graph (%zu Blocks):\n", cfg_blocks.size());
    for (const auto& block : cfg_blocks) {
        std::fprintf(stdout, "  --------------------------------------------------\n");
        std::fprintf(stdout, "  Block #%u [PC: 0x%04X - 0x%04X] %s %s\n",
                     block->id, block->start_pc, block->end_pc,
                     block->is_divergent_split ? "(Divergent Fork)" : "",
                     block->is_divergent_merge ? "(Divergent Merge)" : "");
        
        std::fprintf(stdout, "    Successors:   ");
        for (uint32_t succ : block->successors) std::fprintf(stdout, "#%u ", succ);
        std::fprintf(stdout, "\n    Predecessors: ");
        for (uint32_t pred : block->predecessors) std::fprintf(stdout, "#%u ", pred);
        std::fprintf(stdout, "\n    Instructions:\n");

        for (const auto& inst : block->instructions) {
            std::fprintf(stdout, "      0x%04X:  %016llX  %s\n",
                         inst.pc_offset,
                         static_cast<unsigned long long>(inst.raw_bytes),
                         inst.disassembly.empty() ? "(generic)" : inst.disassembly.c_str());
        }
    }
    std::fprintf(stdout, "  --------------------------------------------------\n");
}

}