#include "scarlett/gx12/pso_cache.hpp"
#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include <cstdio>
#include <cstring>
#include <iomanip>
#include <sstream>

namespace scarlett::gx12 {

namespace {

uint64_t HashBytesFnv1a(const void* data, size_t len) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

bool TryExtractOrLiftShaderSpirv(
    const D3D12_SHADER_BYTECODE& bytecode,
    SpirvShaderStage stage,
    BoundSpirvShader& out_shader) {
    if (!bytecode.pShaderBytecode || bytecode.BytecodeLength < 4) {
        return false;
    }

    const auto* bytes = static_cast<const uint8_t*>(bytecode.pShaderBytecode);
    uint32_t first_word = 0;
    std::memcpy(&first_word, bytes, sizeof(first_word));

    // Direct SPIR-V payload (magic 0x07230203)
    if (first_word == 0x07230203U && (bytecode.BytecodeLength % sizeof(uint32_t) == 0)) {
        std::vector<uint32_t> words(bytecode.BytecodeLength / sizeof(uint32_t));
        std::memcpy(words.data(), bytes, bytecode.BytecodeLength);
        std::string entry;
        if (!ValidateSpirvStageBinary(words, stage, &entry)) {
            return false;
        }
        out_shader.stage       = stage;
        out_shader.hash        = HashBytesFnv1a(bytes, bytecode.BytecodeLength);
        out_shader.entry_point = std::move(entry);
        out_shader.spirv_words = std::move(words);
        return true;
    }

    // Raw RDNA2 ISA or XS2 container: lift CFG -> SM 6.6 HLSL -> Vulkan 1.3 SPIR-V
    const uint8_t* isa_bytes = bytes;
    size_t isa_len = bytecode.BytecodeLength;
    if (first_word == 0x20325358U && bytecode.BytecodeLength >= sizeof(shader_lifter::Xs2ShaderHeader)) {
        const auto* xs2 = reinterpret_cast<const shader_lifter::Xs2ShaderHeader*>(bytes);
        if (xs2->code_offset_bytes + static_cast<size_t>(xs2->code_size_dwords) * 4 <= bytecode.BytecodeLength) {
            isa_bytes = bytes + xs2->code_offset_bytes;
            isa_len   = static_cast<size_t>(xs2->code_size_dwords) * 4;
        }
    }

    shader_lifter::DxilSpirvCompiler compiler;
    if (!compiler.IsAvailable()) {
        return false;
    }

    shader_lifter::Xs2CfgParser cfg_parser;
    auto blocks = cfg_parser.BuildControlFlowGraph(isa_bytes, isa_len);
    if (blocks.empty()) {
        return false;
    }

    shader_lifter::Xs2DivergenceEmulator lifter;
    std::string hlsl;
    const wchar_t* entry_w = L"";
    const wchar_t* profile_w = L"";
    if (stage == SpirvShaderStage::Compute) {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(
            lifter.EmulateDivergence(blocks));
        entry_w = L"ScarlettWave64ComputeMain";
        profile_w = L"cs_6_6";
    } else if (stage == SpirvShaderStage::Vertex) {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(
            lifter.LiftVertexShader(blocks));
        entry_w = L"ScarlettVertexMain";
        profile_w = L"vs_6_6";
    } else {
        hlsl = shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(
            lifter.LiftPixelShader(blocks));
        entry_w = L"ScarlettPixelMain";
        profile_w = L"ps_6_6";
    }

    auto spv = compiler.CompileHlslToSpirv(hlsl, entry_w, profile_w);
    if (!spv.success) {
        return false;
    }

    std::string entry_name;
    if (!ValidateSpirvStageBinary(spv.spirv_words, stage, &entry_name)) {
        return false;
    }

    out_shader.stage       = stage;
    out_shader.hash        = HashBytesFnv1a(isa_bytes, isa_len);
    out_shader.entry_point = std::move(entry_name);
    out_shader.spirv_words = std::move(spv.spirv_words);
    return true;
}

} // namespace

std::string PsoCacheManager::HashPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc) noexcept {
    std::ostringstream ss;
    const uint64_t vs_h = (desc->VS.pShaderBytecode && desc->VS.BytecodeLength)
                        ? HashBytesFnv1a(desc->VS.pShaderBytecode, desc->VS.BytecodeLength) : 0ULL;
    const uint64_t ps_h = (desc->PS.pShaderBytecode && desc->PS.BytecodeLength)
                        ? HashBytesFnv1a(desc->PS.pShaderBytecode, desc->PS.BytecodeLength) : 0ULL;
    ss << std::hex << "GFX_" << vs_h << "_" << ps_h << "_" << desc->DSVFormat << "_" << desc->NumRenderTargets;
    return ss.str();
}

