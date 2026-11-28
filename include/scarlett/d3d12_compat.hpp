#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>
#include <atomic>
#include <cstring>

namespace Microsoft::WRL {

template <typename T>
class ComPtr {
public:
    ComPtr() noexcept : ptr_(nullptr) {}
    ComPtr(T* p) noexcept : ptr_(p) { InternalAddRef(); }
    ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) { InternalAddRef(); }
    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }
    ~ComPtr() noexcept { InternalRelease(); }

    ComPtr& operator=(const ComPtr& other) noexcept {
        if (this != &other) {
            InternalRelease();
            ptr_ = other.ptr_;
            InternalAddRef();
        }
        return *this;
    }

    ComPtr& operator=(ComPtr&& other) noexcept {
        if (this != &other) {
            InternalRelease();
            ptr_ = other.ptr_;
            other.ptr_ = nullptr;
        }
        return *this;
    }

    [[nodiscard]] T* Get() const noexcept { return ptr_; }
    T* operator->() const noexcept { return ptr_; }
    T** GetAddressOf() noexcept { return &ptr_; }
    T** operator&() noexcept { InternalRelease(); return &ptr_; }
    explicit operator bool() const noexcept { return ptr_ != nullptr; }

    template <typename U>
    HRESULT As(ComPtr<U>* p) const noexcept {
        if (!p || !ptr_) return E_POINTER;
        return ptr_->QueryInterface(IID_IUnknown, reinterpret_cast<void**>(p->GetAddressOf()));
    }

private:
    void InternalAddRef() noexcept  { if (ptr_) ptr_->AddRef(); }
    void InternalRelease() noexcept {
        if (ptr_) {
            T* tmp = ptr_;
            ptr_ = nullptr;
            tmp->Release();
        }
    }
    T* ptr_ = nullptr;
};

} // namespace Microsoft::WRL

using D3D12_GPU_VIRTUAL_ADDRESS = uint64_t;

enum D3D_FEATURE_LEVEL : uint32_t {
    D3D_FEATURE_LEVEL_12_0 = 0xc000,
    D3D_FEATURE_LEVEL_12_1 = 0xc100,
    D3D_FEATURE_LEVEL_12_2 = 0xc200
};

enum DXGI_FORMAT : uint32_t {
    DXGI_FORMAT_UNKNOWN             = 0,
    DXGI_FORMAT_R32G32B32A32_FLOAT  = 2,
    DXGI_FORMAT_R32G32B32A32_UINT   = 3,
    DXGI_FORMAT_R16G16B16A16_FLOAT  = 10,
    DXGI_FORMAT_R16G16B16A16_UNORM  = 11,
    DXGI_FORMAT_R10G10B10A2_UNORM   = 24,
    DXGI_FORMAT_R11G11B10_FLOAT     = 26,
    DXGI_FORMAT_R8G8B8A8_UNORM      = 28,
    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB = 29,
    DXGI_FORMAT_R8G8B8A8_UINT       = 30,
    DXGI_FORMAT_R32_FLOAT           = 41,
    DXGI_FORMAT_R32_UINT            = 42,
    DXGI_FORMAT_R8_UNORM            = 61,
    DXGI_FORMAT_R8_UINT             = 62,
    DXGI_FORMAT_BC1_UNORM           = 71,
    DXGI_FORMAT_BC1_UNORM_SRGB      = 72,
    DXGI_FORMAT_BC3_UNORM           = 77,
    DXGI_FORMAT_BC3_UNORM_SRGB      = 78,
    DXGI_FORMAT_BC4_UNORM           = 80,
    DXGI_FORMAT_BC4_SNORM           = 81,
    DXGI_FORMAT_BC5_UNORM           = 83,
    DXGI_FORMAT_BC5_SNORM           = 84,
    DXGI_FORMAT_BC6H_UF16           = 95,
    DXGI_FORMAT_BC6H_SF16           = 96,
    DXGI_FORMAT_BC7_UNORM           = 98,
    DXGI_FORMAT_BC7_UNORM_SRGB      = 99
};

enum D3D12_RESOURCE_STATES : uint32_t {
    D3D12_RESOURCE_STATE_COMMON = 0
};

struct D3D12_RESOURCE_DESC {
    uint32_t Width;
    uint32_t Height;
    DXGI_FORMAT Format;
};

