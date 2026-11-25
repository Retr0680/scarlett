#include "scarlett/shader_lifter/rdna2_ssa_compiler.hpp"
#include <sstream>
#include <iomanip>

namespace scarlett::shader_lifter {

std::expected<std::string, LifterError> Rdna2ToSm66Recompiler::EmitSm66Hlsl(
    const Xs2ShaderHeader& header,
    std::span<const DecodedRdna2Inst> instructions) {

    std::ostringstream out;
    const uint32_t wave_size = 1u << header.wave_size_log2;

    out << "// Clean-Room Lifted Scarlett RDNA2 (XS2) -> Shader Model 6.6\n"
        << "// Stage: " << static_cast<uint32_t>(header.shader_stage)
        << " | WaveSize: " << wave_size
        << " | SGPRs: " << header.num_sgprs
        << " | VGPRs: " << header.num_vgprs << "\n\n";

    // Expose Root User Data registers (SPI_SHADER_USER_DATA_0..15) via Root Constants / Root ByteAddressBuffers
    out << "cbuffer ScarlettUserData : register(b0, space0) {\n"
        << "    uint4 g_UserData[4]; // Maps s0..s15 initial user data SGPRs\n"
        << "};\n"
        << "ByteAddressBuffer g_UnifiedDescriptorHeap : register(t0, space0);\n\n";

    if (header.shader_stage == 5) { // Compute Shader
        out << "[WaveSize(" << wave_size << ")]\n"
            << "[numthreads(" << wave_size << ", 1, 1)]\n"
            << "void main(uint3 tid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID) {\n";
    } else if (header.shader_stage == 0) { // Pixel Shader
        out << "struct PSOutput { float4 mrt0 : SV_Target0; };\n"
            << "PSOutput main(float4 sv_pos : SV_Position) {\n"
            << "    PSOutput ps_out = (PSOutput)0;\n";
    } else { // Vertex Shader
        out << "struct VSOutput { float4 pos : SV_Position; };\n"
            << "VSOutput main(uint vid : SV_VertexID) {\n"
            << "    VSOutput vs_out = (VSOutput)0;\n";
    }

    // Declare local SGPR and VGPR register file arrays (eliminated by DXC SSA optimizer)
    out << "    uint s[" << ((header.num_sgprs > 16) ? header.num_sgprs : 32) << "];\n"
        << "    uint v[" << ((header.num_vgprs > 16) ? header.num_vgprs : 32) << "];\n"
        << "    [unroll] for (uint i = 0; i < 4; ++i) {\n"
        << "        s[i*4 + 0] = g_UserData[i].x;\n"
        << "        s[i*4 + 1] = g_UserData[i].y;\n"
        << "        s[i*4 + 2] = g_UserData[i].z;\n"
        << "        s[i*4 + 3] = g_UserData[i].w;\n"
        << "    }\n\n";

    // Translate RDNA2 instructions into SSA-friendly SM 6.6 operations
    for (const auto& inst : instructions) {
        const uint32_t w0 = inst.raw_dwords[0];
        const uint32_t w1 = inst.raw_dwords[1];

        switch (inst.encoding) {
            case Rdna2Encoding::SMEM: {
                // e.g., s_load_dwordx8 s[sdst:sdst+7], s[sbase:sbase+1], offset
                const uint32_t sdst   = (w0 >> 6) & 0x7F;
                const uint32_t sbase  = (w0 & 0x3F) << 1;
                const uint32_t offset = w1 & 0x1FFFFF;
                out << "    // PC 0x" << std::hex << inst.pc_byte_offset << std::dec
                    << ": SMEM s_load_dwordx8 s[" << sdst << "] from base s[" << sbase << "] + " << offset << "\n"
                    << "    // Load stamped SM 6.6 Bindless Index from +0x24 of Guest 64B RDNA2 Descriptor:\n"
                    << "    s[" << sdst << "] = g_UnifiedDescriptorHeap.Load(" << offset << "u + 0x24u);\n";
                break;
            }
            case Rdna2Encoding::MIMG: {
                // e.g., image_sample v[vdst:vdst+3], v[vaddr:vaddr+1], s[srsrc:srsrc+7], s[ssamp:ssamp+3]
                const uint32_t vaddr = w1 & 0xFF;
                const uint32_t vdst  = (w1 >> 8) & 0xFF;
                const uint32_t srsrc = ((w1 >> 16) & 0x1F) << 2;
                const uint32_t ssamp = ((w1 >> 21) & 0x1F) << 2;
                out << "    // PC 0x" << std::hex << inst.pc_byte_offset << std::dec
                    << ": MIMG image_sample -> SM 6.6 ResourceDescriptorHeap[s[" << srsrc << "]]\n"
                    << "    {\n"
                    << "        Texture2D<float4> tex = ResourceDescriptorHeap[NonUniformResourceIndex(s[" << srsrc << "])];\n"
                    << "        SamplerState samp     = SamplerDescriptorHeap[NonUniformResourceIndex(s[" << ssamp << "])];\n"
                    << "        float2 uv = float2(asfloat(v[" << vaddr << "]), asfloat(v[" << (vaddr + 1) << "]));\n"
                    << "        float4 sampled = tex.SampleLevel(samp, uv, 0.0f);\n"
                    << "        v[" << (vdst + 0) << "] = asuint(sampled.x);\n"
                    << "        v[" << (vdst + 1) << "] = asuint(sampled.y);\n"
                    << "        v[" << (vdst + 2) << "] = asuint(sampled.z);\n"
                    << "        v[" << (vdst + 3) << "] = asuint(sampled.w);\n"
                    << "    }\n";
                break;
            }
            case Rdna2Encoding::EXP: {
                // Export to MRT0 or Position0
                const uint32_t tgt   = (w0 >> 4) & 0x3F;
                const uint32_t vsrc0 = w1 & 0xFF;
                const uint32_t vsrc1 = (w1 >> 8) & 0xFF;
                const uint32_t vsrc2 = (w1 >> 16) & 0xFF;
                const uint32_t vsrc3 = (w1 >> 24) & 0xFF;
                if (header.shader_stage == 0 && tgt == 0) {
                    out << "    ps_out.mrt0 = float4(asfloat(v[" << vsrc0 << "]), asfloat(v[" << vsrc1
                        << "]), asfloat(v[" << vsrc2 << "]), asfloat(v[" << vsrc3 << "]));\n";
                } else if (header.shader_stage == 1 && tgt == 12) { // POS0 = 12
                    out << "    vs_out.pos = float4(asfloat(v[" << vsrc0 << "]), asfloat(v[" << vsrc1
                        << "]), asfloat(v[" << vsrc2 << "]), asfloat(v[" << vsrc3 << "]));\n";
                }
                break;
            }
            case Rdna2Encoding::SOPP: {
                if (inst.opcode == 0x01) { // s_endpgm
                    if (header.shader_stage == 0) out << "    return ps_out;\n";
                    else if (header.shader_stage == 1) out << "    return vs_out;\n";
                    else out << "    return;\n";
                }
                break;
            }
            default:
                break;
        }
    }

    out << "}\n";
    return out.str();
}

}