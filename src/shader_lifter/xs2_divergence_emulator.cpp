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

        if (!divergence_stack_.empty() && block->id == divergence_stack_.back().merge_block_id) {
            indent_level_--;
            hlsl << GetIndent() << "} // Reconverge at Block #" << block->id << "\n\n";
            divergence_stack_.pop_back();
        }

        hlsl << GetIndent() << "// Basic Block #" << block->id << " [PC: 0x"
             << std::hex << block->start_pc << " - 0x" << block->end_pc << std::dec << "]\n";

        for (const auto& inst : block->instructions) {
            if (inst.op_type == Rdna2OpcodeType::BranchDivergentFork) {
                uint32_t saved_s_reg = 4;
                uint32_t src_vcc = 106;

                hlsl << GetIndent() << "uint2 " << MapRegisterToVariable(saved_s_reg, false)
                     << "_" << MapRegisterToVariable(saved_s_reg + 1, false) << " = EXEC;\n";

                hlsl << GetIndent() << "EXEC = EXEC & " << MapRegisterToVariable(src_vcc, false) << ";\n";
                hlsl << GetIndent() << "if (any(EXEC != 0)) {\n";

                DivergentStackFrame frame{};
                frame.saved_exec_reg_idx = saved_s_reg;
                frame.fork_block_id = block->id;
                frame.merge_block_id = block->merge_block_id;
                frame.is_else_path_active = false;
                divergence_stack_.push_back(frame);

                indent_level_++;
            }
            else if (!divergence_stack_.empty() &&
                     inst.disassembly == "s_andn2_b64" &&
                     !divergence_stack_.back().is_else_path_active) {

                indent_level_--;
                hlsl << GetIndent() << "} else {\n";
                indent_level_++;

                uint32_t saved_s_reg = divergence_stack_.back().saved_exec_reg_idx;
                hlsl << GetIndent() << "EXEC = " << MapRegisterToVariable(saved_s_reg, false)
                     << "_" << MapRegisterToVariable(saved_s_reg + 1, false) << " & ~EXEC;\n";

                divergence_stack_.back().is_else_path_active = true;
            }
            // Emit SM 6.6 Bindless Texture Sample from T# (s[srsrc+9]) and S# (s[ssamp+3])
            else if (inst.op_type == Rdna2OpcodeType::ImageSample) {
                const uint32_t t_bindless_sgpr = inst.mimg_srsrc + 9; // WORD9 holds host ResourceDescriptorHeap index
                const uint32_t s_bindless_sgpr = inst.mimg_ssamp + 3; // WORD3 high 16b holds SamplerDescriptorHeap index
                hlsl << GetIndent() << "// " << inst.disassembly << "\n";
                hlsl << GetIndent() << "Texture2D<float4> tex_" << inst.pc_offset
                     << " = ResourceDescriptorHeap[s" << t_bindless_sgpr << "];\n";
                hlsl << GetIndent() << "SamplerState samp_" << inst.pc_offset
                     << " = SamplerDescriptorHeap[s" << s_bindless_sgpr << " >> 16];\n";
                if (inst.mimg_lz) {
                    hlsl << GetIndent() << "float4 v" << static_cast<uint32_t>(inst.mimg_vdst)
                         << "_rgba = tex_" << inst.pc_offset << ".SampleLevel(samp_" << inst.pc_offset
                         << ", float2(v" << static_cast<uint32_t>(inst.mimg_vaddr)
                         << ", v" << static_cast<uint32_t>(inst.mimg_vaddr + 1) << "), 0.0f);\n";
                } else {
                    hlsl << GetIndent() << "float4 v" << static_cast<uint32_t>(inst.mimg_vdst)
                         << "_rgba = tex_" << inst.pc_offset << ".Sample(samp_" << inst.pc_offset
                         << ", float2(v" << static_cast<uint32_t>(inst.mimg_vaddr)
                         << ", v" << static_cast<uint32_t>(inst.mimg_vaddr + 1) << "));\n";
                }
            }
            else if (inst.op_type == Rdna2OpcodeType::ImageLoad) {
                const uint32_t t_bindless_sgpr = inst.mimg_srsrc + 9;
                hlsl << GetIndent() << "// " << inst.disassembly << "\n";
                hlsl << GetIndent() << "Texture2D<float4> tex_" << inst.pc_offset
                     << " = ResourceDescriptorHeap[s" << t_bindless_sgpr << "];\n";
                hlsl << GetIndent() << "float4 v" << static_cast<uint32_t>(inst.mimg_vdst)
                     << "_rgba = tex_" << inst.pc_offset << ".Load(int3(v"
                     << static_cast<uint32_t>(inst.mimg_vaddr) << ", v"
                     << static_cast<uint32_t>(inst.mimg_vaddr + 1) << ", 0));\n";
            }
            else if (inst.op_type == Rdna2OpcodeType::Generic) {
                hlsl << GetIndent() << "/* Emulated GFX10 ISA: 0x" << std::hex << inst.raw_bytes << std::dec << " */\n";
            }
            else if (inst.op_type == Rdna2OpcodeType::EndProgram) {
                hlsl << GetIndent() << "return;\n";
            }
        }
    }

    while (!divergence_stack_.empty()) {
        indent_level_--;
        hlsl << GetIndent() << "} // Forced Reconverge on Stack Exit\n";
        divergence_stack_.pop_back();
    }

    hlsl << "}\n";
    return hlsl.str();


}