struct D3D12_CPU_DESCRIPTOR_HANDLE {
    uint64_t ptr;
};

struct D3D12_GPU_DESCRIPTOR_HANDLE {
    uint64_t ptr;
};

enum D3D12_DESCRIPTOR_HEAP_TYPE : uint32_t {
    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV = 0,
    D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER     = 1,
    D3D12_DESCRIPTOR_HEAP_TYPE_RTV         = 2,
    D3D12_DESCRIPTOR_HEAP_TYPE_DSV         = 3
};

enum D3D12_DESCRIPTOR_HEAP_FLAGS : uint32_t {
    D3D12_DESCRIPTOR_HEAP_FLAG_NONE           = 0,
    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE = 0x1
};

struct D3D12_DESCRIPTOR_HEAP_DESC {
    D3D12_DESCRIPTOR_HEAP_TYPE  Type;
    uint32_t                    NumDescriptors;
    D3D12_DESCRIPTOR_HEAP_FLAGS Flags;
    uint32_t                    NodeMask;
};

enum D3D12_COMMAND_LIST_TYPE : uint32_t {
    D3D12_COMMAND_LIST_TYPE_DIRECT  = 0,
    D3D12_COMMAND_LIST_TYPE_BUNDLE  = 1,
    D3D12_COMMAND_LIST_TYPE_COMPUTE = 2,
    D3D12_COMMAND_LIST_TYPE_COPY    = 3
};

enum D3D12_COMMAND_QUEUE_FLAGS : uint32_t {
    D3D12_COMMAND_QUEUE_FLAG_NONE = 0
};

struct D3D12_COMMAND_QUEUE_DESC {
    D3D12_COMMAND_LIST_TYPE   Type;
    int32_t                   Priority;
    D3D12_COMMAND_QUEUE_FLAGS Flags;
    uint32_t                  NodeMask;
};

enum D3D12_FENCE_FLAGS : uint32_t {
    D3D12_FENCE_FLAG_NONE = 0
};

struct D3D12_SHADER_RESOURCE_VIEW_DESC {
    DXGI_FORMAT Format;
    uint32_t    ViewDimension;
    struct {
        uint32_t MostDetailedMip;
        uint32_t MipLevels;
    } Texture2D;
};

struct D3D12_HEAP_PROPERTIES {
    uint32_t Type;
};

enum D3D12_HEAP_FLAGS : uint32_t {
    D3D12_HEAP_FLAG_NONE = 0
};

struct D3D12_CLEAR_VALUE {
    DXGI_FORMAT Format;
};

struct D3D12_COMMAND_SIGNATURE_DESC {
    uint32_t ByteStride;
};

struct DXGI_SAMPLE_DESC {
    uint32_t Count;
    uint32_t Quality;
};

struct D3D12_SHADER_BYTECODE {
    const void* pShaderBytecode;
    size_t      BytecodeLength;
};

struct ID3D12Debug1 : IUnknown {
    virtual void SCARLETT_MS_ABI EnableDebugLayer() = 0;
};

struct ID3D12RootSignature : IUnknown {};
struct ID3D12PipelineState : IUnknown {};
struct ID3D12CommandAllocator : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI Reset() = 0;
};
struct ID3D12Heap : IUnknown {};

struct ID3D12Resource : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI Map(UINT Subresource, const void* pReadRange, void** ppData) = 0;
    virtual void    SCARLETT_MS_ABI Unmap(UINT Subresource, const void* pWrittenRange) = 0;
    virtual D3D12_GPU_VIRTUAL_ADDRESS SCARLETT_MS_ABI GetGPUVirtualAddress() = 0;
};

struct ID3D12Fence : IUnknown {
    virtual UINT64  SCARLETT_MS_ABI GetCompletedValue() = 0;
    virtual HRESULT SCARLETT_MS_ABI Signal(UINT64 Value) = 0;
};

struct ID3D12DescriptorHeap : IUnknown {
    virtual D3D12_CPU_DESCRIPTOR_HANDLE SCARLETT_MS_ABI GetCPUDescriptorHandleForHeapStart() = 0;
    virtual D3D12_GPU_DESCRIPTOR_HANDLE SCARLETT_MS_ABI GetGPUDescriptorHandleForHeapStart() = 0;
};

