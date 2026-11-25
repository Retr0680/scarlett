#include "scarlett/gx12/d3d12x_cmdlist_vtables.hpp"
#include <cstdio>

namespace scarlett::gx12 {

static HRESULT __stdcall Cmd_QueryInterface(XboxCommandListImpl* This, REFIID, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

static ULONG __stdcall Cmd_AddRef(XboxCommandListImpl* This) {
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

static ULONG __stdcall Cmd_Release(XboxCommandListImpl* This) {
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        if (This->host_list) This->host_list->Release();
        delete This;
    }
    return rem;
}

// Intercepts and translates direct GPU BVH addresses from guest MEM_GRAPHICS to host virtual spaces
static void __stdcall Cmd_SetRaytracingAccelerationStructureX(
    XboxCommandListImpl* This,
    UINT RootParameterIndex,
    D3D12_GPU_VIRTUAL_ADDRESS AccelerationStructureAddress) {

    if (!This->host_list || !This->gx12_ctx) return;

    // Translate the raw guest MEM_GRAPHICS pointer into the actual host WDDM GPU VA
    const D3D12_GPU_VIRTUAL_ADDRESS host_bvh_va = 
        This->gx12_ctx->TranslateGpuVa(AccelerationStructureAddress);

    // Call standard PC D3D12 pipeline to bind the acceleration structure
    This->host_list->SetComputeRootShaderResourceView(RootParameterIndex, host_bvh_va);
}

static void __stdcall Cmd_DecompressColorSurfaceX(
    XboxCommandListImpl* This,
    ID3D12Resource* pResource,
    UINT Subresource) {
    
    if (!This->host_list) return;

    // On standard PC, map the RDNA2 DCC compression metadata layout transition 
    // to a standard resource barrier copy state to decompress in place.
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type                   = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Transition.pResource   = pResource;
    barrier.Transition.Subresource = Subresource;
    barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    barrier.Transition.StateAfter  = D3D12_RESOURCE_STATE_COPY_SOURCE;

    This->host_list->ResourceBarrier(1, &barrier);

    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
    This->host_list->ResourceBarrier(1, &barrier);
}

}