std::string PsoCacheManager::HashComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc) noexcept {
    std::ostringstream ss;
    const uint64_t cs_h = (desc->CS.pShaderBytecode && desc->CS.BytecodeLength)
                        ? HashBytesFnv1a(desc->CS.pShaderBytecode, desc->CS.BytecodeLength) : 0ULL;
    ss << std::hex << "CMP_" << cs_h << "_" << desc->NodeMask;
    return ss.str();
}

HRESULT PsoCacheManager::CreateGraphicsPipelineStateX(
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pXboxDesc,
    ID3D12PipelineState** ppHostPso) noexcept {

    if (!pXboxDesc || !ppHostPso) return E_INVALIDARG;

    const std::string pso_hash = HashPipelineState(pXboxDesc);
    {
        std::scoped_lock lock(cache_mutex_);
        if (auto it = pso_cache_.find(pso_hash); it != pso_cache_.end() && it->second.host_pso) {
            *ppHostPso = it->second.host_pso.Get();
            (*ppHostPso)->AddRef();
            return S_OK;
        }
    }

    Gx12GraphicsPipelineState gfx_pso{};
    gfx_pso.pipeline_hash      = HashBytesFnv1a(pso_hash.data(), pso_hash.size());
    gfx_pso.num_render_targets = pXboxDesc->NumRenderTargets;
    for (UINT i = 0; i < 8; ++i) {
        gfx_pso.rtv_formats[i] = pXboxDesc->RTVFormats[i];
    }
    gfx_pso.dsv_format = pXboxDesc->DSVFormat;

    const bool has_vs = TryExtractOrLiftShaderSpirv(pXboxDesc->VS, SpirvShaderStage::Vertex, gfx_pso.vs);
    const bool has_ps = TryExtractOrLiftShaderSpirv(pXboxDesc->PS, SpirvShaderStage::Pixel, gfx_pso.ps);

    // If caller supplied raw SPIR-V with wrong stage or invalid payload, fail strictly
    auto is_raw_spirv = [](const D3D12_SHADER_BYTECODE& bc) {
        if (!bc.pShaderBytecode || bc.BytecodeLength < 4) return false;
        uint32_t w0 = 0;
        std::memcpy(&w0, bc.pShaderBytecode, 4);
        return w0 == 0x07230203U;
    };
    if ((is_raw_spirv(pXboxDesc->VS) && !has_vs) || (is_raw_spirv(pXboxDesc->PS) && !has_ps)) {
        return E_INVALIDARG;
    }

    auto* pso_obj = new (std::nothrow) Gx12PipelineStateObject(std::move(gfx_pso));
    if (!pso_obj) return E_OUTOFMEMORY;

    ComPtr<ID3D12PipelineState> compiled_pso;
    compiled_pso.GetAddressOf()[0] = pso_obj;
    *ppHostPso = pso_obj;
    pso_obj->AddRef();

    {
        std::scoped_lock lock(cache_mutex_);
        XboxPsoCacheEntry entry{};
        entry.host_pso     = compiled_pso;
        entry.graphics_pso = pso_obj->GraphicsPso();
        pso_cache_.emplace(pso_hash, std::move(entry));
    }

    std::fprintf(stdout, "[PSO_CACHE] Compiled Graphics PSO (VS_SPIRV=%zuw, PS_SPIRV=%zuw).\n",
                 pso_obj->GraphicsPso().vs.spirv_words.size(),
                 pso_obj->GraphicsPso().ps.spirv_words.size());
    return S_OK;
}