enum D3D12_RESOURCE_BARRIER_TYPE : uint32_t  { D3D12_RESOURCE_BARRIER_TYPE_TRANSITION = 0 };
enum D3D12_RESOURCE_BARRIER_FLAGS : uint32_t { D3D12_RESOURCE_BARRIER_FLAG_NONE = 0 };

struct D3D12_RESOURCE_TRANSITION_BARRIER {
    ID3D12Resource*       pResource;
    UINT                  Subresource;
    D3D12_RESOURCE_STATES StateBefore;
    D3D12_RESOURCE_STATES StateAfter;
};

struct D3D12_RESOURCE_BARRIER {
    D3D12_RESOURCE_BARRIER_TYPE  Type;
    D3D12_RESOURCE_BARRIER_FLAGS Flags;
    union {
        D3D12_RESOURCE_TRANSITION_BARRIER Transition;
    };
};

struct ID3D12CommandSignature : IUnknown {};
struct ID3D12CommandList : IUnknown {};

struct D3D12_INDEX_BUFFER_VIEW {
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
    UINT                      SizeInBytes;
    DXGI_FORMAT               Format;
};

struct D3D12_VERTEX_BUFFER_VIEW {
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
    UINT                      SizeInBytes;
    UINT                      StrideInBytes;
};

struct ID3D12GraphicsCommandList7 : ID3D12CommandList {
    virtual HRESULT SCARLETT_MS_ABI Close() = 0;
    virtual HRESULT SCARLETT_MS_ABI Reset(ID3D12CommandAllocator* pAllocator, ID3D12PipelineState* pInitialState) = 0;
    virtual void    SCARLETT_MS_ABI ResourceBarrier(UINT NumBarriers, const D3D12_RESOURCE_BARRIER* pBarriers) = 0;
    virtual void    SCARLETT_MS_ABI CopyResource(ID3D12Resource* pDstResource, ID3D12Resource* pSrcResource) = 0;
    virtual void    SCARLETT_MS_ABI SetDescriptorHeaps(UINT NumDescriptorHeaps, ID3D12DescriptorHeap* const* ppDescriptorHeaps) = 0;
    virtual void    SCARLETT_MS_ABI SetComputeRootSignature(ID3D12RootSignature* pRootSignature) = 0;
    virtual void    SCARLETT_MS_ABI SetGraphicsRootSignature(ID3D12RootSignature* pRootSignature) = 0;
    virtual void    SCARLETT_MS_ABI SetPipelineState(ID3D12PipelineState* pPipelineState) = 0;
    virtual void    SCARLETT_MS_ABI SetComputeRoot32BitConstants(UINT RootParameterIndex, UINT Num32BitValuesToSet, const void* pSrcData, UINT DestOffsetIn32BitValues) = 0;
    virtual void    SCARLETT_MS_ABI SetGraphicsRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI SetComputeRootConstantBufferView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI SetGraphicsRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI SetComputeRootShaderResourceView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI SetGraphicsRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI SetComputeRootUnorderedAccessView(UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) = 0;
    virtual void    SCARLETT_MS_ABI IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* pView) = 0;
    virtual void    SCARLETT_MS_ABI IASetVertexBuffers(UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW* pViews) = 0;
    virtual void    SCARLETT_MS_ABI Dispatch(UINT ThreadGroupCountX, UINT ThreadGroupCountY, UINT ThreadGroupCountZ) = 0;
    virtual void    SCARLETT_MS_ABI ExecuteIndirect(ID3D12CommandSignature* pCommandSignature, UINT MaxCommandCount, ID3D12Resource* pArgumentBuffer, UINT64 ArgumentBufferOffset, ID3D12Resource* pCountBuffer, UINT64 CountBufferOffset) = 0;
};
using ID3D12GraphicsCommandList6 = ID3D12GraphicsCommandList7;

struct ID3D12CommandQueue : IUnknown {
    virtual void    SCARLETT_MS_ABI ExecuteCommandLists(UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists) = 0;
    virtual HRESULT SCARLETT_MS_ABI Signal(ID3D12Fence* pFence, UINT64 Value) = 0;
    virtual HRESULT SCARLETT_MS_ABI Wait(ID3D12Fence* pFence, UINT64 Value) = 0;
};

