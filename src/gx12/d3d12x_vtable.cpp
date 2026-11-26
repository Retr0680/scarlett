#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <cstdio>

namespace scarlett::gx12 {

static HRESULT __stdcall Dev_QueryInterface(XboxDeviceImpl* This, REFIID /*riid*/, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    // On Xbox monolithic D3D12.X, all ID3D12Device* IIDs resolve to the same monolithic object
    *ppvObject = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

static ULONG __stdcall Dev_AddRef(XboxDeviceImpl* This) {
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

static ULONG __stdcall Dev_Release(XboxDeviceImpl* This) {
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) delete This;
    return rem;
}

// Intercepts Xbox-specific zero-copy placement resource creation directly over MEM_GRAPHICS VAs
static HRESULT __stdcall Dev_CreatePlacementResourceX(
    XboxDeviceImpl* This,
    void* pUnifiedMemoryAddress,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    REFIID riid,
    void** ppvResource) {

    if (!pDesc || !ppvResource) return E_INVALIDARG;

    // 1. If it's a BUFFER over 64KB-aligned MEM_GRAPHICS, bind it zero-copy via OpenExistingHeapFromAddress
    const uintptr_t guest_va = reinterpret_cast<uintptr_t>(pUnifiedMemoryAddress);
    if (pDesc->Dimension == D3D12_RESOURCE_DIMENSION_BUFFER && (guest_va & 0xFFFF) == 0) {
        const size_t aligned_sz = (pDesc->Width + 0xFFFFULL) & ~0xFFFFULL;
        This->gx12_ctx->RegisterGraphicsMemoryRange(pUnifiedMemoryAddress, aligned_sz);
    }

    // 2. Create the backing host D3D12 resource so RTV/DSV/SRV descriptors have a valid COM object
    D3D12_HEAP_PROPERTIES default_heap{
        .Type                 = D3D12_HEAP_TYPE_DEFAULT,
        .CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN,
        .MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN,
        .CreationNodeMask     = 1,
        .VisibleNodeMask      = 1
    };

    return This->gx12_ctx->GetHostDevice()->CreateCommittedResource(
        &default_heap,
        D3D12_HEAP_FLAG_NONE,
        pDesc,
        InitialState,
        pOptimizedClearValue,
        riid,
        ppvResource);
}

// Intercepts CreateShaderResourceView where Xbox passes a raw 64-byte MEM_GRAPHICS pointer in DestDescriptor.ptr!
static void __stdcall Dev_CreateShaderResourceView(
    XboxDeviceImpl* This,
    ID3D12Resource* pResource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {

    // Check if DestDescriptor.ptr points inside the Guest 64 GB MEM_GRAPHICS Unified Arena
    auto* guest_rdna2_desc = reinterpret_cast<Rdna2ImageDescriptor*>(DestDescriptor.ptr);
    if (guest_rdna2_desc && DestDescriptor.ptr >= 0x0000020000000000ULL) {
        D3D12_CPU_DESCRIPTOR_HANDLE host_cpu_handle{};
        const uint32_t bindless_idx = This->gx12_ctx->AllocateBindlessSrvSlot(&host_cpu_handle);
        This->gx12_ctx->GetHostDevice()->CreateShaderResourceView(pResource, pDesc, host_cpu_handle);

        // Stamp our SM 6.6 bindless handle directly into the guest's 64-byte memory block at +0x20..+0x24
        guest_rdna2_desc->hle_magic        = 0x53434152; // 'SCAR'
        guest_rdna2_desc->bindless_srv_idx = bindless_idx;
        return;
    }

    This->gx12_ctx->GetHostDevice()->CreateShaderResourceView(pResource, pDesc, DestDescriptor);
}

static HRESULT __stdcall Dev_SetFrameIntervalX(
    XboxDeviceImpl* This,
    ID3D12Resource* const* ppResources,
    uint32_t NumResources,
    uint32_t FrameIntervalMicroSeconds,
    uint32_t Flags) {
    return This->display_eng->SetFrameIntervalX(ppResources, NumResources, FrameIntervalMicroSeconds, Flags);
}

static HRESULT __stdcall Dev_ScheduleFrameEventX(
    XboxDeviceImpl* This,
    uint32_t Type,
    uint64_t MicrosecondsOffset,
    HANDLE hEventToSignal,
    uint32_t Flags) {
    return This->display_eng->ScheduleFrameEventX(Type, MicrosecondsOffset, hEventToSignal, Flags);
}

static HRESULT __stdcall Dev_WaitFrameEventX(
    XboxDeviceImpl* This,
    uint32_t Type,
    uint32_t TimeoutInMs,
    const void* pReserved,
    uint32_t Flags,
    D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken) {
    return This->display_eng->WaitFrameEventX(Type, TimeoutInMs, pReserved, Flags, pFramePipelineToken);
}

static const ID3D12DeviceXboxVtbl kDeviceVtbl = {
    &Dev_QueryInterface,
    &Dev_AddRef,
    &Dev_Release,
    nullptr, nullptr, nullptr, nullptr,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    &Dev_CreateShaderResourceView,
    nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr,
    &Dev_CreatePlacementResourceX,
    &Dev_SetFrameIntervalX,
    &Dev_ScheduleFrameEventX,
    &Dev_WaitFrameEventX
};

HRESULT SCARLETT_MS_ABI HLE_D3D12XboxCreateDevice(
    IUnknown* /*pAdapter*/,
    const D3D12XBOX_CREATE_DEVICE_PARAMETERS* /*pCreateParams*/,
    REFIID /*riid*/,
    void** ppDevice) {
    if (!ppDevice) return E_POINTER;

    auto* impl        = new XboxDeviceImpl();
    impl->vtbl        = &kDeviceVtbl;
    impl->gx12_ctx    = new Gx12Context();
    impl->display_eng = new ScarlettDisplayEngine();
    impl->desc_mat    = new Rdna2DescriptorMaterializer(impl->gx12_ctx);

    *ppDevice = impl;
    std::fprintf(stdout, "[D3D12.X] Created monolithic Xbox Device wrapper.\n");
    return S_OK;
}

}