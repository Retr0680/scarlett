#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include <cstdio>
#include <cstring>
#include <algorithm>

namespace scarlett::shader_lifter {

Rdna2Instruction Xs2CfgParser::DecodeInstruction(
    const uint8_t* raw_rdna2_isa, uint32_t pc, size_t max_bytes) const noexcept {

    Rdna2Instruction inst{};
    inst.pc_offset = pc;

    if (max_bytes < 4) {
        inst.op_type = Rdna2OpcodeType::EndProgram;
        return inst;
    }

    uint32_t word0 = 0;
    std::memcpy(&word0, raw_rdna2_isa + pc, 4);
    inst.raw_bytes = word0;

    // Check 64-bit encoding prefixes (EXP: 0xF8/0xC4, VOP3: 0xD0, MIMG: 0xF0, DPP: 0xF4)
    const bool is_64 = ((word0 & 0xF0000000U) == 0xD0000000U) ||
                       ((word0 & 0xFC000000U) == 0xF0000000U) ||
                       ((word0 & 0xFC000000U) == 0xF4000000U) ||
                       ((word0 & 0xFC000000U) == 0xF8000000U) ||
                       ((word0 & 0xFC000000U) == 0xC4000000U) ||
                       ((word0 & 0xFC000000U) == 0xE0000000U);

    if (is_64 && max_bytes >= 8) {
        inst.is_64bit = true;
        uint32_t word1 = 0;
        std::memcpy(&word1, raw_rdna2_isa + pc + 4, 4);
        inst.raw_bytes |= (static_cast<uint64_t>(word1) << 32);
    }

    // A. Parse 64-bit MIMG (Memory Image Sample / Load: [31:26] == 111100 -> 0xF0000000)
    if ((word0 & 0xFC000000U) == 0xF0000000U && inst.is_64bit) {
        const uint32_t word1   = static_cast<uint32_t>(inst.raw_bytes >> 32);
        const uint32_t mimg_op = (word0 >> 18) & 0x7FU;

        inst.mimg_dmask = static_cast<uint8_t>((word0 >> 8) & 0xFU);
        inst.mimg_dim   = static_cast<uint8_t>((word0 >> 12) & 0x7U);
        inst.mimg_vaddr = static_cast<uint8_t>((word1 >> 0) & 0xFFU);
        inst.mimg_vdst  = static_cast<uint8_t>((word1 >> 8) & 0xFFU);
        inst.mimg_srsrc = static_cast<uint8_t>(((word1 >> 16) & 0x1FU) * 4U);
        inst.mimg_ssamp = static_cast<uint8_t>(((word1 >> 21) & 0x1FU) * 4U);

        char buf[128];
        if (mimg_op == 0x20 || mimg_op == 0x22) { // image_sample / image_sample_lz
            inst.op_type = Rdna2OpcodeType::ImageSample;
            inst.mimg_lz = (mimg_op == 0x22);
            std::snprintf(buf, sizeof(buf),
                "%s v[%u:%u], v[%u:%u], s[%u:%u], s[%u:%u]",
                inst.mimg_lz ? "image_sample_lz" : "image_sample",
                inst.mimg_vdst, inst.mimg_vdst + 3,
                inst.mimg_vaddr, inst.mimg_vaddr + 1,
                inst.mimg_srsrc, inst.mimg_srsrc + 7,
                inst.mimg_ssamp, inst.mimg_ssamp + 3);
            inst.disassembly = buf;
            return inst;
        } else if (mimg_op == 0x00) { // image_load
            inst.op_type = Rdna2OpcodeType::ImageLoad;
            std::snprintf(buf, sizeof(buf),
                "image_load v[%u:%u], v[%u:%u], s[%u:%u]",
                inst.mimg_vdst, inst.mimg_vdst + 3,
                inst.mimg_vaddr, inst.mimg_vaddr + 2,
                inst.mimg_srsrc, inst.mimg_srsrc + 7);
            inst.disassembly = buf;
            return inst;
        }
    }

    // A1. Parse 64-bit SMEM (Scalar Memory: [31:26] == 111101 -> 0xF4000000)
    if ((word0 & 0xFC000000U) == 0xF4000000U && inst.is_64bit) {
        const uint32_t word1   = static_cast<uint32_t>(inst.raw_bytes >> 32);
        const uint32_t smem_op = (word0 >> 18) & 0xFFU;
        if (smem_op == 0x08U || smem_op == 0x09U || smem_op == 0x0AU) {
            inst.op_type    = Rdna2OpcodeType::SmemBufferLoad;
            inst.buf_srsrc  = static_cast<uint8_t>((word0 & 0x3FU) * 2U);
            inst.buf_dst    = static_cast<uint8_t>((word0 >> 6) & 0x7FU);
            inst.buf_dwords = (smem_op == 0x08U) ? 1 : ((smem_op == 0x09U) ? 2 : 4);
            inst.buf_offset = word1 & 0x1FFFFFU;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "s_buffer_load_dword%s s[%u:%u], s[%u:%u], 0x%X",
                          (inst.buf_dwords == 1) ? "" : ((inst.buf_dwords == 2) ? "x2" : "x4"),
                          inst.buf_dst, inst.buf_dst + inst.buf_dwords - 1,
                          inst.buf_srsrc, inst.buf_srsrc + 3, inst.buf_offset);
            inst.disassembly = buf;
            return inst;
        }
    }