HRESULT PsoCacheManager::CreateComputePipelineStateX(
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pXboxDesc,
    ID3D12PipelineState** ppHostPso) noexcept {

    if (!pXboxDesc || !ppHostPso) return E_INVALIDARG;

    const std::string pso_hash = HashComputePipelineState(pXboxDesc);
    {
        std::scoped_lock lock(cache_mutex_);
        if (auto it = pso_cache_.find(pso_hash); it != pso_cache_.end() && it->second.host_pso) {
            *ppHostPso = it->second.host_pso.Get();
            (*ppHostPso)->AddRef();
            return S_OK;
        }
    }

    Gx12ComputePipelineState cmp_pso{};
    cmp_pso.pipeline_hash = HashBytesFnv1a(pso_hash.data(), pso_hash.size());

    const bool has_cs = TryExtractOrLiftShaderSpirv(pXboxDesc->CS, SpirvShaderStage::Compute, cmp_pso.cs);
    if (pXboxDesc->CS.pShaderBytecode && pXboxDesc->CS.BytecodeLength >= 4) {
        uint32_t w0 = 0;
        std::memcpy(&w0, pXboxDesc->CS.pShaderBytecode, 4);
        if (w0 == 0x07230203U && !has_cs) {
            return E_INVALIDARG;
        }
    }

    auto* pso_obj = new (std::nothrow) Gx12PipelineStateObject(std::move(cmp_pso));
    if (!pso_obj) return E_OUTOFMEMORY;

    ComPtr<ID3D12PipelineState> compiled_pso;
    compiled_pso.GetAddressOf()[0] = pso_obj;
    *ppHostPso = pso_obj;
    pso_obj->AddRef();

    {
        std::scoped_lock lock(cache_mutex_);
        XboxPsoCacheEntry entry{};
        entry.host_pso    = compiled_pso;
        entry.compute_pso = pso_obj->ComputePso();
        pso_cache_.emplace(pso_hash, std::move(entry));
    }

    std::fprintf(stdout, "[PSO_CACHE] Compiled Compute PSO (CS_SPIRV=%zuw).\n",
                 pso_obj->ComputePso().cs.spirv_words.size());
    return S_OK;
}

HRESULT PsoCacheManager::CreateGraphicsPipelineStateFromSpirv(
    std::span<const uint32_t> vs_spirv_words,
    std::span<const uint32_t> ps_spirv_words,
    ID3D12PipelineState** ppHostPso,
    DXGI_FORMAT rtv_format,
    DXGI_FORMAT dsv_format) noexcept {
    if (!ppHostPso) return E_POINTER;

    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc{};
    desc.VS.pShaderBytecode = vs_spirv_words.data();
    desc.VS.BytecodeLength  = vs_spirv_words.size_bytes();
    desc.PS.pShaderBytecode = ps_spirv_words.data();
    desc.PS.BytecodeLength  = ps_spirv_words.size_bytes();
    desc.NumRenderTargets   = 1;
    desc.RTVFormats[0]      = rtv_format;
    desc.DSVFormat          = dsv_format;
    return CreateGraphicsPipelineStateX(&desc, ppHostPso);
}

HRESULT PsoCacheManager::CreateComputePipelineStateFromSpirv(
    std::span<const uint32_t> cs_spirv_words,
    ID3D12PipelineState** ppHostPso) noexcept {
    if (!ppHostPso) return E_POINTER;

    D3D12_COMPUTE_PIPELINE_STATE_DESC desc{};
    desc.CS.pShaderBytecode = cs_spirv_words.data();
    desc.CS.BytecodeLength  = cs_spirv_words.size_bytes();
    return CreateComputePipelineStateX(&desc, ppHostPso);
}

}
