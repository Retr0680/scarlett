#include "scarlett/shader_lifter/rdna2_cfg_bvh_lifter.hpp"
#include <sstream>

namespace scarlett::shader_lifter {

// Parses and reconstructs raw RDNA2 BVH intersection patterns into valid SM 6.5 HLSL code
std::string ProcessBvhIntersectionLifting(
    uint32_t tlas_sgpr,
    uint32_t ray_vgpr,
    uint32_t hit_vgpr) noexcept {

    std::ostringstream ss;
    ss << "            // [BVH_LIFT_ENGINE] Intercepted RDNA2 image_bvh64_intersect_ray\n"
       << "            {\n"
       << "                RaytracingAccelerationStructure tlas = ResourceDescriptorHeap[NonUniformResourceIndex(s[" << tlas_sgpr << "])];\n"
       << "                RayDesc ray;\n"
       << "                ray.Origin    = float3(asfloat(v[" << (ray_vgpr + 0) << "]), asfloat(v[" << (ray_vgpr + 1) << "]), asfloat(v[" << (ray_vgpr + 2) << "]));\n"
       << "                ray.TMin      = asfloat(v[" << (ray_vgpr + 3) << "]);\n"
       << "                ray.Direction = float3(asfloat(v[" << (ray_vgpr + 4) << "]), asfloat(v[" << (ray_vgpr + 5) << "]), asfloat(v[" << (ray_vgpr + 6) << "]));\n"
       << "                ray.TMax      = asfloat(v[" << (ray_vgpr + 7) << "]);\n"
       << "                RayQuery<RAY_FLAG_FORCE_OPAQUE> q;\n"
       << "                q.TraceRayInline(tlas, RAY_FLAG_NONE, 0xFF, ray);\n"
       << "                q.Proceed();\n"
       << "                if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT) {\n"
       << "                    v[" << (hit_vgpr + 0) << "] = asuint(q.CommittedRayT());\n"
       << "                    v[" << (hit_vgpr + 1) << "] = q.CommittedPrimitiveIndex();\n"
       << "                    v[" << (hit_vgpr + 2) << "] = q.CommittedInstanceID();\n"
       << "                } else {\n"
       << "                    v[" << (hit_vgpr + 0) << "] = asuint(-1.0f);\n" // Write miss token
       << "                }\n"
       << "            }\n";

    return ss.str();
}

}