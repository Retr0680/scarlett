#pragma once
#include <cstdint>
#include <cstddef>
#include <expected>
#include <span>
#include <vector>

namespace scarlett::shader_lifter {

enum class LifterError : uint32_t {
    InvalidContainerMagic,
    CorruptChunkOffsets,
    UnsupportedRdna2Opcode,
    DxilReconstructionFailed
};

// Standard DXBC / Xbox Container Header
struct DxbcContainerHeader {
    uint32_t fourcc;         // 'DXBC' (0x43425844) or 'XBC0'
    uint32_t digest[4];      // MD5-like retail hash (or 0 if BYPASS_HASH)
    uint16_t major_version;  // 1
    uint16_t minor_version;  // 0
    uint32_t container_size;
    uint32_t chunk_count;
};
static_assert(sizeof(DxbcContainerHeader) == 32, "DxbcContainerHeader size mismatch");

// Xbox Series X|S Precompiled RDNA2 ('XS2 ' / 'XSHD') Header
struct Xs2ShaderHeader {
    uint32_t magic;              // 'XS2 ' (0x20325358)
    uint16_t header_version;
    uint8_t  shader_stage;       // 0=PS, 1=VS, 5=CS, 6=MS, 7=AS
    uint8_t  wave_size_log2;     // 5 -> Wave32, 6 -> Wave64
    uint32_t code_size_dwords;   // Length of RDNA2 ISA stream in 32-bit words
    uint32_t code_offset_bytes;  // Offset from start of Xs2ShaderHeader to first ISA instruction
    uint16_t num_sgprs;
    uint16_t num_vgprs;
    uint32_t lds_size_bytes;
    uint32_t user_data_mask;     // Bitmask of active SPI_SHADER_USER_DATA_0..31 SGPRs
    uint32_t user_data_table[16];// Mapping of SGPRs to Root Constants / Root GPU VAs
};
static_assert(sizeof(Xs2ShaderHeader) == 92, "Xs2ShaderHeader ABI layout mismatch");

// Decoded RDNA2 Instruction representation for our SSA Lifter
enum class Rdna2Encoding : uint8_t {
    SOP1, SOP2, SOPK, SOPC, SOPP,
    SMEM,
    VOP1, VOP2, VOP3, VOPC,
    VINTERP,
    DS,
    MUBUF, MTBUF, MIMG,
    EXP,
    FLAT_GLOBAL
};

struct DecodedRdna2Inst {
    uint64_t      pc_byte_offset;
    Rdna2Encoding encoding;
    uint16_t      opcode;
    uint8_t       dword_len; // 1 (32-bit) or 2 (64-bit literal/VOP3/SMEM/MIMG)
    uint32_t      raw_dwords[2];
};

class Xs2ShaderLifter {
public:
    // Inspects a guest shader blob passed to CreateGraphicsPipelineState / CreateComputePipelineState.
    // 1. If a valid DXIL chunk exists alongside XS2, strips XS2, patches Xbox intrinsics, and re-hashes.
    // 2. If only XS2 RDNA2 binary exists, decodes the RDNA2 ISA and lifts to SM 6.6 DXIL.
    static std::expected<std::vector<uint8_t>, LifterError> LiftToHostDxil(
        std::span<const uint8_t> guest_shader_blob);

    // Disassembles/decodes an RDNA2 instruction stream into structured SSA-ready instructions
    static std::expected<std::vector<DecodedRdna2Inst>, LifterError> DecodeRdna2Stream(
        std::span<const uint32_t> isa_dwords);

private:
    static void RecomputeDxbcRetailHash(std::span<uint8_t> container_bytes);
};

}