struct D3D12_GRAPHICS_PIPELINE_STATE_DESC {
    ID3D12RootSignature*  pRootSignature;
    D3D12_SHADER_BYTECODE VS;
    D3D12_SHADER_BYTECODE PS;
    D3D12_SHADER_BYTECODE DS;
    D3D12_SHADER_BYTECODE HS;
    D3D12_SHADER_BYTECODE GS;
    UINT                  NumRenderTargets;
    DXGI_FORMAT           RTVFormats[8];
    DXGI_FORMAT           DSVFormat;
    DXGI_SAMPLE_DESC      SampleDesc;
};

struct D3D12_COMPUTE_PIPELINE_STATE_DESC {
    ID3D12RootSignature*  pRootSignature;
    D3D12_SHADER_BYTECODE CS;
    UINT                  NodeMask;
};

struct ID3D12Device10 : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppCommandQueue) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** ppCommandAllocator) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* pDesc, REFIID riid, void** ppPipelineState) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateCommandList(UINT nodeMask, D3D12_COMMAND_LIST_TYPE type, ID3D12CommandAllocator* pCommandAllocator, ID3D12PipelineState* pInitialState, REFIID riid, void** ppCommandList) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC* pDescriptorHeapDesc, REFIID riid, void** ppvHeap) = 0;
    virtual UINT    SCARLETT_MS_ABI GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE DescriptorHeapType) = 0;
    virtual void    SCARLETT_MS_ABI CreateShaderResourceView(ID3D12Resource* pResource, const D3D12_SHADER_RESOURCE_VIEW_DESC* pDesc, D3D12_CPU_DESCRIPTOR_HANDLE DestDescriptor) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateCommittedResource(const D3D12_HEAP_PROPERTIES* pHeapProperties, D3D12_HEAP_FLAGS HeapFlags, const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialResourceState, const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riidResource, void** ppvResource) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreatePlacedResource(ID3D12Heap* pHeap, UINT64 HeapOffset, const D3D12_RESOURCE_DESC* pDesc, D3D12_RESOURCE_STATES InitialState, const D3D12_CLEAR_VALUE* pOptimizedClearValue, REFIID riid, void** ppvResource) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC* pDesc, ID3D12RootSignature* pRootSignature, REFIID riid, void** ppvCommandSignature) = 0;
    virtual HRESULT SCARLETT_MS_ABI OpenExistingHeapFromAddress(const void* pAddress, REFIID riid, void** ppvHeap) = 0;
};

// --- DXGI & Win32 Windowing Shims for gx12_device.cpp and gx12_display.cpp ---
inline constexpr UINT DXGI_CREATE_FACTORY_DEBUG                = 0x01;
inline constexpr UINT DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE     = 2;
inline constexpr UINT DXGI_USAGE_RENDER_TARGET_OUTPUT          = 0x20;
inline constexpr UINT DXGI_SCALING_STRETCH                     = 0;
inline constexpr UINT DXGI_SWAP_EFFECT_FLIP_DISCARD            = 4;
inline constexpr UINT DXGI_ALPHA_MODE_IGNORE                   = 3;
inline constexpr UINT DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT = 0x40;
inline constexpr UINT DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING       = 0x800;
inline constexpr UINT DXGI_MWA_NO_ALT_ENTER                    = 0x2;
inline constexpr UINT DXGI_PRESENT_ALLOW_TEARING               = 0x200;

struct DXGI_SWAP_CHAIN_DESC1 {
    UINT             Width;
    UINT             Height;
    DXGI_FORMAT      Format;
    BOOL             Stereo;
    DXGI_SAMPLE_DESC SampleDesc;
    UINT             BufferUsage;
    UINT             BufferCount;
    UINT             Scaling;
    UINT             SwapEffect;
    UINT             AlphaMode;
    UINT             Flags;
};

struct DXGI_PRESENT_PARAMETERS {
    UINT  DirtyRectsCount;
    RECT* pDirtyRects;
    RECT* pScrollRect;
    void* pScrollOffset;
};

struct IDXGIAdapter4 : IUnknown {};

struct IDXGISwapChain1 : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI GetBuffer(UINT Buffer, REFIID riid, void** ppSurface) = 0;
    virtual HRESULT SCARLETT_MS_ABI Present1(UINT SyncInterval, UINT PresentFlags, const DXGI_PRESENT_PARAMETERS* pPresentParameters) = 0;
};

