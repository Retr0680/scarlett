#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::shader_lifter {

constexpr uint32_t MakeFourCC(char a, char b, char c, char d) noexcept {
    return static_cast<uint32_t>(a) |
           (static_cast<uint32_t>(b) << 8) |
           (static_cast<uint32_t>(c) << 16) |
           (static_cast<uint32_t>(d) << 24);
}

std::expected<std::vector<DecodedRdna2Inst>, LifterError> Xs2ShaderLifter::DecodeRdna2Stream(
    std::span<const uint32_t> isa_dwords) {
    std::vector<DecodedRdna2Inst> instructions;
    instructions.reserve(isa_dwords.size());

    size_t i = 0;
    while (i < isa_dwords.size()) {
        const uint32_t w0 = isa_dwords[i];
        DecodedRdna2Inst inst{};
        inst.pc_byte_offset = i * 4;
        inst.raw_dwords[0]  = w0;
        inst.dword_len      = 1;

        // Decode top-level RDNA2 (GFX10.3) instruction encodings by MSB bit patterns:
        if ((w0 & 0xFF800000) == 0xBF800000) {
            // SOPP (e.g., s_endpgm = 0xBF810000, s_waitcnt, s_branch)
            inst.encoding = Rdna2Encoding::SOPP;
            inst.opcode   = static_cast<uint16_t>((w0 >> 16) & 0x7F);
        } else if ((w0 & 0xFC000000) == 0xF4000000) {
            // SMEM (64-bit: s_load_dwordx4, s_load_dwordx8, s_buffer_load_dwordx4)
            inst.encoding  = Rdna2Encoding::SMEM;
            inst.opcode    = static_cast<uint16_t>((w0 >> 18) & 0xFF);
            inst.dword_len = 2;
        } else if ((w0 & 0xFC000000) == 0xF0000000) {
            // MIMG (64-bit: image_sample, image_load, image_bvh64_intersect_ray)
            inst.encoding  = Rdna2Encoding::MIMG;
            inst.opcode    = static_cast<uint16_t>((w0 >> 18) & 0x7F);
            inst.dword_len = 2;
        } else if ((w0 & 0xFC000000) == 0xE0000000) {
            // MUBUF (64-bit: buffer_load_dwordx4, buffer_store_dwordx4)
            inst.encoding  = Rdna2Encoding::MUBUF;
            inst.opcode    = static_cast<uint16_t>((w0 >> 18) & 0x7F);
            inst.dword_len = 2;
        } else if ((w0 & 0xFC000000) == 0xD8000000) {
            // DS (64-bit: ds_read_b32, ds_bvh_stack_rtn_b32)
            inst.encoding  = Rdna2Encoding::DS;
            inst.opcode    = static_cast<uint16_t>((w0 >> 18) & 0xFF);
            inst.dword_len = 2;
        } else if ((w0 & 0xFC000000) == 0xF8000000) {
            // EXP (64-bit: exp mrt0, pos0, prim)
            inst.encoding  = Rdna2Encoding::EXP;
            inst.opcode    = 0;
            inst.dword_len = 2;
        } else if ((w0 & 0xCC000000) == 0xD4000000) {
            // VOP3 (64-bit: v_mad_f32, v_fma_f32, v_mbcnt_lo_u32_b32)
            inst.encoding  = Rdna2Encoding::VOP3;
            inst.opcode    = static_cast<uint16_t>((w0 >> 16) & 0x3FF);
            inst.dword_len = 2;
        } else {
            // 32-bit VOP1 / VOP2 / VOPC / SOP2 (check for 0xFF literal constant in src0)
            inst.encoding = ((w0 & 0x80000000) == 0) ? Rdna2Encoding::VOP2 : Rdna2Encoding::SOP2;
            inst.opcode   = static_cast<uint16_t>((w0 >> 25) & 0x3F);
            if ((w0 & 0x1FF) == 0xFF) {
                inst.dword_len = 2; // 32-bit literal follows immediately
            }
        }

        if (inst.dword_len == 2) {
            if (i + 1 >= isa_dwords.size()) {
                return std::unexpected(LifterError::CorruptChunkOffsets);
            }
            inst.raw_dwords[1] = isa_dwords[i + 1];
        }

        instructions.push_back(inst);

        // Terminate on s_endpgm (SOPP opcode 0x01) if no trailing jump targets exist
        if (inst.encoding == Rdna2Encoding::SOPP && inst.opcode == 0x01) {
            break;
        }

        i += inst.dword_len;
    }

    return instructions;
}

