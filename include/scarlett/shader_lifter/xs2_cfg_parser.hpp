#pragma once
#include <cstdint>
#include <vector>
#include <string>
#include <memory>
#include <unordered_map>
#include <set>

namespace scarlett::shader_lifter {

// -----------------------------------------------------------------------------
// 1. Decoded RDNA2 Control-Flow & Instruction Properties
// -----------------------------------------------------------------------------
enum class Rdna2OpcodeType : uint8_t {
    Generic,
    BranchConditional,   // s_cbranch_vccz, s_cbranch_execz, etc.
    BranchUnconditional, // s_branch
    BranchDivergentFork, // s_and_saveexec_b64 (forks divergent execution paths)
    BranchDivergentJoin, // s_or_b64 exec, exec, scc (restores mask)
    EndProgram,          // s_endpgm
    LoopBegin,           // Loop entry marker
    LoopEnd              // Loop exit / break
};

struct Rdna2Instruction {
    uint32_t pc_offset = 0;       // Byte offset inside the raw shader container
    uint64_t raw_bytes = 0;       // Raw 32-bit (SOP/VOP1) or 64-bit (VOP3) instruction
    bool     is_64bit  = false;
    Rdna2OpcodeType op_type = Rdna2OpcodeType::Generic;
    int32_t  target_pc = -1;      // Relative jump target PC if a branch/fork instruction
    std::string disassembly;      // Optional text dump for diagnostics
};

// -----------------------------------------------------------------------------
// 2. CFG Basic Block Definition
// -----------------------------------------------------------------------------
struct BasicBlock {
    uint32_t id = 0;
    uint32_t start_pc = 0;
    uint32_t end_pc = 0;
    std::vector<Rdna2Instruction> instructions;
    
    // Graph edges
    std::set<uint32_t> successors;
    std::set<uint32_t> predecessors;

    // Divergent control flow tracking (divergent fork stack states)
    bool is_divergent_split = false;
    bool is_divergent_merge = false;
    uint32_t merge_block_id = 0;  // Target convergence block ID
};

// -----------------------------------------------------------------------------
// 3. Central XS2 Control Flow Graph Parser
// -----------------------------------------------------------------------------
class Xs2CfgParser {
public:
    Xs2CfgParser() noexcept = default;

    // Parse flat GFX10.3 binary instruction stream into an structured CFG
    std::vector<std::unique_ptr<BasicBlock>> BuildControlFlowGraph(
        const uint8_t* raw_rdna2_isa, size_t size_bytes);

    // Diagnostics helper: Dump the parsed CFG block structures to stdout
    void DumpCfg(const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) const;

private:
    // Helper to decode GFX10.3 control-flow properties from raw ISA bytes
    Rdna2Instruction DecodeInstruction(
        const uint8_t* raw_rdna2_isa, uint32_t pc, size_t max_bytes) const noexcept;

    // Split the raw instructions at branch, target, and end boundaries
    std::set<uint32_t> FindBasicBlockBoundaries(
        const std::vector<Rdna2Instruction>& instructions) const;
};

}