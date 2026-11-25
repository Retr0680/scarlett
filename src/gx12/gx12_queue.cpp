#include "scarlett/gx12/gx12_queue.hpp"
#include <cstdio>

namespace scarlett::gx12 {

static HRESULT __stdcall Queue_QueryInterface(XboxCommandQueueImpl* This, REFIID, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    *ppvObject = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

static ULONG __stdcall Queue_AddRef(XboxCommandQueueImpl* This) {
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

static ULONG __stdcall Queue_Release(XboxCommandQueueImpl* This) {
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        if (This->host_queue) This->host_queue->Release();
        delete This;
    }
    return rem;
}

static void __stdcall Queue_ExecuteCommandLists(
    XboxCommandQueueImpl* This, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists) {
    if (This->host_queue) {
        This->host_queue->ExecuteCommandLists(NumCommandLists, ppCommandLists);
    }
}

static HRESULT __stdcall Queue_Signal(XboxCommandQueueImpl* This, ID3D12Fence* pFence, UINT64 Value) {
    if (!This->host_queue) return E_FAIL;
    return This->host_queue->Signal(pFence, Value);
}

static HRESULT __stdcall Queue_Wait(XboxCommandQueueImpl* This, ID3D12Fence* pFence, UINT64 Value) {
    if (!This->host_queue) return E_FAIL;
    return This->host_queue->Wait(pFence, Value);
}

static HRESULT __stdcall Queue_PresentX(
    XboxCommandQueueImpl* This,
    UINT PlaneCount,
    const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParameters,
    const D3D12XBOX_PRESENT_PARAMETERS* pPresentParameters) {
    
    if (!This->display_eng) return E_FAIL;
    return This->display_eng->PresentX(PlaneCount, pPlaneParameters, pPresentParameters);
}

static const ID3D12CommandQueueXboxVtbl kQueueVtbl = {
    &Queue_QueryInterface,
    &Queue_AddRef,
    &Queue_Release,
    &Queue_ExecuteCommandLists,
    &Queue_Signal,
    &Queue_Wait,
    &Queue_PresentX
};

HRESULT CreateCommandQueueXbox(
    ID3D12Device10* device,
    const D3D12_COMMAND_QUEUE_DESC* pDesc,
    ScarlettDisplayEngine* display_eng,
    void** ppCommandQueue) {
    
    if (!device || !pDesc || !ppCommandQueue) return E_INVALIDARG;

    ID3D12CommandQueue* host_q = nullptr;
    HRESULT hr = device->CreateCommandQueue(pDesc, IID_PPV_ARGS(&host_q));
    if (FAILED(hr)) return hr;

    auto* impl        = new XboxCommandQueueImpl();
    impl->vtbl        = &kQueueVtbl;
    impl->host_queue  = host_q;
    impl->display_eng = display_eng;
    impl->type        = pDesc->Type;

    *ppCommandQueue = impl;
    return S_OK;
}

}