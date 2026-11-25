#pragma once
#include "scarlett/win32_compat.hpp"
#include <utility>

namespace Microsoft::WRL {

template <typename T>
class ComPtr {
public:
    ComPtr() noexcept = default;
    ComPtr(std::nullptr_t) noexcept : ptr_(nullptr) {}
    explicit ComPtr(T* p) noexcept : ptr_(p) { InternalAddRef(); }
    ComPtr(const ComPtr& other) noexcept : ptr_(other.ptr_) { InternalAddRef(); }
    ComPtr(ComPtr&& other) noexcept : ptr_(other.ptr_) { other.ptr_ = nullptr; }

    ~ComPtr() noexcept { InternalRelease(); }

    ComPtr& operator=(const ComPtr& other) noexcept {
        if (ptr_ != other.ptr_) {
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
    DXGI_FORMAT_UNKNOWN            = 0,
    DXGI_FORMAT_R32G32B32A32_FLOAT = 2,
    DXGI_FORMAT_R32G32B32A32_UINT  = 3,
    DXGI_FORMAT_R16G16B16A16_FLOAT = 10,
    DXGI_FORMAT_R16G16B16A16_UNORM = 11,
    DXGI_FORMAT_R10G10B10A2_UNORM  = 24,
    DXGI_FORMAT_R11G11B10_FLOAT    = 26,
    DXGI_FORMAT_R8G8B8A8_UNORM     = 28,
    DXGI_FORMAT_R8G8B8A8_UNORM_SRGB= 29,
    DXGI_FORMAT_R8G8B8A8_UINT      = 30,
    DXGI_FORMAT_R32_FLOAT          = 41,
    DXGI_FORMAT_R32_UINT           = 42,
    DXGI_FORMAT_R8_UNORM           = 61,
    DXGI_FORMAT_R8_UINT            = 62,
    DXGI_FORMAT_BC1_UNORM          = 71,
    DXGI_FORMAT_BC1_UNORM_SRGB     = 72,
    DXGI_FORMAT_BC3_UNORM          = 77,
    DXGI_FORMAT_BC3_UNORM_SRGB     = 78,
    DXGI_FORMAT_BC4_UNORM          = 80,
    DXGI_FORMAT_BC4_SNORM          = 81,
    DXGI_FORMAT_BC5_UNORM          = 83,
    DXGI_FORMAT_BC5_SNORM          = 84,
    DXGI_FORMAT_BC6H_UF16          = 95,
    DXGI_FORMAT_BC6H_SF16          = 96,
    DXGI_FORMAT_BC7_UNORM          = 98,
    DXGI_FORMAT_BC7_UNORM_SRGB     = 99
};

enum D3D12_COMMAND_LIST_TYPE : uint32_t {
    D3D12_COMMAND_LIST_TYPE_DIRECT  = 0,
    D3D12_COMMAND_LIST_TYPE_BUNDLE  = 1,
    D3D12_COMMAND_LIST_TYPE_COMPUTE = 2,
    D3D12_COMMAND_LIST_TYPE_COPY    = 3
};

enum D3D12_DESCRIPTOR_HEAP_TYPE : uint32_t {
    D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV = 0,
    D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER     = 1,
    D3D12_DESCRIPTOR_HEAP_TYPE_RTV         = 2,
    D3D12_DESCRIPTOR_HEAP_TYPE_DSV         = 3
};

enum D3D12_DESCRIPTOR_HEAP_FLAGS : uint32_t {
    D3D12_DESCRIPTOR_HEAP_FLAG_NONE           = 0,
    D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE = 1
};

enum D3D12_RESOURCE_DIMENSION : uint32_t {
    D3D12_RESOURCE_DIMENSION_UNKNOWN   = 0,
    D3D12_RESOURCE_DIMENSION_BUFFER    = 1,
    D3D12_RESOURCE_DIMENSION_TEXTURE1D = 2,
    D3D12_RESOURCE_DIMENSION_TEXTURE2D = 3,
    D3D12_RESOURCE_DIMENSION_TEXTURE3D = 4
};

enum D3D12_TEXTURE_LAYOUT : uint32_t {
    D3D12_TEXTURE_LAYOUT_UNKNOWN   = 0,
    D3D12_TEXTURE_LAYOUT_ROW_MAJOR = 1
};

enum D3D12_RESOURCE_FLAGS : uint32_t {
    D3D12_RESOURCE_FLAG_NONE                  = 0,
    D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET   = 0x1,
    D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL   = 0x2,
    D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS= 0x4,
    D3D12_RESOURCE_FLAG_ALLOW_CROSS_ADAPTER   = 0x20
};
inline constexpr D3D12_RESOURCE_FLAGS operator|(D3D12_RESOURCE_FLAGS a, D3D12_RESOURCE_FLAGS b) noexcept {
    return static_cast<D3D12_RESOURCE_FLAGS>(static_cast<uint32_t>(a) | static_cast<uint32_t>(b));
}

enum D3D12_RESOURCE_STATES : uint32_t {
    D3D12_RESOURCE_STATE_COMMON            = 0,
    D3D12_RESOURCE_STATE_PRESENT           = 0,
    D3D12_RESOURCE_STATE_RENDER_TARGET     = 0x4,
    D3D12_RESOURCE_STATE_UNORDERED_ACCESS  = 0x8,
    D3D12_RESOURCE_STATE_COPY_DEST         = 0x400,
    D3D12_RESOURCE_STATE_COPY_SOURCE       = 0x800,
    D3D12_RESOURCE_STATE_GENERIC_READ      = 0xAC3,
    D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT = 0x200
};

enum D3D12_HEAP_TYPE : uint32_t {
    D3D12_HEAP_TYPE_DEFAULT  = 1,
    D3D12_HEAP_TYPE_UPLOAD   = 2,
    D3D12_HEAP_TYPE_READBACK = 3,
    D3D12_HEAP_TYPE_CUSTOM   = 4
};

enum D3D12_CPU_PAGE_PROPERTY : uint32_t { D3D12_CPU_PAGE_PROPERTY_UNKNOWN = 0 };
enum D3D12_MEMORY_POOL : uint32_t       { D3D12_MEMORY_POOL_UNKNOWN = 0 };
enum D3D12_HEAP_FLAGS : uint32_t        { D3D12_HEAP_FLAG_NONE = 0 };
enum D3D12_FEATURE : uint32_t           { D3D12_FEATURE_D3D12_OPTIONS = 0 };

inline constexpr uint64_t D3D12_DEFAULT_RESOURCE_PLACEMENT_ALIGNMENT = 65536ULL;
inline constexpr uint32_t D3D12_DEFAULT_SHADER_4_COMPONENT_MAPPING   = 0x1688;
inline constexpr uint32_t D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES    = 0xFFFFFFFF;

struct DXGI_SAMPLE_DESC {
    UINT Count;
    UINT Quality;
};

struct D3D12_CPU_DESCRIPTOR_HANDLE { SIZE_T ptr; };
struct D3D12_GPU_DESCRIPTOR_HANDLE { UINT64 ptr; };

struct D3D12_DESCRIPTOR_HEAP_DESC {
    D3D12_DESCRIPTOR_HEAP_TYPE  Type;
    UINT                        NumDescriptors;
    D3D12_DESCRIPTOR_HEAP_FLAGS Flags;
    UINT                        NodeMask;
};

struct D3D12_HEAP_PROPERTIES {
    D3D12_HEAP_TYPE         Type;
    D3D12_CPU_PAGE_PROPERTY CPUPageProperty;
    D3D12_MEMORY_POOL       MemoryPoolPreference;
    UINT                    CreationNodeMask;
    UINT                    VisibleNodeMask;
};

struct D3D12_HEAP_DESC {
    UINT64                SizeInBytes;
    D3D12_HEAP_PROPERTIES Properties;
    UINT64                Alignment;
    D3D12_HEAP_FLAGS      Flags;
};

struct D3D12_RESOURCE_DESC {
    D3D12_RESOURCE_DIMENSION Dimension;
    UINT64                   Alignment;
    UINT64                   Width;
    UINT                     Height;
    UINT16                   DepthOrArraySize;
    UINT16                   MipLevels;
    DXGI_FORMAT              Format;
    DXGI_SAMPLE_DESC         SampleDesc;
    D3D12_TEXTURE_LAYOUT     Layout;
    D3D12_RESOURCE_FLAGS     Flags;
};

struct D3D12_RESOURCE_ALLOCATION_INFO {
    UINT64 SizeInBytes;
    UINT64 Alignment;
};

struct D3D12_CLEAR_VALUE {
    DXGI_FORMAT Format;
    float       Color[4];
};

struct D3D12_COMMAND_QUEUE_DESC {
    D3D12_COMMAND_LIST_TYPE Type;
    int32_t                 Priority;
    uint32_t                Flags;
    UINT                    NodeMask;
};

struct D3D12_CONSTANT_BUFFER_VIEW_DESC {
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
    UINT                      SizeInBytes;
};

enum D3D12_SRV_DIMENSION : uint32_t {
    D3D12_SRV_DIMENSION_UNKNOWN   = 0,
    D3D12_SRV_DIMENSION_BUFFER    = 1,
    D3D12_SRV_DIMENSION_TEXTURE2D = 4
};

struct D3D12_TEX2D_SRV {
    UINT  MostDetailedMip;
    UINT  MipLevels;
    UINT  PlaneSlice;
    float ResourceMinLODClamp;
};

struct D3D12_SHADER_RESOURCE_VIEW_DESC {
    DXGI_FORMAT         Format;
    D3D12_SRV_DIMENSION ViewDimension;
    UINT                Shader4ComponentMapping;
    union {
        D3D12_TEX2D_SRV Texture2D;
    };
};

struct D3D12_UNORDERED_ACCESS_VIEW_DESC { DXGI_FORMAT Format; };
struct D3D12_RENDER_TARGET_VIEW_DESC    { DXGI_FORMAT Format; };
struct D3D12_DEPTH_STENCIL_VIEW_DESC    { DXGI_FORMAT Format; };
struct D3D12_SAMPLER_DESC               { float MipLODBias; };

struct D3D12_VERTEX_BUFFER_VIEW {
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
    UINT                      SizeInBytes;
    UINT                      StrideInBytes;
};

struct D3D12_INDEX_BUFFER_VIEW {
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation;
    UINT                      SizeInBytes;
    DXGI_FORMAT               Format;
};

struct D3D12_SHADER_BYTECODE {
    const void* pShaderBytecode;
    SIZE_T      BytecodeLength;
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

enum D3D12_INDIRECT_ARGUMENT_TYPE : uint32_t {
    D3D12_INDIRECT_ARGUMENT_TYPE_DRAW                  = 0,
    D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED          = 1,
    D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH              = 2,
    D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW    = 3,
    D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW     = 4,
    D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT              = 5,
    D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW  = 6,
    D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW  = 7,
    D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW = 8,
    D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH         = 9
};

struct D3D12_DRAW_ARGUMENTS          { UINT VertexCountPerInstance, InstanceCount, StartVertexLocation, StartInstanceLocation; };
struct D3D12_DRAW_INDEXED_ARGUMENTS  { UINT IndexCountPerInstance, InstanceCount, StartIndexLocation; int32_t BaseVertexLocation; UINT StartInstanceLocation; };
struct D3D12_DISPATCH_ARGUMENTS      { UINT ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ; };
struct D3D12_DISPATCH_MESH_ARGUMENTS { UINT ThreadGroupCountX, ThreadGroupCountY, ThreadGroupCountZ; };

struct D3D12_INDIRECT_ARGUMENT_DESC {
    D3D12_INDIRECT_ARGUMENT_TYPE Type;
    struct {
        UINT RootParameterIndex;
        UINT DestOffsetIn32BitValues;
        UINT Num32BitValuesToSet;
    } Constant;
};

struct D3D12_COMMAND_SIGNATURE_DESC {
    UINT                                ByteStride;
    UINT                                NumArgumentDescs;
    const D3D12_INDIRECT_ARGUMENT_DESC* pArgumentDescs;
    UINT                                NodeMask;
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

struct IDXGIAdapter4 : IUnknown {};
struct IDXGIFactory7 : IUnknown {};
struct IDXGISwapChain1 : IUnknown {};
struct IDXGISwapChain4 : IDXGISwapChain1 {};