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
        impl->AddRef();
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

// Intercepts CreateShaderResourceView to handle raw 64-byte AMD hardware descriptors
static void SCARLETT_MS_ABI Dev_CreateShaderResourceView(
    void* pThis,
    ID3D12Resource* pResource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !impl->desc_mat || DestDescriptor.ptr == 0) return;

    void* guest_slot = reinterpret_cast<void*>(DestDescriptor.ptr);
    if (pResource || pDesc) {
        // High-level path: host or guest provides the resources; construct GFX10.3 hardware state
        impl->desc_mat->MaterializeSrvInGuestMemory(pResource, pDesc, guest_slot);
    } else {
        // Console-direct path: the guest precompiled shader already pre-populated the raw 
        // GFX10.3 SQ_IMG_RSRC words at DestDescriptor.ptr; materialize the bindless index in-place
        impl->desc_mat->MaterializeRawConsoleDescriptorInPlace(guest_slot);
    }
}

// Maps CreatePlacementResourceX directly into the unified virtual graphics memory allocation
static HRESULT SCARLETT_MS_ABI Dev_CreatePlacementResourceX(
    void* pThis,
    const void* pAllocationInfo,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialState,
    const D3D12_CLEAR_VALUE* pOptimizedClearValue,
    REFIID riid,
    void** ppvResource) {

    auto* impl = static_cast<XboxDeviceImpl*>(pThis);
    if (!impl || !ppvResource || !pDesc) return E_INVALIDARG;

    // Retrieve the base guest physical page list pointer from allocation info
    // Xbox GDK passes an array of pages or physical address at offset +0x00
    const uint64_t* pGpuAddressField = static_cast<const uint64_t*>(pAllocationInfo);
    const uint64_t gpu_va = pGpuAddressField ? *pGpuAddressField : 0x20000020000ULL;

    std::fprintf(stdout,
        "[D3D12.X] CreatePlacementResourceX -> Size: %llu bytes | Format: %u | Target VA: 0x%012llX\n",
        static_cast<unsigned long long>(pDesc->Width),
        static_cast<unsigned int>(pDesc->Format),
        static_cast<unsigned long long>(gpu_va));

    // Materialize a standard virtual placement wrapper
    auto* mock_res = new XboxResourceImpl();
    mock_res->gpu_va = gpu_va;

    *ppvResource = mock_res;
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
// 2. XboxResourceImpl COM Interface Methods
// -----------------------------------------------------------------------------

HRESULT SCARLETT_MS_ABI XboxResourceImpl::QueryInterface(REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (riid == IID_IUnknown) {
        *ppvObject = this;
        AddRef();
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

ULONG SCARLETT_MS_ABI XboxResourceImpl::AddRef() {
    return ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

ULONG SCARLETT_MS_ABI XboxResourceImpl::Release() {
    const ULONG rem = ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        delete this;
    }
    return rem;
}

HRESULT SCARLETT_MS_ABI XboxResourceImpl::Map(UINT Subresource, const void* pReadRange, void** ppData) {
    if (!ppData) return E_POINTER;
    // For emulated unified memory, map directly to our 64 GB host virtual arena range
    *ppData = reinterpret_cast<void*>(gpu_va);
    return S_OK;
}

void SCARLETT_MS_ABI XboxResourceImpl::Unmap(UINT /*Subresource*/, const void* /*pWrittenRange*/) {
    // No-op under coherent unified memory architecture
}

D3D12_GPU_VIRTUAL_ADDRESS SCARLETT_MS_ABI XboxResourceImpl::GetGPUVirtualAddress() {
    return gpu_va;
}

// -----------------------------------------------------------------------------
// 3. Central XboxDeviceImpl Allocator Interface
// -----------------------------------------------------------------------------

XboxDeviceImpl::XboxDeviceImpl() noexcept {
    ref_count.store(1, std::memory_order_relaxed);
}

XboxDeviceImpl::~XboxDeviceImpl() {
    delete desc_mat;
    delete display_eng;
    delete gx12_ctx;
}

}