struct IDXGISwapChain4 : IDXGISwapChain1 {
    virtual UINT    SCARLETT_MS_ABI GetCurrentBackBufferIndex() = 0;
    virtual HRESULT SCARLETT_MS_ABI SetMaximumFrameLatency(UINT MaxLatency) = 0;
    virtual HANDLE  SCARLETT_MS_ABI GetFrameLatencyWaitableObject() = 0;
};

struct IDXGIFactory7 : IUnknown {
    virtual HRESULT SCARLETT_MS_ABI EnumAdapterByGpuPreference(UINT Adapter, UINT GpuPreference, REFIID riid, void** ppvAdapter) = 0;
    virtual HRESULT SCARLETT_MS_ABI CreateSwapChainForHwnd(IUnknown* pDevice, HWND hWnd, const DXGI_SWAP_CHAIN_DESC1* pDesc, const void* pFullscreenDesc, void* pRestrictToOutput, IDXGISwapChain1** ppSwapChain) = 0;
    virtual HRESULT SCARLETT_MS_ABI MakeWindowAssociation(HWND WindowHandle, UINT Flags) = 0;
};

// =============================================================================
// Linux Host D3D12 / DXGI Concrete COM Stubs for Gx12Context Initialization
// =============================================================================
namespace detail {

template <typename BaseInterface>
struct LinuxComStubBase : public BaseInterface {
    std::atomic<ULONG> ref_count_{1};

    virtual ~LinuxComStubBase() = default;

    HRESULT SCARLETT_MS_ABI QueryInterface(REFIID /*riid*/, void** ppvObject) override {
        if (!ppvObject) return E_POINTER;
        *ppvObject = static_cast<BaseInterface*>(this);
        AddRef();
        return S_OK;
    }

    ULONG SCARLETT_MS_ABI AddRef() override {
        return ref_count_.fetch_add(1, std::memory_order_relaxed) + 1;
    }

    ULONG SCARLETT_MS_ABI Release() override {
        const ULONG rem = ref_count_.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (rem == 0) {
            delete this;
        }
        return rem;
    }
};

struct LinuxDxgiAdapterStub final : public LinuxComStubBase<IDXGIAdapter4> {
};

struct LinuxSwapChainStub final : public LinuxComStubBase<IDXGISwapChain4> {
    UINT frame_idx_{0};

