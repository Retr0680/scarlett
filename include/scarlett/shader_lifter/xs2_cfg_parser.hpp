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