std::string Xs2DivergenceEmulator::LiftVertexShader(
    const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) {
    std::ostringstream hlsl;
    hlsl << "void LiftedVertexEntry() {\n";
    hlsl << "    float v[16];\n";
    hlsl << "    [unroll] for (uint i = 0; i < 16; ++i) v[i] = 0.0f;\n";
    hlsl << "    v[0] = float(vertex_id);\n\n";

    for (const auto& block : cfg_blocks) {
        for (const auto& inst : block->instructions) {
            if (inst.op_type == Rdna2OpcodeType::MubufLoad && (inst.buf_dst + 3) < 16) {
                const uint32_t v_bindless_sgpr = inst.buf_srsrc + 3;
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    ByteAddressBuffer vbuf_" << inst.pc_offset << " = ResourceDescriptorHeap[s" << v_bindless_sgpr << "];\n";
                hlsl << "    uint addr_" << inst.pc_offset << " = "
                     << (inst.buf_idxen ? ("(uint(v[" + std::to_string(inst.buf_vaddr & 0xFu) + "]) * 16u) + ") : "")
                     << inst.buf_offset << "u;\n";
                hlsl << "    float4 vdata_" << inst.pc_offset << " = asfloat(vbuf_" << inst.pc_offset << ".Load4(addr_" << inst.pc_offset << "));\n";
                hlsl << "    v[" << (inst.buf_dst + 0) << "] = vdata_" << inst.pc_offset << ".x;\n";
                hlsl << "    v[" << (inst.buf_dst + 1) << "] = vdata_" << inst.pc_offset << ".y;\n";
                hlsl << "    v[" << (inst.buf_dst + 2) << "] = vdata_" << inst.pc_offset << ".z;\n";
                hlsl << "    v[" << (inst.buf_dst + 3) << "] = vdata_" << inst.pc_offset << ".w;\n";
            } else if (inst.op_type == Rdna2OpcodeType::SmemBufferLoad) {
                const uint32_t v_bindless_sgpr = inst.buf_srsrc + 3;
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    ByteAddressBuffer cbuf_" << inst.pc_offset << " = ResourceDescriptorHeap[s" << v_bindless_sgpr << "];\n";
                hlsl << "    uint4 cdata_" << inst.pc_offset << " = cbuf_" << inst.pc_offset << ".Load4(" << inst.buf_offset << "u);\n";
                hlsl << "    v[12] = asfloat(cdata_" << inst.pc_offset << ".x); v[13] = asfloat(cdata_" << inst.pc_offset << ".y);\n";
                hlsl << "    v[14] = asfloat(cdata_" << inst.pc_offset << ".z); v[15] = asfloat(cdata_" << inst.pc_offset << ".w);\n";
            } else if (inst.op_type == Rdna2OpcodeType::VopAlu && inst.alu_vdst < 16) {
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    v[" << static_cast<uint32_t>(inst.alu_vdst) << "] = " << inst.alu_expr << ";\n";
            } else if (inst.op_type == Rdna2OpcodeType::Export) {
                hlsl << "    // " << inst.disassembly << "\n";
                if (inst.exp_target == 12) { // pos0
                    if (inst.exp_en & 0x1) hlsl << "    exp_pos0.x = v[" << (inst.exp_vsrc[0] & 0xFu) << "];\n";
                    if (inst.exp_en & 0x2) hlsl << "    exp_pos0.y = v[" << (inst.exp_vsrc[1] & 0xFu) << "];\n";
                    if (inst.exp_en & 0x4) hlsl << "    exp_pos0.z = v[" << (inst.exp_vsrc[2] & 0xFu) << "];\n";
                    if (inst.exp_en & 0x8) hlsl << "    exp_pos0.w = v[" << (inst.exp_vsrc[3] & 0xFu) << "];\n";
                } else if (inst.exp_target == 32) { // param0 (TEXCOORD0)
                    if (inst.exp_en & 0x1) hlsl << "    exp_param0.x = v[" << (inst.exp_vsrc[0] & 0xFu) << "];\n";
                    if (inst.exp_en & 0x2) hlsl << "    exp_param0.y = v[" << (inst.exp_vsrc[1] & 0xFu) << "];\n";
                }
            } else if (inst.op_type == Rdna2OpcodeType::EndProgram) {
                hlsl << "    return;\n";
            }
        }
    }
    hlsl << "}\n";
    return hlsl.str();
}