    HRESULT SCARLETT_MS_ABI GetBuffer(UINT /*Buffer*/, REFIID /*riid*/, void** ppSurface) override {
        if (!ppSurface) return E_POINTER;
        *ppSurface = reinterpret_cast<void*>(0x20000010000ULL);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI Present1(UINT /*SyncInterval*/, UINT /*PresentFlags*/, const DXGI_PRESENT_PARAMETERS* /*pPresentParameters*/) override {
        frame_idx_ = (frame_idx_ + 1U) % 3U;
        return S_OK;
    }

    UINT SCARLETT_MS_ABI GetCurrentBackBufferIndex() override {
        return frame_idx_;
    }

    HRESULT SCARLETT_MS_ABI SetMaximumFrameLatency(UINT /*MaxLatency*/) override {
        return S_OK;
    }

    HANDLE SCARLETT_MS_ABI GetFrameLatencyWaitableObject() override {
        return reinterpret_cast<HANDLE>(0x1234);
    }
};

struct LinuxDxgiFactoryStub final : public LinuxComStubBase<IDXGIFactory7> {
    HRESULT SCARLETT_MS_ABI EnumAdapterByGpuPreference(UINT Adapter, UINT /*GpuPreference*/, REFIID /*riid*/, void** ppvAdapter) override {
        if (!ppvAdapter) return E_POINTER;
        if (Adapter > 0) {
            *ppvAdapter = nullptr;
            return 0x887A0002; // DXGI_ERROR_NOT_FOUND
        }
        *ppvAdapter = static_cast<IDXGIAdapter4*>(new LinuxDxgiAdapterStub());
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateSwapChainForHwnd(IUnknown* /*pDevice*/, HWND /*hWnd*/, const DXGI_SWAP_CHAIN_DESC1* /*pDesc*/, const void* /*pFullscreenDesc*/, void* /*pRestrictToOutput*/, IDXGISwapChain1** ppSwapChain) override {
        if (!ppSwapChain) return E_POINTER;
        *ppSwapChain = static_cast<IDXGISwapChain1*>(new LinuxSwapChainStub());
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI MakeWindowAssociation(HWND /*WindowHandle*/, UINT /*Flags*/) override {
        return S_OK;
    }
};

struct LinuxDescriptorHeapStub final : public LinuxComStubBase<ID3D12DescriptorHeap> {
    D3D12_CPU_DESCRIPTOR_HANDLE SCARLETT_MS_ABI GetCPUDescriptorHandleForHeapStart() override {
        return D3D12_CPU_DESCRIPTOR_HANDLE{0x700000000000ULL};
    }

    D3D12_GPU_DESCRIPTOR_HANDLE SCARLETT_MS_ABI GetGPUDescriptorHandleForHeapStart() override {
        return D3D12_GPU_DESCRIPTOR_HANDLE{0x710000000000ULL};
    }
};

struct LinuxFenceStub final : public LinuxComStubBase<ID3D12Fence> {
    std::atomic<UINT64> value_{0};

    UINT64 SCARLETT_MS_ABI GetCompletedValue() override {
        return value_.load(std::memory_order_acquire);
    }

    HRESULT SCARLETT_MS_ABI Signal(UINT64 Value) override {
        value_.store(Value, std::memory_order_release);
        return S_OK;
    }
};

struct LinuxCommandQueueStub final : public LinuxComStubBase<ID3D12CommandQueue> {
    void SCARLETT_MS_ABI ExecuteCommandLists(UINT /*NumCommandLists*/, ID3D12CommandList* const* /*ppCommandLists*/) override {}

    HRESULT SCARLETT_MS_ABI Signal(ID3D12Fence* pFence, UINT64 Value) override {
        if (pFence) return pFence->Signal(Value);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI Wait(ID3D12Fence* pFence, UINT64 Value) override {
        if (pFence) return pFence->Signal(Value);
        return S_OK;
    }
};

struct LinuxCommandAllocatorStub final : public LinuxComStubBase<ID3D12CommandAllocator> {
    HRESULT SCARLETT_MS_ABI Reset() override { return S_OK; }
};

struct LinuxGraphicsCommandListStub final : public LinuxComStubBase<ID3D12GraphicsCommandList7> {
    HRESULT SCARLETT_MS_ABI Close() override { return S_OK; }
    HRESULT SCARLETT_MS_ABI Reset(ID3D12CommandAllocator*, ID3D12PipelineState*) override { return S_OK; }
    void    SCARLETT_MS_ABI ResourceBarrier(UINT, const D3D12_RESOURCE_BARRIER*) override {}
    void    SCARLETT_MS_ABI CopyResource(ID3D12Resource*, ID3D12Resource*) override {}
    void    SCARLETT_MS_ABI SetDescriptorHeaps(UINT, ID3D12DescriptorHeap* const*) override {}
    void    SCARLETT_MS_ABI SetComputeRootSignature(ID3D12RootSignature*) override {}
    void    SCARLETT_MS_ABI SetGraphicsRootSignature(ID3D12RootSignature*) override {}
    void    SCARLETT_MS_ABI SetPipelineState(ID3D12PipelineState*) override {}
    void    SCARLETT_MS_ABI SetComputeRoot32BitConstants(UINT, UINT, const void*, UINT) override {}
    void    SCARLETT_MS_ABI SetGraphicsRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI SetComputeRootConstantBufferView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI SetGraphicsRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI SetComputeRootShaderResourceView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI SetGraphicsRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI SetComputeRootUnorderedAccessView(UINT, D3D12_GPU_VIRTUAL_ADDRESS) override {}
    void    SCARLETT_MS_ABI IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW*) override {}
    void    SCARLETT_MS_ABI IASetVertexBuffers(UINT, UINT, const D3D12_VERTEX_BUFFER_VIEW*) override {}
    void    SCARLETT_MS_ABI Dispatch(UINT, UINT, UINT) override {}
    void    SCARLETT_MS_ABI ExecuteIndirect(ID3D12CommandSignature*, UINT, ID3D12Resource*, UINT64, ID3D12Resource*, UINT64) override {}
};

struct LinuxD3D12DeviceStub final : public LinuxComStubBase<ID3D12Device10> {
    HRESULT SCARLETT_MS_ABI CreateCommandQueue(const D3D12_COMMAND_QUEUE_DESC*, REFIID, void** ppCommandQueue) override {
        if (!ppCommandQueue) return E_POINTER;
        *ppCommandQueue = static_cast<ID3D12CommandQueue*>(new LinuxCommandQueueStub());
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE, REFIID, void** ppCommandAllocator) override {
        if (!ppCommandAllocator) return E_POINTER;
        *ppCommandAllocator = static_cast<ID3D12CommandAllocator*>(new LinuxCommandAllocatorStub());
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateGraphicsPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC*, REFIID, void** ppPipelineState) override {
        if (!ppPipelineState) return E_POINTER;
        *ppPipelineState = reinterpret_cast<void*>(0x8001);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC*, REFIID, void** ppPipelineState) override {
        if (!ppPipelineState) return E_POINTER;
        *ppPipelineState = reinterpret_cast<void*>(0x8002);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateCommandList(UINT, D3D12_COMMAND_LIST_TYPE, ID3D12CommandAllocator*, ID3D12PipelineState*, REFIID, void** ppCommandList) override {
        if (!ppCommandList) return E_POINTER;
        *ppCommandList = static_cast<ID3D12GraphicsCommandList7*>(new LinuxGraphicsCommandListStub());
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateDescriptorHeap(const D3D12_DESCRIPTOR_HEAP_DESC*, REFIID, void** ppvHeap) override {
        if (!ppvHeap) return E_POINTER;
        *ppvHeap = static_cast<ID3D12DescriptorHeap*>(new LinuxDescriptorHeapStub());
        return S_OK;
    }

    UINT SCARLETT_MS_ABI GetDescriptorHandleIncrementSize(D3D12_DESCRIPTOR_HEAP_TYPE) override {
        return 64U; // 64-byte alignment matching RDNA2 T# descriptor stride
    }

    void SCARLETT_MS_ABI CreateShaderResourceView(ID3D12Resource*, const D3D12_SHADER_RESOURCE_VIEW_DESC*, D3D12_CPU_DESCRIPTOR_HANDLE) override {}

    HRESULT SCARLETT_MS_ABI CreateCommittedResource(const D3D12_HEAP_PROPERTIES*, D3D12_HEAP_FLAGS, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void** ppvResource) override {
        if (!ppvResource) return E_POINTER;
        *ppvResource = reinterpret_cast<void*>(0x20000020000ULL);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreatePlacedResource(ID3D12Heap*, UINT64, const D3D12_RESOURCE_DESC*, D3D12_RESOURCE_STATES, const D3D12_CLEAR_VALUE*, REFIID, void** ppvResource) override {
        if (!ppvResource) return E_POINTER;
        *ppvResource = reinterpret_cast<void*>(0x20000030000ULL);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI CreateCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC*, ID3D12RootSignature*, REFIID, void** ppvCommandSignature) override {
        if (!ppvCommandSignature) return E_POINTER;
        *ppvCommandSignature = reinterpret_cast<void*>(0x8003);
        return S_OK;
    }

    HRESULT SCARLETT_MS_ABI OpenExistingHeapFromAddress(const void* pAddress, REFIID, void** ppvHeap) override {
        if (!ppvHeap) return E_POINTER;
        *ppvHeap = const_cast<void*>(pAddress);
        return S_OK;
    }
};

} // namespace detail

inline HRESULT D3D12GetDebugInterface(REFIID, void**) noexcept { return E_NOINTERFACE; }

inline HRESULT SCARLETT_MS_ABI CreateDXGIFactory2(UINT, REFIID, void** ppFactory) noexcept {
    if (!ppFactory) return E_POINTER;
    *ppFactory = static_cast<IDXGIFactory7*>(new detail::LinuxDxgiFactoryStub());
    return S_OK;
}

inline HRESULT SCARLETT_MS_ABI D3D12CreateDevice(IUnknown*, D3D_FEATURE_LEVEL, REFIID, void** ppDevice) noexcept {
    if (!ppDevice) return E_POINTER;
    *ppDevice = static_cast<ID3D12Device10*>(new detail::LinuxD3D12DeviceStub());
    return S_OK;
}