    // A1b. Parse 64-bit MUBUF (Untyped Buffer Load: [31:26] == 111000 -> 0xE0000000)
    if ((word0 & 0xFC000000U) == 0xE0000000U && inst.is_64bit) {
        const uint32_t word1    = static_cast<uint32_t>(inst.raw_bytes >> 32);
        const uint32_t mubuf_op = (word0 >> 18) & 0x7FU;
        if (mubuf_op == 0x03U || mubuf_op == 0x0FU) { // buffer_load_format_xyzw / buffer_load_dwordx4
            inst.op_type    = Rdna2OpcodeType::MubufLoad;
            inst.buf_offset = word0 & 0xFFFU;
            inst.buf_idxen  = ((word0 >> 13) & 0x1U) != 0;
            inst.buf_vaddr  = static_cast<uint8_t>(word1 & 0xFFU);
            inst.buf_dst    = static_cast<uint8_t>((word1 >> 8) & 0xFFU);
            inst.buf_srsrc  = static_cast<uint8_t>(((word1 >> 16) & 0x1FU) * 4U);
            inst.buf_dwords = 4;
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s v[%u:%u], v%u, s[%u:%u], 0 idxen:%u offset:%u",
                          (mubuf_op == 0x03U) ? "buffer_load_format_xyzw" : "buffer_load_dwordx4",
                          inst.buf_dst, inst.buf_dst + 3, inst.buf_vaddr,
                          inst.buf_srsrc, inst.buf_srsrc + 3,
                          inst.buf_idxen ? 1u : 0u, inst.buf_offset);
            inst.disassembly = buf;
            return inst;
        }
    }

    // A2. Parse 64-bit EXP (Shader Export: [31:26] == 111110 -> 0xF8000000 or 110001 -> 0xC4000000)
    if (((word0 & 0xFC000000U) == 0xF8000000U || (word0 & 0xFC000000U) == 0xC4000000U) && inst.is_64bit) {
        const uint32_t word1 = static_cast<uint32_t>(inst.raw_bytes >> 32);
        inst.op_type     = Rdna2OpcodeType::Export;
        inst.exp_en      = static_cast<uint8_t>(word0 & 0xFU);
        inst.exp_target  = static_cast<uint8_t>((word0 >> 4) & 0x3FU);
        inst.exp_done    = ((word0 >> 11) & 0x1U) != 0;
        inst.exp_vsrc[0] = static_cast<uint8_t>((word1 >> 0) & 0xFFU);
        inst.exp_vsrc[1] = static_cast<uint8_t>((word1 >> 8) & 0xFFU);
        inst.exp_vsrc[2] = static_cast<uint8_t>((word1 >> 16) & 0xFFU);
        inst.exp_vsrc[3] = static_cast<uint8_t>((word1 >> 24) & 0xFFU);

        const char* tgt_name = "unknown";
        char tgt_buf[24];
        if (inst.exp_target == 0) tgt_name = "mrt0";
        else if (inst.exp_target == 12) tgt_name = "pos0";
        else if (inst.exp_target >= 32 && inst.exp_target < 64) {
            std::snprintf(tgt_buf, sizeof(tgt_buf), "param%u", inst.exp_target - 32u);
            tgt_name = tgt_buf;
        }
        char buf[128];
        std::snprintf(buf, sizeof(buf), "exp %s v%u, v%u, v%u, v%u%s",
                      tgt_name, inst.exp_vsrc[0], inst.exp_vsrc[1], inst.exp_vsrc[2], inst.exp_vsrc[3],
                      inst.exp_done ? " done" : "");
        inst.disassembly = buf;
        return inst;
    }

    // A3. Parse 32-bit VINTRP (Pixel Attribute Interpolation: [31:26] == 110010 -> 0xC8000000)
    if ((word0 & 0xFC000000U) == 0xC8000000U) {
        inst.op_type     = Rdna2OpcodeType::Vinterp;
        inst.vintrp_attr = static_cast<uint8_t>((word0 >> 8) & 0x3FU);
        inst.vintrp_chan = static_cast<uint8_t>((word0 >> 14) & 0x3U);
        inst.vintrp_op   = static_cast<uint8_t>((word0 >> 16) & 0x3U);
        inst.alu_vdst    = static_cast<uint8_t>((word0 >> 18) & 0xFFU);
        const char chans[4] = {'x', 'y', 'z', 'w'};
        char buf[96];
        std::snprintf(buf, sizeof(buf), "v_interp_p%u_f32 v%u, attr%u.%c",
                      inst.vintrp_op + 1u, inst.alu_vdst, inst.vintrp_attr, chans[inst.vintrp_chan & 3u]);
        inst.disassembly = buf;
        return inst;
    }

    auto decode_src0 = [](uint32_t src0) -> std::string {
        if (src0 >= 256u) {
            char b[24];
            std::snprintf(b, sizeof(b), "v[%u]", src0 - 256u);
            return b;
        }
        switch (src0) {
            case 128u: return "0.0f";
            case 240u: return "0.5f";
            case 241u: return "-0.5f";
            case 242u: return "1.0f";
            case 243u: return "-1.0f";
            case 244u: return "2.0f";
            case 245u: return "-2.0f";
            case 246u: return "4.0f";
            case 247u: return "-4.0f";
            default: {
                char b[24];
                std::snprintf(b, sizeof(b), "asfloat(%uu)", src0);
                return b;
            }
        }
    };

    // A4. Parse 32-bit VOP1 ([31:25] == 0111111 -> 0x7E000000)
    if ((word0 & 0xFE000000U) == 0x7E000000U) {
        const uint32_t src0 = word0 & 0x1FFU;
        const uint32_t op   = (word0 >> 9) & 0xFFU;
        const uint32_t vdst = (word0 >> 17) & 0xFFU;
        if (op == 0x01U) { // v_mov_b32
            inst.op_type  = Rdna2OpcodeType::VopAlu;
            inst.alu_vdst = static_cast<uint8_t>(vdst);
            inst.alu_expr = decode_src0(src0);
            inst.disassembly = "v_mov_b32 v" + std::to_string(vdst) + ", " + inst.alu_expr;
            return inst;
        }
    }

    // A5. Parse 32-bit VOP2 ([31] == 0)
    if ((word0 & 0x80000000U) == 0U) {
        const uint32_t src0  = word0 & 0x1FFU;
        const uint32_t vsrc1 = (word0 >> 9) & 0xFFU;
        const uint32_t vdst  = (word0 >> 17) & 0xFFU;
        const uint32_t op    = (word0 >> 25) & 0x3FU;
        const std::string s0 = decode_src0(src0);
        const std::string s1 = "v[" + std::to_string(vsrc1) + "]";
        if (op == 0x03U) { // v_add_f32
            inst.op_type  = Rdna2OpcodeType::VopAlu;
            inst.alu_vdst = static_cast<uint8_t>(vdst);
            inst.alu_expr = "(" + s0 + " + " + s1 + ")";
            inst.disassembly = "v_add_f32 v" + std::to_string(vdst) + ", " + s0 + ", " + s1;
            return inst;
        } else if (op == 0x08U) { // v_mul_f32
            inst.op_type  = Rdna2OpcodeType::VopAlu;
            inst.alu_vdst = static_cast<uint8_t>(vdst);
            inst.alu_expr = "(" + s0 + " * " + s1 + ")";
            inst.disassembly = "v_mul_f32 v" + std::to_string(vdst) + ", " + s0 + ", " + s1;
            return inst;
        } else if (op == 0x2BU) { // v_fmac_f32
            inst.op_type  = Rdna2OpcodeType::VopAlu;
            inst.alu_vdst = static_cast<uint8_t>(vdst);
            inst.alu_expr = "(v[" + std::to_string(vdst) + "] + (" + s0 + " * " + s1 + "))";
            inst.disassembly = "v_fmac_f32 v" + std::to_string(vdst) + ", " + s0 + ", " + s1;
            return inst;
        }
    }

    // B. Parse SOPP (Scalar Operation Program Control) branches
    if ((word0 & 0xFF800000U) == 0xBF800000U) {
        const uint32_t op = (word0 >> 16) & 0x7FU;
        const int16_t simm16 = static_cast<int16_t>(word0 & 0xFFFFU);
        const int32_t target = static_cast<int32_t>(pc) + 4 + (simm16 * 4);

        switch (op) {
            case 0x00:
                inst.op_type = Rdna2OpcodeType::BranchUnconditional;
                inst.target_pc = target;
                inst.disassembly = "s_branch " + std::to_string(target);
                break;

            case 0x01:
            case 0x02:
            case 0x03:
            case 0x04:
            case 0x05:
            case 0x06:
                inst.op_type = Rdna2OpcodeType::BranchConditional;
                inst.target_pc = target;
                inst.disassembly = "s_cbranch_op " + std::to_string(target);
                break;

            case 0x0C:
                inst.op_type = Rdna2OpcodeType::EndProgram;
                inst.disassembly = "s_endpgm";
                break;

            default:
                inst.op_type = Rdna2OpcodeType::Generic;
                break;
        }
    }
    // C. Parse SOP1 (Scalar 1-input) EXEC register fork
    else if ((word0 & 0xFF800000U) == 0xBE800000U) {
        const uint32_t op = (word0 >> 16) & 0x7FU;
        if (op == 0x24 || op == 0x25 || op == 0x26) {
            inst.op_type = Rdna2OpcodeType::BranchDivergentFork;
            inst.target_pc = static_cast<int32_t>(pc) + 24;
            inst.disassembly = (op == 0x24) ? "s_and_saveexec_b64" : "s_andn2_saveexec_b64";
        } else {
            inst.op_type = Rdna2OpcodeType::Generic;
        }
    }
    // D. Parse SOP2 (Scalar 2-input) Execution Mask Joins
    else if ((word0 & 0x80000000U) && !((word0 & 0x3E000000U) == 0x3E000000U)) {
        const uint32_t op = (word0 >> 16) & 0x7FU;
        if (op == 0x1F || op == 0x12) {
            inst.disassembly = "s_andn2_b64";
        }
    }
    // E. Parse explicit terminal s_endpgm
    else if (word0 == 0xBF8C0000U) {
        inst.op_type = Rdna2OpcodeType::EndProgram;
        inst.disassembly = "s_endpgm";
    }

    return inst;
}

