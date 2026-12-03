#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/pso_cache.hpp"
#include "scarlett/gx12/rdna2_descriptor.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <sys/mman.h>
#include <utility>

namespace scarlett::gx12 {

namespace {

class D3D12XResourceShim final : public detail::LinuxComStubBase<ID3D12Resource> {
public:
    D3D12XResourceShim(uint64_t gpu_va, size_t size_bytes) noexcept
        : gpu_va_(gpu_va), size_bytes_(size_bytes) {}

    HRESULT SCARLETT_MS_ABI Map(UINT, const void*, void** ppData) override {
        if (!ppData) return E_POINTER;
        *ppData = reinterpret_cast<void*>(gpu_va_);
        return S_OK;
    }
    void SCARLETT_MS_ABI Unmap(UINT, const void*) override {}
    D3D12_GPU_VIRTUAL_ADDRESS SCARLETT_MS_ABI GetGPUVirtualAddress() override { return gpu_va_; }

    [[nodiscard]] size_t SizeBytes() const noexcept { return size_bytes_; }

private:
    uint64_t gpu_va_     = 0;
    size_t   size_bytes_ = 0;
};

class D3D12XRootSignatureShim final : public detail::LinuxComStubBase<ID3D12RootSignature> {};

class D3D12XCommandQueueShim final : public detail::LinuxComStubBase<ID3D12CommandQueue> {
public:
    explicit D3D12XCommandQueueShim(D3D12_COMMAND_LIST_TYPE type) noexcept : type_(type) {}

    void SCARLETT_MS_ABI ExecuteCommandLists(UINT, ID3D12CommandList* const*) override {}
    HRESULT SCARLETT_MS_ABI Signal(ID3D12Fence* pFence, UINT64 Value) override {
        return pFence ? pFence->Signal(Value) : S_OK;
    }
    HRESULT SCARLETT_MS_ABI Wait(ID3D12Fence*, UINT64) override { return S_OK; }

