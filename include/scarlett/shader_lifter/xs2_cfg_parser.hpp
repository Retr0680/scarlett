#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include <memory>
#include <unordered_map>
#include <set>

namespace scarlett::shader_lifter {

enum class Rdna2OpcodeType : uint8_t {
    Generic,
    BranchConditional,
    BranchUnconditional,
    BranchDivergentFork,
    BranchDivergentJoin,
    ImageSample,         // MIMG image_sample / image_sample_lz
    ImageLoad,           // MIMG image_load (unfiltered texel fetch)
    Export,              // EXP (exp pos0 / exp param0 / exp mrt0)
    Vinterp,             // VINTRP (v_interp_p1_f32 / v_interp_p2_f32)
    VopAlu,              // VOP1 / VOP2 vector ALU (v_mov_b32, v_add_f32, v_mul_f32, v_fmac_f32)
    SmemBufferLoad,      // SMEM s_buffer_load_dword / x2 / x4
    MubufLoad,           // MUBUF buffer_load_format_xyzw / buffer_load_dwordx4
    EndProgram,
    LoopBegin,
    LoopEnd
};

struct Rdna2Instruction {
    uint32_t pc_offset = 0;
    uint64_t raw_bytes = 0;
    bool     is_64bit  = false;
    Rdna2OpcodeType op_type = Rdna2OpcodeType::Generic;
    int32_t  target_pc = -1;

    // MIMG (Memory Image) decoded bitfields
    uint8_t  mimg_dmask = 0xF;   // RGBA bitmask
    uint8_t  mimg_dim   = 1;     // 1 = 2D
    uint8_t  mimg_vaddr = 0;     // Coordinate VGPR start
    uint8_t  mimg_vdst  = 0;     // Destination VGPR start
    uint8_t  mimg_srsrc = 0;     // T# SGPR base (in dwords)
    uint8_t  mimg_ssamp = 0;     // S# SGPR base (in dwords)
    bool     mimg_lz    = false; // Level-Zero mip override

    // EXP (Shader Export) decoded bitfields
    uint8_t  exp_target  = 0;    // 0=mrt0, 12=pos0, 32=param0
    uint8_t  exp_en      = 0xF;  // 4-bit channel write mask
    uint8_t  exp_vsrc[4] = {0, 0, 0, 0};
    bool     exp_done    = false;

    // VINTRP (Pixel Attribute Interpolation) decoded bitfields
    uint8_t  vintrp_op   = 0;    // 0=p1_f32, 1=p2_f32, 2=mov_f32
    uint8_t  vintrp_attr = 0;    // Attribute index (0..31)
    uint8_t  vintrp_chan = 0;    // Channel (0=x, 1=y, 2=z, 3=w)

    // VOP1 / VOP2 ALU decoded bitfields
    uint8_t  alu_vdst    = 0;
    std::string alu_expr;        // Preformatted HLSL RHS expression

    // SMEM / MUBUF Buffer Load decoded bitfields
    uint8_t  buf_srsrc   = 0;    // Base SGPR of 4-dword V# resource descriptor
    uint8_t  buf_dst     = 0;    // Destination SGPR (SMEM) or VGPR (MUBUF)
    uint8_t  buf_vaddr   = 0;    // Index/offset VGPR for MUBUF
    uint8_t  buf_dwords  = 4;    // 1, 2, or 4 dwords
    uint32_t buf_offset  = 0;    // Immediate byte offset
    bool     buf_idxen   = false;

    std::string disassembly;
};

struct BasicBlock {
    uint32_t id = 0;
    uint32_t start_pc = 0;
    uint32_t end_pc = 0;
    std::vector<Rdna2Instruction> instructions;

    std::set<uint32_t> successors;
    std::set<uint32_t> predecessors;

    bool is_divergent_split = false;
    bool is_divergent_merge = false;
    uint32_t merge_block_id = 0;
};

class Xs2CfgParser {
public:
    Xs2CfgParser() noexcept = default;

    std::vector<std::unique_ptr<BasicBlock>> BuildControlFlowGraph(
        const uint8_t* raw_rdna2_isa, size_t size_bytes);

    void DumpCfg(const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) const;

private:
    Rdna2Instruction DecodeInstruction(
        const uint8_t* raw_rdna2_isa, uint32_t pc, size_t max_bytes) const noexcept;

    std::set<uint32_t> FindBasicBlockBoundaries(
        const std::vector<Rdna2Instruction>& instructions) const;
};

}