std::set<uint32_t> Xs2CfgParser::FindBasicBlockBoundaries(
    const std::vector<Rdna2Instruction>& instructions) const {

    std::set<uint32_t> boundaries;
    if (instructions.empty()) return boundaries;

    boundaries.insert(instructions[0].pc_offset);

    for (size_t i = 0; i < instructions.size(); ++i) {
        const auto& inst = instructions[i];

        if (inst.op_type == Rdna2OpcodeType::BranchUnconditional ||
            inst.op_type == Rdna2OpcodeType::BranchConditional ||
            inst.op_type == Rdna2OpcodeType::BranchDivergentFork ||
            inst.op_type == Rdna2OpcodeType::EndProgram) {

            if (i + 1 < instructions.size()) {
                boundaries.insert(instructions[i + 1].pc_offset);
            }

            if (inst.target_pc >= 0) {
                boundaries.insert(static_cast<uint32_t>(inst.target_pc));
            }
        }
    }

    return boundaries;
}

std::vector<std::unique_ptr<BasicBlock>> Xs2CfgParser::BuildControlFlowGraph(
    const uint8_t* raw_rdna2_isa, size_t size_bytes) {

    std::vector<Rdna2Instruction> instructions;
    uint32_t pc = 0;

    while (pc < size_bytes) {
        Rdna2Instruction inst = DecodeInstruction(raw_rdna2_isa, pc, size_bytes - pc);
        instructions.push_back(inst);
        pc += inst.is_64bit ? 8 : 4;
        if (inst.op_type == Rdna2OpcodeType::EndProgram) {
            break;
        }
    }

    std::set<uint32_t> boundaries = FindBasicBlockBoundaries(instructions);

    std::vector<std::unique_ptr<BasicBlock>> blocks;
    std::unordered_map<uint32_t, uint32_t> pc_to_block_index;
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

        for (const auto& inst : instructions) {
            if (inst.pc_offset >= start_pc && inst.pc_offset < end_pc) {
                block->instructions.push_back(inst);
            }
        }

        pc_to_block_index[start_pc] = block->id;
        blocks.push_back(std::move(block));
        b_it = next_it;
    }

    for (size_t i = 0; i < blocks.size(); ++i) {
        auto& block = blocks[i];
        if (block->instructions.empty()) continue;

        const auto& last_inst = block->instructions.back();

        if (last_inst.op_type == Rdna2OpcodeType::BranchUnconditional) {
            if (last_inst.target_pc >= 0 && pc_to_block_index.contains(static_cast<uint32_t>(last_inst.target_pc))) {
                const uint32_t target = pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)];
                block->successors.insert(target);
                blocks[target]->predecessors.insert(block->id);
            }
        }
        else if (last_inst.op_type == Rdna2OpcodeType::BranchConditional ||
                 last_inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {

            if (last_inst.target_pc >= 0 && pc_to_block_index.contains(static_cast<uint32_t>(last_inst.target_pc))) {
                const uint32_t target = pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)];
                block->successors.insert(target);
                blocks[target]->predecessors.insert(block->id);
            }

            if (i + 1 < blocks.size()) {
                block->successors.insert(blocks[i + 1]->id);
                blocks[i + 1]->predecessors.insert(block->id);
            }

            if (last_inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {
                block->is_divergent_split = true;
                block->merge_block_id = (last_inst.target_pc >= 0 && pc_to_block_index.contains(static_cast<uint32_t>(last_inst.target_pc)))
                                        ? pc_to_block_index[static_cast<uint32_t>(last_inst.target_pc)]
                                        : 0;
            }
        }
        else if (last_inst.op_type != Rdna2OpcodeType::EndProgram) {
            if (i + 1 < blocks.size()) {
                block->successors.insert(blocks[i + 1]->id);
                blocks[i + 1]->predecessors.insert(block->id);
            }
        }
    }

    return blocks;
}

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