    [[nodiscard]] D3D12_COMMAND_LIST_TYPE Type() const noexcept { return type_; }

private:
    D3D12_COMMAND_LIST_TYPE type_{};
};

struct D3D12XCommandAllocatorShim {
    const std::array<void*, 16>* vtbl = nullptr;
    std::atomic<ULONG>           ref_count{1};
    XboxDeviceImpl*              device = nullptr;
    D3D12_COMMAND_LIST_TYPE      type   = D3D12_COMMAND_LIST_TYPE_DIRECT;
};

HRESULT SCARLETT_MS_ABI Alloc_QueryInterface(D3D12XCommandAllocatorShim* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI Alloc_AddRef(D3D12XCommandAllocatorShim* This) {
    return This ? (This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI Alloc_Release(D3D12XCommandAllocatorShim* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) delete This;
    return rem;
}

HRESULT SCARLETT_MS_ABI Alloc_GetDevice(D3D12XCommandAllocatorShim* This, REFIID riid, void** ppvDevice) {
    if (!ppvDevice) return E_POINTER;
    if (!This || !This->device || !This->device->vtbl) {
        *ppvDevice = nullptr;
        return E_INVALIDARG;
    }
    (void)riid;
    *ppvDevice = This->device;
    This->device->vtbl->AddRef(This->device);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI Alloc_Reset(D3D12XCommandAllocatorShim* /*This*/) {
    return S_OK;
}

HRESULT SCARLETT_MS_ABI Alloc_StubOk(D3D12XCommandAllocatorShim* /*This*/) {
    return S_OK;
}

const std::array<void*, 16> kAllocatorVtbl = {
    reinterpret_cast<void*>(&Alloc_QueryInterface), // 0 (0x00)
    reinterpret_cast<void*>(&Alloc_AddRef),         // 1 (0x08)
    reinterpret_cast<void*>(&Alloc_Release),        // 2 (0x10)
    reinterpret_cast<void*>(&Alloc_StubOk),         // 3 GetPrivateData
    reinterpret_cast<void*>(&Alloc_StubOk),         // 4 SetPrivateData
    reinterpret_cast<void*>(&Alloc_StubOk),         // 5 SetPrivateDataInterface
    reinterpret_cast<void*>(&Alloc_StubOk),         // 6 SetName
    reinterpret_cast<void*>(&Alloc_GetDevice),      // 7 GetDevice
    reinterpret_cast<void*>(&Alloc_Reset),          // 8 Reset (0x40)
    reinterpret_cast<void*>(&Alloc_StubOk),         // 9
    reinterpret_cast<void*>(&Alloc_StubOk),         // 10
    reinterpret_cast<void*>(&Alloc_StubOk),         // 11
    reinterpret_cast<void*>(&Alloc_StubOk),         // 12
    reinterpret_cast<void*>(&Alloc_StubOk),         // 13
    reinterpret_cast<void*>(&Alloc_StubOk),         // 14
    reinterpret_cast<void*>(&Alloc_StubOk)          // 15
};

struct D3D12XFenceShim {
    const std::array<void*, 16>* vtbl = nullptr;
    std::atomic<ULONG>           ref_count{1};
    XboxDeviceImpl*              device = nullptr;
    std::atomic<uint64_t>        value{0ULL};
    UINT                         flags = 0U;
};

HRESULT SCARLETT_MS_ABI Fence_QueryInterface(D3D12XFenceShim* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI Fence_AddRef(D3D12XFenceShim* This) {
    return This ? (This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI Fence_Release(D3D12XFenceShim* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) delete This;
    return rem;
}

HRESULT SCARLETT_MS_ABI Fence_GetDevice(D3D12XFenceShim* This, REFIID riid, void** ppvDevice) {
    if (!ppvDevice) return E_POINTER;
    if (!This || !This->device || !This->device->vtbl) {
        *ppvDevice = nullptr;
        return E_INVALIDARG;
    }
    (void)riid;
    *ppvDevice = This->device;
    This->device->vtbl->AddRef(This->device);
    return S_OK;
}

UINT64 SCARLETT_MS_ABI Fence_GetCompletedValue(D3D12XFenceShim* This) {
    return This ? This->value.load(std::memory_order_acquire) : 0ULL;
}

HRESULT SCARLETT_MS_ABI Fence_SetEventOnCompletion(D3D12XFenceShim* This, UINT64 Value, HANDLE hEvent) {
    if (!This) return E_INVALIDARG;
    const uint64_t cur = This->value.load(std::memory_order_acquire);
    if (cur < Value) {
        This->value.store(Value, std::memory_order_release);
    }
    if (hEvent != nullptr) {
        (void)scarlett::kernelx::HLE_SetEvent(hEvent);
    }
    return S_OK;
}

HRESULT SCARLETT_MS_ABI Fence_Signal(D3D12XFenceShim* This, UINT64 Value) {
    if (!This) return E_INVALIDARG;
    This->value.store(Value, std::memory_order_release);
    return S_OK;
}

UINT SCARLETT_MS_ABI Fence_GetCreationFlags(D3D12XFenceShim* This) {
    return This ? This->flags : 0U;
}

HRESULT SCARLETT_MS_ABI Fence_StubOk(D3D12XFenceShim* /*This*/) {
    return S_OK;
}

const std::array<void*, 16> kFenceVtbl = {
    reinterpret_cast<void*>(&Fence_QueryInterface),       // 0 (0x00)
    reinterpret_cast<void*>(&Fence_AddRef),               // 1 (0x08)
    reinterpret_cast<void*>(&Fence_Release),              // 2 (0x10)
    reinterpret_cast<void*>(&Fence_StubOk),               // 3 GetPrivateData
    reinterpret_cast<void*>(&Fence_StubOk),               // 4 SetPrivateData
    reinterpret_cast<void*>(&Fence_StubOk),               // 5 SetPrivateDataInterface
    reinterpret_cast<void*>(&Fence_StubOk),               // 6 SetName
    reinterpret_cast<void*>(&Fence_GetDevice),            // 7 GetDevice
    reinterpret_cast<void*>(&Fence_GetCompletedValue),    // 8 GetCompletedValue (0x40)
    reinterpret_cast<void*>(&Fence_SetEventOnCompletion), // 9 SetEventOnCompletion (0x48)
    reinterpret_cast<void*>(&Fence_Signal),               // 10 Signal (0x50)
    reinterpret_cast<void*>(&Fence_GetCreationFlags),     // 11 GetCreationFlags (0x58)
    reinterpret_cast<void*>(&Fence_StubOk),               // 12
    reinterpret_cast<void*>(&Fence_StubOk),               // 13
    reinterpret_cast<void*>(&Fence_StubOk),               // 14
    reinterpret_cast<void*>(&Fence_StubOk)                // 15
};

struct D3D12XGraphicsCommandListShim {
    const std::array<void*, 144>* vtbl = nullptr;
    std::atomic<ULONG>            ref_count{1};
    XboxDeviceImpl*               device = nullptr;
    D3D12_COMMAND_LIST_TYPE       type   = D3D12_COMMAND_LIST_TYPE_DIRECT;
};

HRESULT SCARLETT_MS_ABI CmdList_QueryInterface(D3D12XGraphicsCommandListShim* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI CmdList_AddRef(D3D12XGraphicsCommandListShim* This) {
    return This ? (This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI CmdList_Release(D3D12XGraphicsCommandListShim* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) delete This;
    return rem;
}

HRESULT SCARLETT_MS_ABI CmdList_GetDevice(D3D12XGraphicsCommandListShim* This, REFIID riid, void** ppvDevice) {
    if (!ppvDevice) return E_POINTER;
    if (!This || !This->device || !This->device->vtbl) {
        *ppvDevice = nullptr;
        return E_INVALIDARG;
    }
    (void)riid;
    *ppvDevice = This->device;
    This->device->vtbl->AddRef(This->device);
    return S_OK;
}

D3D12_COMMAND_LIST_TYPE SCARLETT_MS_ABI CmdList_GetType(D3D12XGraphicsCommandListShim* This) {
    return This ? This->type : D3D12_COMMAND_LIST_TYPE_DIRECT;
}

HRESULT SCARLETT_MS_ABI CmdList_Ok(D3D12XGraphicsCommandListShim* /*This*/) {
    return S_OK;
}

template <size_t Slot>
HRESULT SCARLETT_MS_ABI CmdList_UnimplSlot(D3D12XGraphicsCommandListShim* /*This*/) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stderr,
                     "[D3D12.X] Stubbed ID3D12GraphicsCommandListX vtable slot %zu (offset 0x%zX) -> S_OK.\n",
                     Slot,
                     Slot * sizeof(void*));
        std::fflush(stderr);
    }
    return S_OK;
}

template <size_t... Is>
std::array<void*, 144> MakeCmdListVtbl(std::index_sequence<Is...>) noexcept {
    std::array<void*, 144> v{reinterpret_cast<void*>(&CmdList_UnimplSlot<Is>)...};
    v[0]  = reinterpret_cast<void*>(&CmdList_QueryInterface);
    v[1]  = reinterpret_cast<void*>(&CmdList_AddRef);
    v[2]  = reinterpret_cast<void*>(&CmdList_Release);
    v[3]  = reinterpret_cast<void*>(&CmdList_Ok);
    v[4]  = reinterpret_cast<void*>(&CmdList_Ok);
    v[5]  = reinterpret_cast<void*>(&CmdList_Ok);
    v[6]  = reinterpret_cast<void*>(&CmdList_Ok);
    v[7]  = reinterpret_cast<void*>(&CmdList_GetDevice);
    v[8]  = reinterpret_cast<void*>(&CmdList_GetType);
    v[9]  = reinterpret_cast<void*>(&CmdList_Ok); // Close() (0x48)
    v[10] = reinterpret_cast<void*>(&CmdList_Ok); // Reset() (0x50)
    return v;
}

const std::array<void*, 144> kCmdListVtbl = MakeCmdListVtbl(std::make_index_sequence<144>{});

bool IsMappedHostRange(uint64_t addr, size_t len) noexcept {
    if (addr < 0x100000ULL || addr >= 0xFFFFFFFFFFFF0000ULL || len == 0U) return false;
    const uint64_t first_page = addr & ~0xFFFULL;
    const uint64_t last_page  = (addr + static_cast<uint64_t>(len) - 1ULL) & ~0xFFFULL;
    const size_t pages = static_cast<size_t>(((last_page - first_page) / 4096ULL) + 1ULL);
    if (pages > 16U) return false;
    unsigned char vec[16]{};
    return ::mincore(reinterpret_cast<void*>(static_cast<uintptr_t>(first_page)), pages * 4096U, vec) == 0;
}

bool IsCommandListInterfaceIidPtr(uint64_t ptr_va) noexcept {
    if (!IsMappedHostRange(ptr_va, sizeof(GUID))) return false;
    static constexpr GUID kIidGraphicsCmdList{
        0x5B160D0FU, 0xAC1BU, 0x4185U, {0x8BU, 0xA8U, 0xB3U, 0xAEU, 0x42U, 0xA5U, 0xA4U, 0x55U}};
    static constexpr GUID kIidXboxCmdList{
        0xC3827890U, 0x4024U, 0x474CU, {0x98U, 0xCFU, 0x64U, 0x5BU, 0x51U, 0xDCU, 0x48U, 0x74U}};
    GUID candidate{};
    std::memcpy(&candidate, reinterpret_cast<const void*>(static_cast<uintptr_t>(ptr_va)), sizeof(GUID));
    return (candidate == kIidGraphicsCmdList) || (candidate == kIidXboxCmdList);
}

void LogUnimplementedDeviceSlotOnce(size_t slot) noexcept {
    static std::atomic<bool> logged_slots[162]{};
    if (slot < std::size(logged_slots) &&
        !logged_slots[slot].exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stderr,
                     "[D3D12.X] Unimplemented ID3D12DeviceX vtable slot %zu (offset 0x%zX) called -> returning S_OK.\n",
                     slot,
                     slot * sizeof(void*));
        std::fflush(stderr);
    }
}

struct D3D12XDescriptorHeapShim {
    const std::array<void*, 16>* vtbl = nullptr;
    std::atomic<ULONG>           ref_count{1};
    XboxDeviceImpl*              device = nullptr;
    D3D12_DESCRIPTOR_HEAP_DESC   desc{};
    std::vector<uint8_t>         storage;
};

HRESULT SCARLETT_MS_ABI Heap_QueryInterface(D3D12XDescriptorHeapShim* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI Heap_AddRef(D3D12XDescriptorHeapShim* This) {
    return This ? (This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI Heap_Release(D3D12XDescriptorHeapShim* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) delete This;
    return rem;
}

HRESULT SCARLETT_MS_ABI Heap_GetDevice(D3D12XDescriptorHeapShim* This, REFIID riid, void** ppvDevice) {
    if (!ppvDevice) return E_POINTER;
    if (!This || !This->device || !This->device->vtbl) {
        *ppvDevice = nullptr;
        return E_INVALIDARG;
    }
    (void)riid;
    *ppvDevice = This->device;
    This->device->vtbl->AddRef(This->device);
    return S_OK;
}

D3D12_DESCRIPTOR_HEAP_DESC* SCARLETT_MS_ABI Heap_GetDesc(
    D3D12_DESCRIPTOR_HEAP_DESC* RetVal, D3D12XDescriptorHeapShim* This) {
    if (RetVal) *RetVal = This ? This->desc : D3D12_DESCRIPTOR_HEAP_DESC{};
    return RetVal;
}

uint64_t SCARLETT_MS_ABI Heap_GetCpuStart(D3D12XDescriptorHeapShim* This) {
    return This ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(This->storage.data())) : 0ULL;
}

uint64_t SCARLETT_MS_ABI Heap_GetGpuStart(D3D12XDescriptorHeapShim* This) {
    return This ? static_cast<uint64_t>(reinterpret_cast<uintptr_t>(This->storage.data())) : 0ULL;
}

HRESULT SCARLETT_MS_ABI Heap_StubOk(D3D12XDescriptorHeapShim* /*This*/) {
    return S_OK;
}

const std::array<void*, 16> kDescHeapVtbl = {
    reinterpret_cast<void*>(&Heap_QueryInterface), // 0 (0x00)
    reinterpret_cast<void*>(&Heap_AddRef),         // 1 (0x08)
    reinterpret_cast<void*>(&Heap_Release),        // 2 (0x10)
    reinterpret_cast<void*>(&Heap_StubOk),         // 3 GetPrivateData
    reinterpret_cast<void*>(&Heap_StubOk),         // 4 SetPrivateData
    reinterpret_cast<void*>(&Heap_StubOk),         // 5 SetPrivateDataInterface
    reinterpret_cast<void*>(&Heap_StubOk),         // 6 SetName
    reinterpret_cast<void*>(&Heap_GetDevice),      // 7 GetDevice
    reinterpret_cast<void*>(&Heap_GetDesc),        // 8 GetDesc (0x40)
    reinterpret_cast<void*>(&Heap_GetCpuStart),    // 9 GetCPUDescriptorHandleForHeapStart (0x48)
    reinterpret_cast<void*>(&Heap_GetGpuStart),    // 10 GetGPUDescriptorHandleForHeapStart (0x50)
    reinterpret_cast<void*>(&Heap_StubOk),         // 11
    reinterpret_cast<void*>(&Heap_StubOk),         // 12
    reinterpret_cast<void*>(&Heap_StubOk),         // 13
    reinterpret_cast<void*>(&Heap_StubOk),         // 14
    reinterpret_cast<void*>(&Heap_StubOk)          // 15
};

uint64_t HashBlobFnv1a(const void* data, size_t len) noexcept {
    uint64_t h = 14695981039346656037ULL;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace

// -----------------------------------------------------------------------------
// 1. Monolithic ID3D12DeviceXbox COM Intercept Implementations
// -----------------------------------------------------------------------------

static HRESULT SCARLETT_MS_ABI Dev_QueryInterface(XboxDeviceImpl* impl, REFIID riid, void** ppvObject) {
    if (!ppvObject) return E_POINTER;
    if (!impl) return E_INVALIDARG;

    if (riid == IID_IUnknown) {
        *ppvObject = impl;
        impl->ref_count.fetch_add(1, std::memory_order_relaxed);
        return S_OK;
    }
    *ppvObject = nullptr;
    return E_NOINTERFACE;
}

static ULONG SCARLETT_MS_ABI Dev_AddRef(XboxDeviceImpl* impl) {
    if (!impl) return 0;
    return impl->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}

static ULONG SCARLETT_MS_ABI Dev_Release(XboxDeviceImpl* impl) {
    if (!impl) return 0;
    const ULONG rem = impl->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (rem == 0) {
        delete impl->desc_mat;
        delete impl->display_eng;
        delete impl->gx12_ctx;
        delete impl;
    }
    return rem;
}

static UINT SCARLETT_MS_ABI Dev_GetNodeCount(XboxDeviceImpl*) { return 1U; }

static HRESULT SCARLETT_MS_ABI Dev_CreateDescriptorHeap(
    XboxDeviceImpl* impl,
    const D3D12_DESCRIPTOR_HEAP_DESC* pDesc,
    REFIID,
    void** ppvHeap) {
    if (!impl || !pDesc || !ppvHeap) return E_INVALIDARG;
    auto* heap = new (std::nothrow) D3D12XDescriptorHeapShim();
    if (!heap) return E_OUTOFMEMORY;
    heap->vtbl   = &kDescHeapVtbl;
    heap->device = impl;
    heap->desc   = *pDesc;
    heap->storage.assign(std::max<size_t>(1U, pDesc->NumDescriptors) * 64U, 0U);
    const uint64_t heap_start = Heap_GetCpuStart(heap);
    if (impl->gx12_ctx) {
        impl->gx12_ctx->RegisterDescriptorHeap(DescriptorHeapRecord{
            .handle_id       = reinterpret_cast<uint64_t>(heap),
            .type            = pDesc->Type,
            .num_descriptors = pDesc->NumDescriptors,
            .cpu_start       = heap_start,
            .gpu_start       = heap_start,
            .increment_size  = 64U
        });
    }
    *ppvHeap = heap;
    return S_OK;
}

static UINT SCARLETT_MS_ABI Dev_GetDescriptorHandleIncrementSize(
    XboxDeviceImpl*, D3D12_DESCRIPTOR_HEAP_TYPE) {
    return 64U;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateRootSignature(
    XboxDeviceImpl* impl,
    UINT,
    const void* pBlobWithRootSignature,
    SIZE_T blobLengthInBytes,
    REFIID,
    void** ppvRootSignature) {
    if (!impl || !ppvRootSignature) return E_INVALIDARG;
    auto* rs = new (std::nothrow) D3D12XRootSignatureShim();
    if (!rs) return E_OUTOFMEMORY;
    if (impl->gx12_ctx) {
        const uint64_t h = (pBlobWithRootSignature && blobLengthInBytes > 0)
                         ? HashBlobFnv1a(pBlobWithRootSignature, blobLengthInBytes) : 0ULL;
        impl->gx12_ctx->RegisterRootSignature(reinterpret_cast<uint64_t>(rs), h, blobLengthInBytes);
    }
    *ppvRootSignature = static_cast<ID3D12RootSignature*>(rs);
    return S_OK;
}

static void SCARLETT_MS_ABI Dev_CreateConstantBufferView(
    XboxDeviceImpl* impl,
    const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    if (!impl || !impl->gx12_ctx || !pDesc || DestDescriptor.ptr == 0) return;
    (void)impl->gx12_ctx->CreateConstantBufferView(
        static_cast<uint64_t>(DestDescriptor.ptr), pDesc->BufferLocation, pDesc->SizeInBytes);
}

static void SCARLETT_MS_ABI Dev_CreateShaderResourceView(
    XboxDeviceImpl* impl,
    ID3D12Resource* pResource,
    const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {

    if (!impl || !impl->desc_mat || DestDescriptor.ptr == 0) return;

    void* guest_slot = reinterpret_cast<void*>(DestDescriptor.ptr);
    if (pResource || pDesc) {
        impl->desc_mat->MaterializeSrvInGuestMemory(pResource, pDesc, guest_slot);
        if (impl->gx12_ctx && pResource) {
            const uint64_t gpu_va = pResource->GetGPUVirtualAddress();
            CommittedResourceRecord rec{};
            const size_t sz = impl->gx12_ctx->TryGetCommittedResource(gpu_va, rec) ? rec.size_bytes : 256U;
            const bool is_tex2d = pDesc && pDesc->ViewDimension == D3D12_SRV_DIMENSION_TEXTURE2D;
            (void)impl->gx12_ctx->CreateShaderResourceView(
                static_cast<uint64_t>(DestDescriptor.ptr), gpu_va, sz, is_tex2d,
                rec.width ? rec.width : 1U, rec.height ? rec.height : 1U,
                pDesc ? pDesc->Format : DXGI_FORMAT_R8G8B8A8_UNORM,
                rec.mip_levels ? rec.mip_levels : 1U);
        }
    } else {
        impl->desc_mat->MaterializeRawConsoleDescriptorInPlace(guest_slot);
    }
}

static void SCARLETT_MS_ABI Dev_CreateUnorderedAccessView(
    XboxDeviceImpl* impl,
    ID3D12Resource* pResource,
    ID3D12Resource*,
    const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    if (!impl || !impl->gx12_ctx || !pResource || DestDescriptor.ptr == 0) return;
    const uint64_t gpu_va = pResource->GetGPUVirtualAddress();
    CommittedResourceRecord rec{};
    const size_t sz = impl->gx12_ctx->TryGetCommittedResource(gpu_va, rec) ? rec.size_bytes : 256U;
    (void)impl->gx12_ctx->CreateUnorderedAccessView(
        static_cast<uint64_t>(DestDescriptor.ptr), gpu_va, sz,
        pDesc ? pDesc->Format : DXGI_FORMAT_UNKNOWN);
}

static void SCARLETT_MS_ABI Dev_CreateRenderTargetView(
    XboxDeviceImpl* impl,
    ID3D12Resource* pResource,
    const D3D12_RENDER_TARGET_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    if (!impl || !impl->gx12_ctx || !pResource || DestDescriptor.ptr == 0) return;
    const uint64_t gpu_va = pResource->GetGPUVirtualAddress();
    CommittedResourceRecord rec{};
    (void)impl->gx12_ctx->TryGetCommittedResource(gpu_va, rec);
    (void)impl->gx12_ctx->CreateRenderTargetView(
        static_cast<uint64_t>(DestDescriptor.ptr),
        gpu_va,
        rec.width ? rec.width : 256U,
        rec.height ? rec.height : 256U,
        (pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN) ? pDesc->Format : rec.format);
}

static void SCARLETT_MS_ABI Dev_CreateDepthStencilView(
    XboxDeviceImpl* impl,
    ID3D12Resource* pResource,
    const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    if (!impl || !impl->gx12_ctx || !pResource || DestDescriptor.ptr == 0) return;
    const uint64_t gpu_va = pResource->GetGPUVirtualAddress();
    CommittedResourceRecord rec{};
    (void)impl->gx12_ctx->TryGetCommittedResource(gpu_va, rec);
    (void)impl->gx12_ctx->CreateDepthStencilView(
        static_cast<uint64_t>(DestDescriptor.ptr),
        gpu_va,
        rec.width ? rec.width : 256U,
        rec.height ? rec.height : 256U,
        (pDesc && pDesc->Format != DXGI_FORMAT_UNKNOWN) ? pDesc->Format : DXGI_FORMAT_D32_FLOAT);
}

static void SCARLETT_MS_ABI Dev_CreateSampler(
    XboxDeviceImpl* impl,
    const D3D12_SAMPLER_DESC* pDesc,
    D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) {
    if (!impl || !impl->gx12_ctx || DestDescriptor.ptr == 0) return;
    const D3D12_SAMPLER_DESC desc = pDesc ? *pDesc : D3D12_SAMPLER_DESC{};
    (void)impl->gx12_ctx->CreateSampler(static_cast<uint64_t>(DestDescriptor.ptr), desc);
}

static HRESULT SCARLETT_MS_ABI Dev_CreateCommittedResource(
    XboxDeviceImpl* impl,
    const D3D12_HEAP_PROPERTIES*,
    D3D12_HEAP_FLAGS,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialResourceState,
    const D3D12_CLEAR_VALUE*,
    REFIID,
    void** ppvResource) {
    if (!impl || !pDesc || !ppvResource) return E_INVALIDARG;
    const uint64_t pixel_stride = (pDesc->Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D) ? 4ULL : 1ULL;
    const size_t raw_bytes = static_cast<size_t>(
        std::max<uint64_t>(256ULL, pDesc->Width * std::max<UINT>(1U, pDesc->Height) * pixel_stride));
    void* mem = ::VirtualAlloc(nullptr, raw_bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!mem) return E_OUTOFMEMORY;
    std::memset(mem, 0, raw_bytes);
    const uint64_t gpu_va = reinterpret_cast<uint64_t>(mem);
    auto* res = new (std::nothrow) D3D12XResourceShim(gpu_va, raw_bytes);
    if (!res) return E_OUTOFMEMORY;
    if (impl->gx12_ctx) {
        impl->gx12_ctx->RegisterCommittedResource(CommittedResourceRecord{
            .guest_va      = gpu_va,
            .size_bytes    = raw_bytes,
            .dimension     = pDesc->Dimension,
            .width         = static_cast<uint32_t>(pDesc->Width),
            .height        = pDesc->Height,
            .mip_levels    = pDesc->MipLevels ? pDesc->MipLevels : static_cast<uint16_t>(1U),
            .format        = pDesc->Format,
            .current_state = InitialResourceState,
            .bindless_slot = 0U
        });
    }
    *ppvResource = static_cast<ID3D12Resource*>(res);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreatePlacementResourceX(
    XboxDeviceImpl* impl,
    void* pAllocationInfo,
    const D3D12_RESOURCE_DESC* pDesc,
    D3D12_RESOURCE_STATES InitialState,
    const D3D12_CLEAR_VALUE* /*pOptimizedClearValue*/,
    REFIID /*riid*/,
    void** ppvResource) {

    if (!impl || !ppvResource || !pDesc) return E_INVALIDARG;

    const uint64_t* pGpuAddressField = static_cast<const uint64_t*>(pAllocationInfo);
    const uint64_t gpu_va = pGpuAddressField ? *pGpuAddressField : 0x20000020000ULL;

    if (impl->gx12_ctx) {
        const size_t raw_bytes = static_cast<size_t>(
            std::max<uint64_t>(256ULL, pDesc->Width * std::max<UINT>(1U, pDesc->Height) * 4ULL));
        impl->gx12_ctx->RegisterCommittedResource(CommittedResourceRecord{
            .guest_va      = gpu_va,
            .size_bytes    = raw_bytes,
            .dimension     = pDesc->Dimension,
            .width         = static_cast<uint32_t>(pDesc->Width),
            .height        = pDesc->Height,
            .format        = pDesc->Format,
            .current_state = InitialState,
            .bindless_slot = 0U
        });
    }

    std::fprintf(stdout,
        "[D3D12.X] CreatePlacementResourceX -> Size: %llu bytes | Format: %u | Target VA: 0x%012llX\n",
        static_cast<unsigned long long>(pDesc->Width),
        static_cast<unsigned int>(pDesc->Format),
        static_cast<unsigned long long>(gpu_va));

    *ppvResource = reinterpret_cast<void*>(gpu_va);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_SetFrameIntervalX(
    XboxDeviceImpl* impl,
    ID3D12Resource* const* ppResources,
    uint32_t NumResources,
    uint32_t FrameIntervalMicroSeconds,
    uint32_t Flags) {

    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->SetFrameIntervalX(
        ppResources, NumResources, FrameIntervalMicroSeconds, Flags);
}

static HRESULT SCARLETT_MS_ABI Dev_ScheduleFrameEventX(
    XboxDeviceImpl* impl,
    uint32_t Type,
    uint64_t MicrosecondsOffset,
    HANDLE hEventToSignal,
    uint32_t Flags) {

    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->ScheduleFrameEventX(
        Type, MicrosecondsOffset, hEventToSignal, Flags);
}

static HRESULT SCARLETT_MS_ABI Dev_WaitFrameEventX(
    XboxDeviceImpl* impl,
    uint32_t Type,
    uint32_t TimeoutInMs,
    const void* pReserved,
    uint32_t Flags,
    D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken) {

    if (!impl || !impl->display_eng) return E_FAIL;

    return impl->display_eng->WaitFrameEventX(
        Type, TimeoutInMs, pReserved, Flags, pFramePipelineToken);
}

static HRESULT SCARLETT_MS_ABI Dev_CreateGraphicsPipelineState(
    XboxDeviceImpl* impl,
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc,
    REFIID /*riid*/,
    void** ppPipelineState) {
    if (!impl || !impl->gx12_ctx || !pDesc || !ppPipelineState) return E_INVALIDARG;
    return impl->gx12_ctx->GetOrCreatePsoCache().CreateGraphicsPipelineStateX(
        pDesc, reinterpret_cast<ID3D12PipelineState**>(ppPipelineState));
}

static HRESULT SCARLETT_MS_ABI Dev_CreateComputePipelineState(
    XboxDeviceImpl* impl,
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc,
    REFIID /*riid*/,
    void** ppPipelineState) {
    if (!impl || !impl->gx12_ctx || !pDesc || !ppPipelineState) return E_INVALIDARG;
    return impl->gx12_ctx->GetOrCreatePsoCache().CreateComputePipelineStateX(
        pDesc, reinterpret_cast<ID3D12PipelineState**>(ppPipelineState));
}

template <size_t Slot>
static HRESULT SCARLETT_MS_ABI Dev_UnimplementedSlot(XboxDeviceImpl* /*impl*/) {
    LogUnimplementedDeviceSlotOnce(Slot);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_GetPrivateData(
    XboxDeviceImpl* /*impl*/, REFGUID /*guid*/, UINT* pDataSize, void* /*pData*/) {
    LogUnimplementedDeviceSlotOnce(3U);
    if (pDataSize) *pDataSize = 0U;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_SetPrivateData(
    XboxDeviceImpl* /*impl*/, REFGUID /*guid*/, UINT /*DataSize*/, const void* /*pData*/) {
    LogUnimplementedDeviceSlotOnce(4U);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_SetPrivateDataInterface(
    XboxDeviceImpl* /*impl*/, REFGUID /*guid*/, const IUnknown* /*pData*/) {
    LogUnimplementedDeviceSlotOnce(5U);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_SetName(XboxDeviceImpl* /*impl*/, LPCWSTR /*Name*/) {
    LogUnimplementedDeviceSlotOnce(6U);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateCommandQueue(
    XboxDeviceImpl* impl,
    const D3D12_COMMAND_QUEUE_DESC* pDesc,
    REFIID /*riid*/,
    void** ppCommandQueue) {
    if (!impl || !pDesc || !ppCommandQueue) return E_INVALIDARG;
    auto* q = new (std::nothrow) D3D12XCommandQueueShim(pDesc->Type);
    if (!q) return E_OUTOFMEMORY;
    *ppCommandQueue = static_cast<ID3D12CommandQueue*>(q);
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateCommandAllocator(
    XboxDeviceImpl* impl,
    D3D12_COMMAND_LIST_TYPE type,
    REFIID /*riid*/,
    void** ppCommandAllocator) {
    if (!impl || !ppCommandAllocator) return E_INVALIDARG;
    auto* alloc = new (std::nothrow) D3D12XCommandAllocatorShim();
    if (!alloc) return E_OUTOFMEMORY;
    alloc->vtbl   = &kAllocatorVtbl;
    alloc->device = impl;
    alloc->type   = type;
    *ppCommandAllocator = alloc;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateCommandList(
    XboxDeviceImpl* impl,
    UINT /*nodeMask*/,
    D3D12_COMMAND_LIST_TYPE type,
    ID3D12CommandAllocator* /*pCommandAllocator*/,
    ID3D12PipelineState* /*pInitialState*/,
    REFIID /*riid*/,
    void** ppCommandList) {
    if (!impl || !ppCommandList) return E_INVALIDARG;
    auto* cl = new (std::nothrow) D3D12XGraphicsCommandListShim();
    if (!cl) return E_OUTOFMEMORY;
    cl->vtbl   = &kCmdListVtbl;
    cl->device = impl;
    cl->type   = type;
    *ppCommandList = cl;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateFenceOrCommandListX(
    XboxDeviceImpl* impl,
    uint64_t a2,
    uint64_t a3,
    uint64_t a4,
    uint64_t a5,
    uint64_t a6) {
    if (!impl) return E_INVALIDARG;
    // Detect 6-arg CreateCommandListX(This, pDesc, pAllocator, pInitialState, riid, ppCommandList)
    if ((a4 == 0ULL || IsCommandListInterfaceIidPtr(a5)) && IsMappedHostRange(a6, sizeof(void*))) {
        auto* cl = new (std::nothrow) D3D12XGraphicsCommandListShim();
        if (!cl) return E_OUTOFMEMORY;
        cl->vtbl   = &kCmdListVtbl;
        cl->device = impl;
        cl->type   = IsMappedHostRange(a2, sizeof(uint32_t))
                         ? static_cast<D3D12_COMMAND_LIST_TYPE>(*reinterpret_cast<const uint32_t*>(static_cast<uintptr_t>(a2)))
                         : D3D12_COMMAND_LIST_TYPE_DIRECT;
        *reinterpret_cast<void**>(static_cast<uintptr_t>(a6)) = cl;
        return S_OK;
    }
    // Otherwise handle 5-arg CreateFence(This, InitialValue, Flags, riid, ppFence)
    if (!IsMappedHostRange(a5, sizeof(void*))) return E_INVALIDARG;
    auto* fence = new (std::nothrow) D3D12XFenceShim();
    if (!fence) return E_OUTOFMEMORY;
    fence->vtbl   = &kFenceVtbl;
    fence->device = impl;
    fence->value.store(a2, std::memory_order_release);
    fence->flags  = static_cast<UINT>(a3);
    *reinterpret_cast<void**>(static_cast<uintptr_t>(a5)) = fence;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CheckFeatureSupport(
    XboxDeviceImpl* /*impl*/,
    D3D12_FEATURE /*Feature*/,
    void* /*pFeatureSupportData*/,
    UINT /*FeatureSupportDataSize*/) {
    LogUnimplementedDeviceSlotOnce(13U);
    return S_OK;
}

static void SCARLETT_MS_ABI Dev_CopyDescriptors(
    XboxDeviceImpl* /*impl*/,
    UINT /*NumDestDescriptorRanges*/,
    const D3D12_CPU_DESCRIPTOR_HANDLE* /*pDestDescriptorRangeStarts*/,
    const UINT* /*pDestDescriptorRangeSizes*/,
    UINT /*NumSrcDescriptorRanges*/,
    const D3D12_CPU_DESCRIPTOR_HANDLE* /*pSrcDescriptorRangeStarts*/,
    const UINT* /*pSrcDescriptorRangeSizes*/,
    D3D12_DESCRIPTOR_HEAP_TYPE /*DescriptorHeapsType*/) {
    LogUnimplementedDeviceSlotOnce(23U);
}

static void SCARLETT_MS_ABI Dev_CopyDescriptorsSimple(
    XboxDeviceImpl* /*impl*/,
    UINT /*NumDescriptors*/,
    D3D12_CPU_DESCRIPTOR_HANDLE /*DestDescriptorRangeStart*/,
    D3D12_CPU_DESCRIPTOR_HANDLE /*SrcDescriptorRangeStart*/,
    D3D12_DESCRIPTOR_HEAP_TYPE /*DescriptorHeapsType*/) {
    LogUnimplementedDeviceSlotOnce(24U);
}

static D3D12_RESOURCE_ALLOCATION_INFO* SCARLETT_MS_ABI Dev_GetResourceAllocationInfo(
    XboxDeviceImpl* /*impl*/,
    D3D12_RESOURCE_ALLOCATION_INFO* RetVal,
    UINT /*visibleMask*/,
    UINT /*numResourceDescs*/,
    const D3D12_RESOURCE_DESC* /*pResourceDescs*/) {
    LogUnimplementedDeviceSlotOnce(25U);
    if (RetVal) {
        RetVal->SizeInBytes = 65536ULL;
        RetVal->Alignment   = 65536ULL;
    }
    return RetVal;
}

static D3D12_HEAP_PROPERTIES* SCARLETT_MS_ABI Dev_GetCustomHeapProperties(
    D3D12_HEAP_PROPERTIES* RetVal,
    XboxDeviceImpl* /*impl*/,
    UINT nodeMask,
    D3D12_HEAP_TYPE heapType) {
    if (!RetVal) return nullptr;
    const UINT mask = (nodeMask != 0U) ? nodeMask : 1U;
    RetVal->Type                 = heapType;
    RetVal->CPUPageProperty      = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
    RetVal->MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
    RetVal->CreationNodeMask     = mask;
    RetVal->VisibleNodeMask      = mask;
    return RetVal;
}

static HRESULT SCARLETT_MS_ABI Dev_CreateHeap(
    XboxDeviceImpl* /*impl*/, const D3D12_HEAP_DESC* /*pDesc*/, REFIID /*riid*/, void** ppvHeap) {
    LogUnimplementedDeviceSlotOnce(28U);
    if (ppvHeap) *ppvHeap = nullptr;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_CreatePlacedResource(
    XboxDeviceImpl* /*impl*/,
    ID3D12Heap* /*pHeap*/,
    UINT64 /*HeapOffset*/,
    const D3D12_RESOURCE_DESC* /*pDesc*/,
    D3D12_RESOURCE_STATES /*InitialState*/,
    const D3D12_CLEAR_VALUE* /*pOptimizedClearValue*/,
    REFIID /*riid*/,
    void** ppvResource) {
    LogUnimplementedDeviceSlotOnce(29U);
    if (ppvResource) *ppvResource = nullptr;
    return S_OK;
}

static HRESULT SCARLETT_MS_ABI Dev_Slot133_CreateResourceX(
    XboxDeviceImpl* impl,
    uint64_t gpu_va_or_addr,
    uint64_t /*a3*/,
    uint64_t /*a4*/,
    uint64_t /*a5*/,
    uint64_t /*a6*/,
    uint64_t ppvResource) {
    if (!impl) return E_INVALIDARG;
    if (IsMappedHostRange(ppvResource, sizeof(void*))) {
        auto* shim = new (std::nothrow) D3D12XResourceShim(gpu_va_or_addr, 65536U);
        if (!shim) return E_OUTOFMEMORY;
        *reinterpret_cast<void**>(static_cast<uintptr_t>(ppvResource)) = static_cast<ID3D12Resource*>(shim);
    }
    return S_OK;
}

template <size_t... Is>
std::array<void*, sizeof...(Is)> MakeExtraDeviceVtblSlots(std::index_sequence<Is...>) noexcept {
    std::array<void*, sizeof...(Is)> slots{reinterpret_cast<void*>(&Dev_UnimplementedSlot<34U + Is>)...};
    slots[73U - 34U]  = reinterpret_cast<void*>(&Dev_CreateFenceOrCommandListX); // Slot 73 (offset 0x248)
    slots[133U - 34U] = reinterpret_cast<void*>(&Dev_Slot133_CreateResourceX);   // Slot 133 (offset 0x428)
    return slots;
}

// -----------------------------------------------------------------------------
// 2. Central XboxDeviceImpl COM VTable Construction
// -----------------------------------------------------------------------------

static const ID3D12DeviceXboxVtbl kDeviceVtbl = {
    &Dev_QueryInterface,                  // 0
    &Dev_AddRef,                          // 1
    &Dev_Release,                         // 2
    &Dev_GetPrivateData,                  // 3 ID3D12Object::GetPrivateData
    &Dev_SetPrivateData,                  // 4 ID3D12Object::SetPrivateData
    &Dev_SetPrivateDataInterface,         // 5 ID3D12Object::SetPrivateDataInterface
    &Dev_SetName,                         // 6 ID3D12Object::SetName
    &Dev_GetNodeCount,                    // 7
    &Dev_CreateCommandQueue,              // 8 CreateCommandQueue (0x40)
    &Dev_CreateCommandAllocator,          // 9 CreateCommandAllocator
    &Dev_CreateGraphicsPipelineState,     // 10 CreateGraphicsPipelineState
    &Dev_CreateComputePipelineState,      // 11 CreateComputePipelineState
    &Dev_CreateCommandList,               // 12 CreateCommandList
    &Dev_CheckFeatureSupport,             // 13 CheckFeatureSupport
    &Dev_CreateDescriptorHeap,            // 14
    &Dev_GetDescriptorHandleIncrementSize,// 15
    &Dev_CreateRootSignature,             // 16
    &Dev_CreateConstantBufferView,        // 17
    &Dev_CreateShaderResourceView,        // 18
    &Dev_CreateUnorderedAccessView,       // 19
    &Dev_CreateRenderTargetView,          // 20
    &Dev_CreateDepthStencilView,          // 21
    &Dev_CreateSampler,                   // 22
    &Dev_CopyDescriptors,                 // 23
    &Dev_CopyDescriptorsSimple,           // 24
    &Dev_GetResourceAllocationInfo,       // 25
    &Dev_GetCustomHeapProperties,         // 26 (0xD0)
    &Dev_CreateCommittedResource,         // 27
    &Dev_CreateHeap,                      // 28 CreateHeap
    &Dev_CreatePlacedResource,            // 29 CreatePlacedResource
    &Dev_CreatePlacementResourceX,        // 30
    &Dev_SetFrameIntervalX,               // 31
    &Dev_ScheduleFrameEventX,             // 32
    &Dev_WaitFrameEventX,                 // 33
    MakeExtraDeviceVtblSlots(std::make_index_sequence<128>{}) // 34..161 (0x110..0x508)
};

HRESULT SCARLETT_MS_ABI HLE_D3D12XboxCreateDevice(
    IUnknown* /*pAdapter*/,
    const D3D12XBOX_CREATE_DEVICE_PARAMETERS* pCreateParams,
    REFIID /*riid*/,
    void** ppDevice) {

    if (!ppDevice) return E_POINTER;

    auto* impl        = new XboxDeviceImpl();
    impl->vtbl        = &kDeviceVtbl;
    impl->gx12_ctx    = new Gx12Context();
    if (auto* vmem = scarlett::kernelx::GetGlobalUnifiedMemoryManager()) {
        (void)impl->gx12_ctx->Initialize(reinterpret_cast<uintptr_t>(vmem->GetArenaBase()), pCreateParams);
    } else {
        (void)impl->gx12_ctx->Initialize(0x020000000000ULL, pCreateParams);
    }
    impl->display_eng = new ScarlettDisplayEngine();
    impl->desc_mat    = new Rdna2DescriptorMaterializer(impl->gx12_ctx);

    *ppDevice = impl;
    std::fprintf(stdout, "[D3D12.X] Created monolithic Xbox Device wrapper.\n");
    return S_OK;
}

namespace {
std::mutex g_vm_cfg_mtx;
D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION g_vm_cfg{};
} // namespace

HRESULT SCARLETT_MS_ABI HLE_D3D12ConfigureVirtualMemoryX(
    const D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION* pConfig) noexcept {
    scarlett::cpu::RecordRecentHleCall("d3d12_xs.dll", "D3D12ConfigureVirtualMemoryX");
    if (!pConfig) return E_INVALIDARG;
    if (pConfig->TotalPhysicalMemoryBytes > 32ULL * 1024ULL * 1024ULL * 1024ULL) {
        return E_INVALIDARG;
    }
    {
        std::scoped_lock lock(g_vm_cfg_mtx);
        g_vm_cfg = *pConfig;
    }
    std::fprintf(stdout,
                 "[D3D12.XS] D3D12ConfigureVirtualMemoryX(Total=%llu MB, CpuDef=%llu MB, GpuCached=%llu MB) -> S_OK.\n",
                 static_cast<unsigned long long>(pConfig->TotalPhysicalMemoryBytes / (1024ULL * 1024ULL)),
                 static_cast<unsigned long long>(pConfig->CpuDefaultMemoryBytes / (1024ULL * 1024ULL)),
                 static_cast<unsigned long long>(pConfig->GpuCachedMemoryBytes / (1024ULL * 1024ULL)));
    return S_OK;
}

D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION GetConfiguredVirtualMemoryX() noexcept {
    std::scoped_lock lock(g_vm_cfg_mtx);
    return g_vm_cfg;
}

namespace {

HRESULT SCARLETT_MS_ABI Blob_QueryInterface(GuestD3DBlobImpl* This, REFIID riid, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    (void)riid;
    *ppv = This;
    This->ref_count.fetch_add(1U, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI Blob_AddRef(GuestD3DBlobImpl* This) {
    return This ? (This->ref_count.fetch_add(1U, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI Blob_Release(GuestD3DBlobImpl* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1U, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) {
        delete[] This->data;
        delete This;
    }
    return rem;
}

void* SCARLETT_MS_ABI Blob_GetBufferPointer(GuestD3DBlobImpl* This) {
    return This ? This->data : nullptr;
}

SIZE_T SCARLETT_MS_ABI Blob_GetBufferSize(GuestD3DBlobImpl* This) {
    return This ? static_cast<SIZE_T>(This->size) : 0U;
}

const GuestD3DBlobVtbl kBlobVtbl = {
    &Blob_QueryInterface,
    &Blob_AddRef,
    &Blob_Release,
    &Blob_GetBufferPointer,
    &Blob_GetBufferSize
};

HRESULT SCARLETT_MS_ABI Xg_QueryInterface(GuestXGComputerImpl* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1U, std::memory_order_relaxed);
    return S_OK;
}

ULONG SCARLETT_MS_ABI Xg_AddRef(GuestXGComputerImpl* This) {
    return This ? (This->ref_count.fetch_add(1U, std::memory_order_relaxed) + 1U) : 0U;
}

ULONG SCARLETT_MS_ABI Xg_Release(GuestXGComputerImpl* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1U, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) {
        delete This;
    }
    return rem;
}

uint64_t SCARLETT_MS_ABI Xg_GetOffset(GuestXGComputerImpl*, uint32_t, uint32_t, uint64_t x, uint32_t, uint32_t, uint32_t) {
    return x * 4ULL;
}

HRESULT SCARLETT_MS_ABI Xg_GetLayout(GuestXGComputerImpl*, void* pLayout) {
    if (pLayout) std::memset(pLayout, 0, 128U);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI Xg_CopySubresource(GuestXGComputerImpl*, void*, uint32_t, uint32_t, const void*, uint32_t, uint32_t) {
    return S_OK;
}

const GuestXGComputerVtbl kXgComputerVtbl = {
    &Xg_QueryInterface,
    &Xg_AddRef,
    &Xg_Release,
    &Xg_GetOffset,
    &Xg_GetOffset,
    &Xg_GetLayout,
    &Xg_CopySubresource,
    &Xg_CopySubresource
};

} // namespace

HRESULT SCARLETT_MS_ABI HLE_D3D12SerializeVersionedRootSignature(
    const void* pRootSignature,
    void** ppBlob,
    void** ppErrorBlob) noexcept {
    scarlett::cpu::RecordRecentHleCall("d3d12_xs.dll", "D3D12SerializeVersionedRootSignature");
    if (ppErrorBlob) *ppErrorBlob = nullptr;
    if (!pRootSignature || !ppBlob) return E_INVALIDARG;

    struct SerializedRootSigPayload {
        uint32_t magic;      // 'SCRS'
        uint32_t version;
        uint32_t num_params;
        uint32_t num_samplers;
        uint32_t flags;
        uint32_t reserved;
        uint64_t desc_hash;
    };
    const auto* raw_words = static_cast<const uint32_t*>(pRootSignature);
    const uint32_t ver        = raw_words[0];
    const uint32_t num_params = raw_words[2];
    const uint32_t num_samp   = raw_words[6];
    const uint32_t flags      = raw_words[10];

    auto* blob = new (std::nothrow) GuestD3DBlobImpl();
    if (!blob) return E_OUTOFMEMORY;
    blob->vtbl = &kBlobVtbl;
    blob->size = sizeof(SerializedRootSigPayload);
    blob->data = new (std::nothrow) uint8_t[blob->size];
    if (!blob->data) {
        delete blob;
        return E_OUTOFMEMORY;
    }

    SerializedRootSigPayload payload{
        .magic        = 0x53524353U,
        .version      = ver,
        .num_params   = num_params,
        .num_samplers = num_samp,
        .flags        = flags,
        .reserved     = 0U,
        .desc_hash    = HashBlobFnv1a(pRootSignature, 48U)
    };
    std::memcpy(blob->data, &payload, sizeof(payload));
    *ppBlob = blob;
    std::fprintf(stdout,
                 "[D3D12.XS] D3D12SerializeVersionedRootSignature(Ver=%u, Params=%u, Samplers=%u) -> Blob=%p (%zuB).\n",
                 ver, num_params, num_samp, static_cast<void*>(blob), blob->size);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGCreateTextureComputer(
    const void* /*pDescription*/,
    void** ppComputer) noexcept {
    scarlett::cpu::RecordRecentHleCall("xg_xs.dll", "XGCreateTextureComputer");
    if (!ppComputer) return E_INVALIDARG;
    auto* comp = new (std::nothrow) GuestXGComputerImpl();
    if (!comp) return E_OUTOFMEMORY;
    comp->vtbl = &kXgComputerVtbl;
    *ppComputer = comp;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGSuggestSwizzleMode(
    uint32_t /*resourceType*/,
    uint32_t /*format*/,
    uint32_t /*width*/,
    uint32_t /*height*/,
    uint32_t /*depthOrArraySize*/,
    uint32_t* pSuggestedMode) noexcept {
    scarlett::cpu::RecordRecentHleCall("xg_xs.dll", "XGSuggestSwizzleMode");
    if (pSuggestedMode) *pSuggestedMode = 0U;
    return S_OK;
}

}
