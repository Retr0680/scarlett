#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/gx12/rdna2_descriptor.hpp"
#include <array>
#include <cstddef>
#include <cstdint>

namespace scarlett::gx12 {

struct XboxDeviceImpl;

// Explicit C-style Vtable matching Xbox Series X|S d3d12_x.dll ID3D12Device Monolithic ABI
struct ID3D12DeviceXboxVtbl {
    // --- IUnknown (Slots 0..2) ---
    HRESULT (__stdcall *QueryInterface)(XboxDeviceImpl* This, REFIID riid, void** ppvObject);
    ULONG   (__stdcall *AddRef)(XboxDeviceImpl* This);
    ULONG   (__stdcall *Release)(XboxDeviceImpl* This);

    // --- ID3D12Object (Slots 3..6) ---
    HRESULT (__stdcall *GetPrivateData)(XboxDeviceImpl* This, REFGUID guid, UINT* pDataSize, void* pData);
    HRESULT (__stdcall *SetPrivateData)(XboxDeviceImpl* This, REFGUID guid, UINT DataSize, const void* pData);
    HRESULT (__stdcall *SetPrivateDataInterface)(XboxDeviceImpl* This, REFGUID guid, const IUnknown* pData);
    HRESULT (__stdcall *SetName)(XboxDeviceImpl* This, LPCWSTR Name);

