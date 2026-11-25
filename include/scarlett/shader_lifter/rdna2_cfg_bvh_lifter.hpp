#pragma once
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <vector>

namespace scarlett::shader_lifter {

struct BasicBlock {
    uint64_t                      start_pc_bytes = 0;
    uint64_t                      end_pc_bytes   = 0;
    bool                          is_bvh_loop    = false;
    uint32_t                      bvh_tlas_sgpr  = 0;
    uint32_t                      bvh_ray_vgpr   = 0;
    uint32_t                      bvh_hit_vgpr   = 0;
    std::vector<DecodedRdna2Inst> insts;
};

class Rdna2CfgAndBvhLifter {
public:
    // Partitions flat RDNA2 instruction stream into BasicBlocks at SOPP branch targets
    // and collapses RDNA2 `image_bvh64_intersect_ray` + `ds_bvh_stack_rtn_b32` loops into SM 6.5 RayQuery
    static std::expected<std::vector<BasicBlock>, LifterError> BuildCfgAndDetectBvhLoops(
        std::span<const DecodedRdna2Inst> instructions);

    // Emits a structured Wave64 EXEC-mask state machine + SM 6.5 RayQuery HLSL body
    static std::string EmitStructuredExecAndBvhBody(
        std::span<const BasicBlock> blocks);
};

}