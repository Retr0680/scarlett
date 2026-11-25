#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/gx12/pso_cache.hpp"

namespace scarlett::gx12 {

// Static pointer initialized on device start
static PsoCacheManager* g_pso_manager = nullptr;

static HRESULT __stdcall Dev_CreateGraphicsPipelineState(
    XboxDeviceImpl* This,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
    REFIID /*riid*/,
    void** ppPipelineState) {

    if (!g_pso_manager && This->gx12_ctx) {
        g_pso_manager = new PsoCacheManager(This->gx12_ctx);
    }

    if (g_pso_manager) {
        return g_pso_manager->CreateGraphicsPipelineStateX(pDesc, reinterpret_cast<ID3D12PipelineState**>(ppPipelineState));
    }
    return E_FAIL;
}

static HRESULT __stdcall Dev_CreateComputePipelineState(
    XboxDeviceImpl* This,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
    REFIID /*riid*/,
    void** ppPipelineState) {

    if (!g_pso_manager && This->gx12_ctx) {
        g_pso_manager = new PsoCacheManager(This->gx12_ctx);
    }

    if (g_pso_manager) {
        return g_pso_manager->CreateComputePipelineStateX(pDesc, reinterpret_cast<ID3D12PipelineState**>(ppPipelineState));
    }
    return E_FAIL;
}

}