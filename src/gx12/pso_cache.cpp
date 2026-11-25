#include "scarlett/gx12/pso_cache.hpp"
#include <cstdio>
#include <sstream>
#include <iomanip>

namespace scarlett::gx12 {

std::string PsoCacheManager::HashPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc) noexcept {
    std::ostringstream ss;
    // Hash key features (such as RTV/DSV formats, topology, and bytecode pointer addresses)
    ss << std::hex
       << desc->VS.BytecodeLength << "_" << reinterpret_cast<uintptr_t>(desc->VS.pShaderBytecode) << "_"
       << desc->PS.BytecodeLength << "_" << reinterpret_cast<uintptr_t>(desc->PS.pShaderBytecode) << "_"
       << desc->DSVFormat << "_" << desc->NumRenderTargets;
    return ss.str();
}

HRESULT PsoCacheManager::CreateGraphicsPipelineStateX(
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pXboxDesc,
    ID3D12PipelineState** ppHostPso) noexcept {

    if (!pXboxDesc || !ppHostPso) return E_INVALIDARG;

    const std::string pso_hash = HashPipelineState(pXboxDesc);

    {
        std::scoped_lock lock(cache_mutex_);
        if (auto it = pso_cache_.find(pso_hash); it != pso_cache_.end()) {
            *ppHostPso = it->second.host_pso.Get();
            (*ppHostPso)->AddRef();
            return S_OK;
        }
    }

    std::fprintf(stdout, "[PSO_CACHE] Miss detected. Compiling new Pipeline State Object on Host...\n");

    // Reconstruct the pipeline state descriptor to match standard PC D3D12
    D3D12_GRAPHICS_PIPELINE_STATE_DESC host_desc = *pXboxDesc;

    // Lift Vertex Shader to standard PC SM 6.6 DXIL
    if (pXboxDesc->VS.pShaderBytecode && pXboxDesc->VS.BytecodeLength > 0) {
        auto vs_span = std::span<const uint8_t>(
            static_cast<const uint8_t*>(pXboxDesc->VS.pShaderBytecode), pXboxDesc->VS.BytecodeLength);
        auto vs_lift_res = shader_lifter::Xs2ShaderLifter::LiftToHostDxil(vs_span);
        if (vs_lift_res) {
            host_desc.VS.pShaderBytecode = vs_lift_res->data();
            host_desc.VS.BytecodeLength  = vs_lift_res->size();
        }
    }

    // Lift Pixel Shader to standard PC SM 6.6 DXIL
    if (pXboxDesc->PS.pShaderBytecode && pXboxDesc->PS.BytecodeLength > 0) {
        auto ps_span = std::span<const uint8_t>(
            static_cast<const uint8_t*>(pXboxDesc->PS.pShaderBytecode), pXboxDesc->PS.BytecodeLength);
        auto ps_lift_res = shader_lifter::Xs2ShaderLifter::LiftToHostDxil(ps_span);
        if (ps_lift_res) {
            host_desc.PS.pShaderBytecode = ps_lift_res->data();
            host_desc.PS.BytecodeLength  = ps_lift_res->size();
        }
    }

    // Compile on the Host device
    ComPtr<ID3D12PipelineState> compiled_pso;
    HRESULT hr = ctx_->GetHostDevice()->CreateGraphicsPipelineState(&host_desc, IID_PPV_ARGS(&compiled_pso));
    if (FAILED(hr)) {
        std::fprintf(stderr, "[PSO_CACHE] Failed to compile graphics PSO! HRESULT: 0x%08lX\n", hr);
        return hr;
    }

    *ppHostPso = compiled_pso.Get();
    (*ppHostPso)->AddRef();

    std::scoped_lock lock(cache_mutex_);
    pso_cache_.emplace(pso_hash, XboxPsoCacheEntry{ .host_pso = compiled_pso });

    std::fprintf(stdout, "[PSO_CACHE] Successfully compiled and cached Pipeline State Object.\n");
    return S_OK;
}

HRESULT PsoCacheManager::CreateComputePipelineStateX(
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pXboxDesc,
    ID3D12PipelineState** ppHostPso) noexcept {

    if (!pXboxDesc || !ppHostPso) return E_INVALIDARG;

    D3D12_COMPUTE_PIPELINE_STATE_DESC host_desc = *pXboxDesc;

    // Lift Compute Shader to standard PC SM 6.6 DXIL
    if (pXboxDesc->CS.pShaderBytecode && pXboxDesc->CS.BytecodeLength > 0) {
        auto cs_span = std::span<const uint8_t>(
            static_cast<const uint8_t*>(pXboxDesc->CS.pShaderBytecode), pXboxDesc->CS.BytecodeLength);
        auto cs_lift_res = shader_lifter::Xs2ShaderLifter::LiftToHostDxil(cs_span);
        if (cs_lift_res) {
            host_desc.CS.pShaderBytecode = cs_lift_res->data();
            host_desc.CS.BytecodeLength  = cs_lift_res->size();
        }
    }

    return ctx_->GetHostDevice()->CreateComputePipelineState(&host_desc, IID_PPV_ARGS(ppHostPso));
}

}