    // --- ID3D12Device Core (Slots 7..43) ---
    UINT    (__stdcall *GetNodeCount)(XboxDeviceImpl* This);
    HRESULT (__stdcall *CreateCommandQueue)(XboxDeviceImpl* This, const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppCommandQueue);
    HRESULT (__stdcall *CreateCommandAllocator)(XboxDeviceImpl* This, D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** ppCommandAllocator);
    HRESULT (__stdcall *CreateGraphicsPipelineState)(XboxDeviceImpl* This, const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    HRESULT (__stdcall *CreateComputePipelineState)(XboxDeviceImpl* This, const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState);
    HRESULT (__stdcall *CreateCommandList)(XboxDeviceImpl* This, UINT nodeMask, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator* pCommandAllocator, ID3D12PipelineState* pInitialState, REFIID riid, void** ppCommandList);
    HRESULT (__stdcall *CheckFeatureSupport)(XboxDeviceImpl* This, D3D12_FEATURE Feature, void* pFeatureSupportData, UINT FeatureSupportDataSize);
    HRESULT (__stdcall *CreateDescriptorHeap)(XboxDeviceImpl* This, const D3D12_DESCRIPTOR_HEAP_DESC* pDescriptorHeapDesc, REFIID riid, void** ppvHeap);
    UINT    (__stdcall *GetDescriptorHandleIncrementSize)(XboxDeviceImpl* This, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapType);
    HRESULT (__stdcall *CreateRootSignature)(XboxDeviceImpl* This, UINT nodeMask, const void* pBlobWithRootSignature, SIZE_T blobLengthInBytes, REFIID riid, void** ppvRootSignature);
    void    (__stdcall *CreateConstantBufferView)(XboxDeviceImpl* This, const D3D12_CONSTANT_BUFFER_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CreateShaderResourceView)(XboxDeviceImpl* This, ID3D12Resource* pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CreateUnorderedAccessView)(XboxDeviceImpl* This, ID3D12Resource* pResource, ID3D12Resource* pCounterResource, const D3D12_UNORDERED_ACCESS_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CreateRenderTargetView)(XboxDeviceImpl* This, ID3D12Resource* pResource, const D3D12_RENDER_TARGET_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CreateDepthStencilView)(XboxDeviceImpl* This, ID3D12Resource* pResource, const D3D12_DEPTH_STENCIL_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CreateSampler)(XboxDeviceImpl* This, const D3D12_SAMPLER_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor);
    void    (__stdcall *CopyDescriptors)(XboxDeviceImpl* This, UINT NumDestDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* pDestDescriptorRangeStarts, const UINT* pDestDescriptorRangeSizes, UINT NumSrcDescriptorRanges, const D3D12_CPU_DESCRIPTOR_HANDLE* pSrcDescriptorRangeStarts, const UINT* pSrcDescriptorRangeSizes, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);
    void    (__stdcall *CopyDescriptorsSimple)(XboxDeviceImpl* This, UINT NumDescriptors, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptorRangeStart, D3D12_CPU_DESCRIPTOR_HANDLE SrcDescriptorRangeStart, D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapsType);

    // Note MS x64 ABI struct-return hidden pointer in RDX for GetResourceAllocationInfo!
    D3D12_RESOURCE_ALLOCATION_INFO* (__stdcall *GetResourceAllocationInfo)(
        XboxDeviceImpl* This, D3D12_RESOURCE_ALLOCATION_INFO* RetVal, UINT visibleMask, UINT numResourceDescs, const D3D12_RESOURCE_DESC* pResourceDescs);

    D3D12_HEAP_PROPERTIES* (__stdcall *GetCustomHeapProperties)(
        D3D12_HEAP_PROPERTIES* RetVal, XboxDeviceImpl* This, UINT nodeMask, D3D12_HEAP_TYPE heapType);

    HRESULT (__stdcall *CreateCommittedResource)(
        XboxDeviceImpl* This, const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags,
        const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialResourceState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riidResource, void** ppvResource);

    HRESULT (__stdcall *CreateHeap)(XboxDeviceImpl* This, const D3D12_HEAP_DESC* pDesc, REFIID riid, void** ppvHeap);

    HRESULT (__stdcall *CreatePlacedResource)(
        XboxDeviceImpl* This, ID3D12Heap* pHeap, UINT64 HeapOffset,
        const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riid, void** ppvResource);

    // --- Xbox Series X|S Monolithic Extensions (d3d12_x.dll Specific) ---
    // Creates a resource directly over a unified MEM_GRAPHICS virtual address (no ID3D12Heap required!)
    HRESULT (__stdcall *CreatePlacementResourceX)(
        XboxDeviceImpl* This,
        void* pUnifiedMemoryAddress,
        const D3D12_RESOURCE_DESC* pDesc,
        D3D12_RESOURCE_STATES InitialState,
        const D3D12_CLEAR_VALUE* pOptimizedClearValue,
        REFIID riid,
        void** ppvResource);

    HRESULT (__stdcall *SetFrameIntervalX)(
        XboxDeviceImpl* This,
        ID3D12Resource* const* ppResources,
        uint32_t NumResources,
        uint32_t FrameIntervalMicroSeconds,
        uint32_t Flags);

    HRESULT (__stdcall *ScheduleFrameEventX)(
        XboxDeviceImpl* This,
        uint32_t Type,
        uint64_t MicrosecondsOffset,
        HANDLE hEventToSignal,
        uint32_t Flags);

    HRESULT (__stdcall *WaitFrameEventX)(
        XboxDeviceImpl* This,
        uint32_t Type,
        uint32_t TimeoutInMs,
        const void* pReserved,
        uint32_t Flags,
        D3D12XBOX_FRAME_PIPELINE_TOKEN* pFramePipelineToken);

    // Slots 34..161 (offsets 0x110..0x508): cover 162 ID3D12DeviceX/ID3D12Device* vtable slots
    std::array<void*, 128> ExtraSlots{};
};

struct XboxDeviceImpl {
    const ID3D12DeviceXboxVtbl* vtbl = nullptr;
    std::atomic<ULONG>          ref_count{1};
    Gx12Context*                gx12_ctx     = nullptr;
    ScarlettDisplayEngine*      display_eng  = nullptr;
    Rdna2DescriptorMaterializer* desc_mat    = nullptr;
};

struct D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION {
    uint64_t TotalPhysicalMemoryBytes;
    uint64_t CpuDefaultMemoryBytes;
    uint64_t CpuWriteCombinedMemoryBytes;
    uint64_t GpuCachedMemoryBytes;
    uint32_t PageSizeFlags;
    uint32_t Reserved;
};

// Exported Entry Point for d3d12_x.dll!D3D12XboxCreateDevice
HRESULT __stdcall HLE_D3D12XboxCreateDevice(
    IUnknown* pAdapter,
    const D3D12XBOX_CREATE_DEVICE_PARAMETERS* pCreateParams,
    REFIID riid,
    void** ppDevice);

// Explicit C-style COM vtable for ID3DBlob (MSVC Win64 ABI)
struct GuestD3DBlobImpl;
struct GuestD3DBlobVtbl {
    HRESULT (SCARLETT_MS_ABI *QueryInterface)(GuestD3DBlobImpl* This, REFIID riid, void** ppvObject);
    ULONG   (SCARLETT_MS_ABI *AddRef)(GuestD3DBlobImpl* This);
    ULONG   (SCARLETT_MS_ABI *Release)(GuestD3DBlobImpl* This);
    void*   (SCARLETT_MS_ABI *GetBufferPointer)(GuestD3DBlobImpl* This);
    SIZE_T  (SCARLETT_MS_ABI *GetBufferSize)(GuestD3DBlobImpl* This);
};

struct GuestD3DBlobImpl {
    const GuestD3DBlobVtbl* vtbl = nullptr;
    std::atomic<ULONG>      ref_count{1};
    uint8_t*                data = nullptr;
    size_t                  size = 0;
};

// Explicit C-style COM vtable for XGTextureAddressComputer (xg_xs.dll / xg_x.dll)
struct GuestXGComputerImpl;
struct GuestXGComputerVtbl {
    HRESULT (SCARLETT_MS_ABI *QueryInterface)(GuestXGComputerImpl* This, REFIID riid, void** ppvObject);
    ULONG   (SCARLETT_MS_ABI *AddRef)(GuestXGComputerImpl* This);
    ULONG   (SCARLETT_MS_ABI *Release)(GuestXGComputerImpl* This);
    uint64_t (SCARLETT_MS_ABI *GetTexelElementOffsetBytes)(GuestXGComputerImpl* This, uint32_t, uint32_t, uint64_t, uint32_t, uint32_t, uint32_t);
    uint64_t (SCARLETT_MS_ABI *GetTexelElementOffsetBits)(GuestXGComputerImpl* This, uint32_t, uint32_t, uint64_t, uint32_t, uint32_t, uint32_t);
    HRESULT (SCARLETT_MS_ABI *GetResourceLayout)(GuestXGComputerImpl* This, void* pLayout);
    HRESULT (SCARLETT_MS_ABI *CopyIntoSubresource)(GuestXGComputerImpl* This, void*, uint32_t, uint32_t, const void*, uint32_t, uint32_t);
    HRESULT (SCARLETT_MS_ABI *CopyFromSubresource)(GuestXGComputerImpl* This, void*, uint32_t, uint32_t, const void*, uint32_t, uint32_t);
};

struct GuestXGComputerImpl {
    const GuestXGComputerVtbl* vtbl = nullptr;
    std::atomic<ULONG>         ref_count{1};
};

// Exported Entry Point for d3d12_xs.dll!D3D12ConfigureVirtualMemoryX
HRESULT __stdcall HLE_D3D12ConfigureVirtualMemoryX(
    const D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION* pConfig) noexcept;

// Exported Entry Point for d3d12_xs.dll!D3D12SerializeVersionedRootSignature
HRESULT SCARLETT_MS_ABI HLE_D3D12SerializeVersionedRootSignature(
    const void* pRootSignature,
    void** ppBlob,
    void** ppErrorBlob) noexcept;

// Exported Entry Points for xg_xs.dll / xg_x.dll
HRESULT SCARLETT_MS_ABI HLE_XGCreateTextureComputer(
    const void* pDescription,
    void** ppComputer) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGSuggestSwizzleMode(
    uint32_t resourceType,
    uint32_t format,
    uint32_t width,
    uint32_t height,
    uint32_t depthOrArraySize,
    uint32_t* pSuggestedMode) noexcept;

D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION GetConfiguredVirtualMemoryX() noexcept;

}