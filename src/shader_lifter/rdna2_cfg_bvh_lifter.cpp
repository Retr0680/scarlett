#include "scarlett/shader_lifter/rdna2_cfg_bvh_lifter.hpp"
#include <algorithm>
#include <set>
#include <sstream>

namespace scarlett::shader_lifter {

std::expected<std::vector<BasicBlock>, LifterError> Rdna2CfgAndBvhLifter::BuildCfgAndDetectBvhLoops(
    std::span<const DecodedRdna2Inst> instructions) {
    if (instructions.empty()) return std::vector<BasicBlock>{};

    // 1. Collect all branch target PCs (SOPP cbranch opcodes 0x02..0x09)
    std::set<uint64_t> block_leaders;
    block_leaders.insert(0);

    for (const auto& inst : instructions) {
        if (inst.encoding == Rdna2Encoding::SOPP && inst.opcode >= 0x02 && inst.opcode <= 0x09) {
            const int16_t simm16 = static_cast<int16_t>(inst.raw_dwords[0] & 0xFFFF);
            const int64_t target_pc = static_cast<int64_t>(inst.pc_byte_offset) + 4 + (static_cast<int64_t>(simm16) * 4);
            if (target_pc >= 0) {
                block_leaders.insert(static_cast<uint64_t>(target_pc));
            }
            // Instruction immediately following a branch is also a leader
            block_leaders.insert(inst.pc_byte_offset + (inst.dword_len * 4));
        }
    }

    // 2. Partition instructions into BasicBlocks
    std::vector<BasicBlock> blocks;
    BasicBlock current_block{};
    current_block.start_pc_bytes = instructions.front().pc_byte_offset;

    for (const auto& inst : instructions) {
        if (inst.pc_byte_offset != current_block.start_pc_bytes &&
            block_leaders.contains(inst.pc_byte_offset)) {
            current_block.end_pc_bytes = inst.pc_byte_offset;
            blocks.push_back(std::move(current_block));
            current_block = BasicBlock{};
            current_block.start_pc_bytes = inst.pc_byte_offset;
        }
        current_block.insts.push_back(inst);
    }
    if (!current_block.insts.empty()) {
        const auto& last = current_block.insts.back();
        current_block.end_pc_bytes = last.pc_byte_offset + (last.dword_len * 4);
        blocks.push_back(std::move(current_block));
    }

    // 3. Scan each BasicBlock for RDNA2 Hardware Raytracing BVH Traversal Intrinsics:
    //    - MIMG opcode 0x66 / 0x67: image_bvh64_intersect_ray
    //    - DS   opcode 0xAD:        ds_bvh_stack_rtn_b32
    for (auto& bb : blocks) {
        bool has_bvh_intersect = false;
        bool has_ds_bvh_stack  = false;

        for (const auto& inst : bb.insts) {
            if (inst.encoding == Rdna2Encoding::MIMG && (inst.opcode == 0x66 || inst.opcode == 0x67)) {
                has_bvh_intersect = true;
                bb.bvh_ray_vgpr   = inst.raw_dwords[1] & 0xFF;
                bb.bvh_hit_vgpr   = (inst.raw_dwords[1] >> 8) & 0xFF;
                bb.bvh_tlas_sgpr  = ((inst.raw_dwords[1] >> 16) & 0x1F) << 2;
            } else if (inst.encoding == Rdna2Encoding::DS && inst.opcode == 0xAD) {
                has_ds_bvh_stack = true;
            }
        }

        if (has_bvh_intersect && has_ds_bvh_stack) {
            bb.is_bvh_loop = true;
        }
    }

    return blocks;
}

std::string Rdna2CfgAndBvhLifter::EmitStructuredExecAndBvhBody(
    std::span<const BasicBlock> blocks) {
    std::ostringstream out;

    out << "    // --- Wave64 EXEC Mask & Structured PC Dispatcher ---\n"
        << "    const uint64_t lane_bit = 1ULL << WaveGetLaneIndex();\n"
        << "    uint64_t exec_mask = 0xFFFFFFFFFFFFFFFFULL;\n"
        << "    uint64_t vcc_mask  = 0ULL;\n"
        << "    uint pc_block = 0u;\n\n"
        << "    [loop] while (pc_block != 0xFFFFFFFFu) {\n"
        << "        switch (pc_block) {\n";

    for (size_t b = 0; b < blocks.size(); ++b) {
        const auto& bb = blocks[b];
        out << "        case " << b << "u: { // BasicBlock @ PC 0x"
            << std::hex << bb.start_pc_bytes << std::dec << "\n";

        if (bb.is_bvh_loop) {
            // Collapse RDNA2 hardware BVH stack loop into SM 6.5 hardware RayQuery!
            out << "            // [BVH_LIFTER] Collapsed RDNA2 image_bvh64_intersect_ray + ds_bvh_stack_rtn_b32\n"
                << "            if ((exec_mask & lane_bit) != 0ULL) {\n"
                << "                RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[NonUniformResourceIndex(s[" << bb.bvh_tlas_sgpr << "])];\n"
                << "                RayDesc ray;\n"
                << "                ray.Origin    = float3(asfloat(v[" << (bb.bvh_ray_vgpr + 0) << "]), asfloat(v[" << (bb.bvh_ray_vgpr + 1) << "]), asfloat(v[" << (bb.bvh_ray_vgpr + 2) << "]));\n"
                << "                ray.TMin      = asfloat(v[" << (bb.bvh_ray_vgpr + 3) << "]);\n"
                << "                ray.Direction = float3(asfloat(v[" << (bb.bvh_ray_vgpr + 4) << "]), asfloat(v[" << (bb.bvh_ray_vgpr + 5) << "]), asfloat(v[" << (bb.bvh_ray_vgpr + 6) << "]));\n"
                << "                ray.TMax      = asfloat(v[" << (bb.bvh_ray_vgpr + 7) << "]);\n"
                << "                RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH> q;\n"
                << "                q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);\n"
                << "                q.Proceed();\n"
                << "                if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {\n"
                << "                    v[" << (bb.bvh_hit_vgpr + 0) << "] = asuint(q.CommittedRayT());\n"
                << "                    v[" << (bb.bvh_hit_vgpr + 1) << "] = q.CommittedPrimitiveIndex();\n"
                << "                    v[" << (bb.bvh_hit_vgpr + 2) << "] = q.CommittedInstanceID();\n"
                << "                } else {\n"
                << "                    v[" << (bb.bvh_hit_vgpr + 0) << "] = asuint(-1.0f);\n"
                << "                }\n"
                << "            }\n"
                << "            pc_block = " << ((b + 1 < blocks.size()) ? (b + 1) : 0xFFFFFFFFu) << "u;\n"
                << "            break;\n"
                << "        }\n";
            continue;
        }

        // Standard BasicBlock emission with EXEC-mask gating
        bool explicit_branch_emitted = false;
        for (const auto& inst : bb.insts) {
            if (inst.encoding == Rdna2Encoding::SOPP) {
                if (inst.opcode == 0x01) { // s_endpgm
                    out << "            pc_block = 0xFFFFFFFFu;\n";
                    explicit_branch_emitted = true;
                } else if (inst.opcode == 0x08) { // s_cbranch_execz (Branch if EXEC == 0)
                    const int16_t simm16 = static_cast<int16_t>(inst.raw_dwords[0] & 0xFFFF);
                    const uint64_t target_pc = static_cast<uint64_t>(
                        static_cast<int64_t>(inst.pc_byte_offset) + 4 + (static_cast<int64_t>(simm16) * 4));
                    uint32_t target_block_idx = 0xFFFFFFFFu;
                    for (size_t k = 0; k < blocks.size(); ++k) {
                        if (blocks[k].start_pc_bytes == target_pc) {
                            target_block_idx = static_cast<uint32_t>(k);
                            break;
                        }
                    }
                    const uint32_t fallthrough_idx = (b + 1 < blocks.size())
                        ? static_cast<uint32_t>(b + 1) : 0xFFFFFFFFu;
                    out << "            pc_block = (exec_mask == 0ULL) ? "
                        << target_block_idx << "u : " << fallthrough_idx << "u;\n";
                    explicit_branch_emitted = true;
                }
            }
        }

        if (!explicit_branch_emitted) {
            const uint32_t next_idx = (b + 1 < blocks.size())
                ? static_cast<uint32_t>(b + 1) : 0xFFFFFFFFu;
            out << "            pc_block = " << next_idx << "u;\n";
        }
        out << "            break;\n"
            << "        }\n";
    }

    out << "        default:\n"
        << "            pc_block = 0xFFFFFFFFu;\n"
        << "            break;\n"
        << "        }\n"
        << "    }\n";

    return out.str();
}

}