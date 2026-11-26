#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/gx12/rdna2_descriptor.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::gx12 {

// -----------------------------------------------------------------------------
// 1. Monolithic ID3D12DeviceXbox COM Intercept Implementations
// -----------------------------------------------------------------------------

static HRESULT SCARLETT_MS_ABI Dev_QueryInterface(void* pThis, REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (riid == IID_IUnknown) {
        *ppvObject = impl;
        // Since XboxDeviceImpl COM methods are handled at the class boundary,
        // we increment its reference count directly:
        impl->ref_count.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

static ULONG SCARLETT_MS_ABI Dev_AddRef(void* pThis) {
    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    return impl->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

static ULONG SCARLETT_MS_ABI Dev_Release(void* pThis) {
    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    const ULONG rem = impl->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        delete impl;
    }
    return rem;
}

static void SCARLETT_MS_ABI Dev_CreateShaderResourceView(
    void* pThis,
    ID3D12Resource* pResource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !impl->desc_mat || DestDescriptor.ptr == 0) return;

    void* guest_slot = reinterpret_cast<void*>(DestDescriptor.ptr);
    if (pResource || pDesc) {
        impl->desc_mat->MaterializeSrvInGuestMemory(pResource, pDesc, guest_slot);
    } else {
        impl->desc_mat->MaterializeRawConsoleDescriptorInPlace(guest_slot);
    }
}

static HRESULT SCARLETT_MS_ABI Dev_CreatePlacementResourceX(
    void* pThis,
    const void* pAllocationInfo,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES /*InitialState*/,
    const D3D12_CLEAR_VALUE* /*pOptimizedClearValue*/,
    REFIID /*riid*/,
    void** ppvResource) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !ppvResource || !pDesc) return E_INVALIDARG;

    const uint64_t* pGpuAddressField = static_cast<const uint64_t*>(pAllocationInfo);
    const uint64_t gpu_va = pGpuAddressField ? *pGpuAddressField : 0x20000020000ULL;

    std::fprintf(stdout,
        "[D3D12.X] CreatePlacementResourceX -> Size: %llu bytes | Format: %u | Target VA: 0x%012llX\n",
        static_cast<unsigned long long>(pDesc->Width),
        static_cast<unsigned int>(pDesc->Format),
        static_cast<unsigned long long>(gpu_va));

    // Fall back to casting as standard ID3D12Resource under the Xbox vtable wrapper
    *ppvResource = reinterpret_cast<void*>(gpu_va);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_SetFrameIntervalX(
    void* pThis,
    ID3D12Resource* const* ppResources,
    uint32_t NumResources,
    uint32_t FrameIntervalMicroSeconds,
    uint32_t Flags) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->SetFrameIntervalX(
        ppResources, NumResources, FrameIntervalMicroSeconds, Flags);
}

static HRESULT SCARLETT_MS_ABI Dev_ScheduleFrameEventX(
    void* pThis,
    uint32_t Type,
    uint64_t MicrosecondsOffset,
    HANDLE hEventToSignal,
    uint32_t Flags) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->ScheduleFrameEventX(
        Type, MicrosecondsOffset, hEventToSignal, Flags);
}

static HRESULT SCARLETT_MS_ABI Dev_WaitFrameEventX(
    void* pThis,
    uint32_t Type,
    uint32_t TimeoutInMs,
    const void* pReserved,
    uint32_t Flags,
    D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->WaitFrameEventX(
        Type, TimeoutInMs, pReserved, Flags, pFramePipelineToken);
}

// -----------------------------------------------------------------------------
// 3. Central XboxDeviceImpl COM VTable Construction
// -----------------------------------------------------------------------------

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
    const void* /*pCreateParams*/,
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