#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <cstdint>

namespace scarlett::gx12 {

struct XboxCommandListImpl;

// Custom Vtable matching Xbox Series X|S d3d12_x.dll ID3D12GraphicsCommandList Monolithic ABI
struct ID3D12GraphicsCommandListXboxVtbl {
    // --- IUnknown (Slots 0..2) ---
    HRESULT (__stdcall *QueryInterface)(XboxCommandListImpl* This, REFIID riid, void** ppvObject);
    ULONG   (__stdcall *AddRef)(XboxCommandListImpl* This);
    ULONG   (__stdcall *Release)(XboxCommandListImpl* This);

    // --- ID3D12Object & CommandList Base (Slots 3..87) ---
    // [Placeholders for standard ID3D12GraphicsCommandList7 methods]
    void* PlacedMethods[85];

    // --- Xbox Monolithic Extensions (Slots 88+) ---
    void (__stdcall *SetRaytracingAccelerationStructureX)(
        XboxCommandListImpl* This,
        UINT RootParameterIndex,
        D3D12_GPU_VIRTUAL_ADDRESS AccelerationStructureAddress);

    void (__stdcall *DecompressColorSurfaceX)(
        XboxCommandListImpl* This,
        ID3D12Resource* pResource,
        UINT Subresource);
};

struct XboxCommandListImpl {
    const ID3D12GraphicsCommandListXboxVtbl* vtbl = nullptr;
    std::atomic<ULONG>                       ref_count{1};
    ID3D12GraphicsCommandList7*              host_list = nullptr;
    Gx12Context*                             gx12_ctx  = nullptr;
};

}