std::string Xs2DivergenceEmulator::LiftPixelShader(
    const std::vector<std::unique_ptr<BasicBlock>>& cfg_blocks) {
    std::ostringstream hlsl;
    hlsl << "void LiftedPixelEntry() {\n";
    hlsl << "    float v[16];\n";
    hlsl << "    [unroll] for (uint i = 0; i < 16; ++i) v[i] = 0.0f;\n\n";

    for (const auto& block : cfg_blocks) {
        for (const auto& inst : block->instructions) {
            if (inst.op_type == Rdna2OpcodeType::Vinterp && inst.alu_vdst < 16) {
                const char* comp = (inst.vintrp_chan == 0) ? "interp_uv.x" : "interp_uv.y";
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    v[" << static_cast<uint32_t>(inst.alu_vdst) << "] = " << comp << ";\n";
            } else if (inst.op_type == Rdna2OpcodeType::VopAlu && inst.alu_vdst < 16) {
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    v[" << static_cast<uint32_t>(inst.alu_vdst) << "] = " << inst.alu_expr << ";\n";
            } else if (inst.op_type == Rdna2OpcodeType::ImageSample && (inst.mimg_vdst + 3) < 16) {
                const uint32_t t_sgpr = inst.mimg_srsrc + 9;
                const uint32_t s_sgpr = inst.mimg_ssamp + 3;
                hlsl << "    // " << inst.disassembly << "\n";
                hlsl << "    Texture2D<float4> tex_" << inst.pc_offset << " = ResourceDescriptorHeap[s" << t_sgpr << "];\n";
                hlsl << "    SamplerState samp_" << inst.pc_offset << " = SamplerDescriptorHeap[s" << s_sgpr << " >> 16];\n";
                hlsl << "    float4 sample_" << inst.pc_offset << " = tex_" << inst.pc_offset
                     << ".SampleLevel(samp_" << inst.pc_offset
                     << ", float2(v[" << (inst.mimg_vaddr & 0xFu) << "], v[" << ((inst.mimg_vaddr + 1) & 0xFu) << "]), 0.0f);\n";
                hlsl << "    v[" << (inst.mimg_vdst + 0) << "] = sample_" << inst.pc_offset << ".x;\n";
                hlsl << "    v[" << (inst.mimg_vdst + 1) << "] = sample_" << inst.pc_offset << ".y;\n";
                hlsl << "    v[" << (inst.mimg_vdst + 2) << "] = sample_" << inst.pc_offset << ".z;\n";
                hlsl << "    v[" << (inst.mimg_vdst + 3) << "] = sample_" << inst.pc_offset << ".w;\n";
            } else if (inst.op_type == Rdna2OpcodeType::Export && inst.exp_target == 0) { // mrt0
                hlsl << "    // " << inst.disassembly << "\n";
                if (inst.exp_en & 0x1) hlsl << "    exp_mrt0.x = v[" << (inst.exp_vsrc[0] & 0xFu) << "];\n";
                if (inst.exp_en & 0x2) hlsl << "    exp_mrt0.y = v[" << (inst.exp_vsrc[1] & 0xFu) << "];\n";
                if (inst.exp_en & 0x4) hlsl << "    exp_mrt0.z = v[" << (inst.exp_vsrc[2] & 0xFu) << "];\n";
                if (inst.exp_en & 0x8) hlsl << "    exp_mrt0.w = v[" << (inst.exp_vsrc[3] & 0xFu) << "];\n";
            } else if (inst.op_type == Rdna2OpcodeType::EndProgram) {
                hlsl << "    return;\n";
            }
        }
    }
    hlsl << "}\n";
    return hlsl.str();
}