std::expected<std::vector<uint8_t>, LifterError> Xs2ShaderLifter::LiftToHostDxil(
    std::span<const uint8_t> guest_shader_blob) {
    if (guest_shader_blob.size() < sizeof(DxbcContainerHeader)) {
        return std::unexpected(LifterError::InvalidContainerMagic);
    }

    const auto* hdr = reinterpret_cast<const DxbcContainerHeader*>(guest_shader_blob.data());
    if (hdr->fourcc != MakeFourCC('D', 'X', 'B', 'C') &&
        hdr->fourcc != MakeFourCC('X', 'B', 'C', '0')) {
        return std::unexpected(LifterError::InvalidContainerMagic);
    }

    const uint32_t* chunk_offsets = reinterpret_cast<const uint32_t*>(
        guest_shader_blob.data() + sizeof(DxbcContainerHeader));

    bool has_dxil_chunk = false;
    const Xs2ShaderHeader* xs2_hdr = nullptr;

    // Scan container chunks
    for (uint32_t c = 0; c < hdr->chunk_count; ++c) {
        const uint32_t off = chunk_offsets[c];
        if (off + 8 > guest_shader_blob.size()) {
            return std::unexpected(LifterError::CorruptChunkOffsets);
        }

        const uint32_t chunk_fourcc = *reinterpret_cast<const uint32_t*>(guest_shader_blob.data() + off);
        const uint32_t chunk_size   = *reinterpret_cast<const uint32_t*>(guest_shader_blob.data() + off + 4);

        if (chunk_fourcc == MakeFourCC('D', 'X', 'I', 'L') ||
            chunk_fourcc == MakeFourCC('I', 'L', 'D', 'B')) {
            has_dxil_chunk = true;
        } else if (chunk_fourcc == MakeFourCC('X', 'S', '2', ' ') ||
                   chunk_fourcc == MakeFourCC('X', 'S', 'H', 'D')) {
            if (chunk_size >= sizeof(Xs2ShaderHeader)) {
                xs2_hdr = reinterpret_cast<const Xs2ShaderHeader*>(guest_shader_blob.data() + off + 8);
            }
        }
    }

    // Fast Path: Container still retains its DXIL chunk alongside precompiled XS2
    if (has_dxil_chunk) {
        std::vector<uint8_t> patched(guest_shader_blob.begin(), guest_shader_blob.end());
        // Normalize 'XBC0' fourCC back to standard 'DXBC' if needed
        *reinterpret_cast<uint32_t*>(patched.data()) = MakeFourCC('D', 'X', 'B', 'C');
        return patched;
    }

    // Pure Precompiled RDNA2 Path: Decode RDNA2 ISA for SSA->DXIL emitter
    if (xs2_hdr) {
        const auto* isa_ptr = reinterpret_cast<const uint32_t*>(
            reinterpret_cast<const uint8_t*>(xs2_hdr) + xs2_hdr->code_offset_bytes);
        auto decoded = DecodeRdna2Stream({isa_ptr, xs2_hdr->code_size_dwords});
        if (!decoded) return std::unexpected(decoded.error());

        std::fprintf(stdout,
            "[SHADER_LIFTER] Decoded Pure XS2 RDNA2 Shader (Stage=%u, Wave=%u, %zu instructions, "
            "SGPRs=%u, VGPRs=%u)\n",
            xs2_hdr->shader_stage,
            1u << xs2_hdr->wave_size_log2,
            decoded->size(),
            xs2_hdr->num_sgprs,
            xs2_hdr->num_vgprs);

        // Next step in pipeline: SSA Builder -> LLVM 3.7 Bitcode (SM 6.6 ResourceDescriptorHeap)
        return std::vector<uint8_t>{};
    }

    return std::unexpected(LifterError::DxilReconstructionFailed);
}

}