std::string Xs2DivergenceEmulator::WrapForSm66Compilation(const std::string& lifted_body) {
    std::string preamble =
        "// Scarlett Auto-Generated SM 6.6 Wave64 Execution Wrapper\n"
        "[[vk::binding(0, 0)]] ByteAddressBuffer sgpr_bank : register(t0);\n"
        "[[vk::binding(1, 0)]] RWByteAddressBuffer vgpr_bank : register(u0);\n\n"
        "static uint s17;\n"
        "static uint s19;\n"
        "static uint2 s106;\n"
        "static float v4;\n"
        "static float v5;\n"
        "static float4 v0_rgba;\n\n";

    std::string entry =
        "[numthreads(64, 1, 1)]\n"
        "void ScarlettWave64ComputeMain(uint3 tid : SV_DispatchThreadID, uint lane : SV_GroupIndex) {\n"
        "    s17     = sgpr_bank.Load(17 * 4);\n"
        "    s19     = sgpr_bank.Load(19 * 4);\n"
        "    s106    = uint2(sgpr_bank.Load(106 * 4), sgpr_bank.Load(107 * 4));\n"
        "    uint lane_base = tid.x * 16;\n"
        "    v4      = asfloat(vgpr_bank.Load(lane_base + 0));\n"
        "    v5      = asfloat(vgpr_bank.Load(lane_base + 4));\n"
        "    v0_rgba = float4(0.0f, 0.0f, 0.0f, 0.0f);\n"
        "    LiftedShaderEntry();\n"
        "    vgpr_bank.Store4(lane_base + 0, asuint(v0_rgba));\n"
        "}\n";

    return preamble + lifted_body + "\n" + entry;
}


std::string Xs2DivergenceEmulator::WrapForSm66VertexShader(const std::string& lifted_body) {
    std::string hlsl =
        "// Scarlett Auto-Generated SM 6.6 RDNA2 Vertex Shader (vs_6_6)\n"
        "[[vk::binding(0, 0)]] ByteAddressBuffer sgpr_bank : register(t0);\n\n"
        "struct ScarlettVSOut {\n"
        "    float4 pos : SV_Position;\n"
        "    float2 uv  : TEXCOORD0;\n"
        "};\n\n"
        "static uint s3;\n"
        "static uint s7;\n"
        "static uint vertex_id;\n"
        "static float4 exp_pos0;\n"
        "static float2 exp_param0;\n\n"
        + lifted_body + "\n\n"
        "ScarlettVSOut ScarlettVertexMain(uint vid : SV_VertexID) {\n"
        "    s3 = sgpr_bank.Load(3 * 4);\n"
        "    s7 = sgpr_bank.Load(7 * 4);\n"
        "    vertex_id = vid;\n"
        "    exp_pos0 = float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
        "    exp_param0 = float2(0.0f, 0.0f);\n"
        "    LiftedVertexEntry();\n"
        "    ScarlettVSOut o;\n"
        "    o.pos = exp_pos0;\n"
        "    o.uv  = exp_param0;\n"
        "    return o;\n"
        "}\n";
    return hlsl;
}

std::string Xs2DivergenceEmulator::WrapForSm66PixelShader(const std::string& lifted_body) {
    std::string hlsl =
        "// Scarlett Auto-Generated SM 6.6 RDNA2 Pixel Shader (ps_6_6)\n"
        "[[vk::binding(0, 0)]] ByteAddressBuffer sgpr_bank : register(t0);\n\n"
        "struct ScarlettVSOut {\n"
        "    float4 pos : SV_Position;\n"
        "    float2 uv  : TEXCOORD0;\n"
        "};\n\n"
        "static uint s17;\n"
        "static uint s19;\n"
        "static float2 interp_uv;\n"
        "static float4 exp_mrt0;\n\n"
        + lifted_body + "\n\n"
        "float4 ScarlettPixelMain(ScarlettVSOut pin) : SV_Target0 {\n"
        "    s17 = sgpr_bank.Load(17 * 4);\n"
        "    s19 = sgpr_bank.Load(19 * 4);\n"
        "    interp_uv = pin.uv;\n"
        "    exp_mrt0 = float4(0.0f, 0.0f, 0.0f, 1.0f);\n"
        "    LiftedPixelEntry();\n"
        "    return exp_mrt0;\n"
        "}\n";
    return hlsl;
}

} // namespace scarlett::shader_lifter
