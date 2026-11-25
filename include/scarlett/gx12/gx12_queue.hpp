#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include <queue>
#include <mutex>
#include <thread>
#include <condition_variable>

namespace scarlett::gx12 {

struct XboxCommandQueueImpl;

// Custom Vtable matching Xbox Series X|S d3d12_x.dll ID3D12CommandQueue Monolithic ABI
struct ID3D12CommandQueueXboxVtbl {
    HRESULT (__stdcall *QueryInterface)(XboxCommandQueueImpl* This, REFIID riid, void** ppvObject);
    ULONG   (__stdcall *AddRef)(XboxCommandQueueImpl* This);
    ULONG   (__stdcall *Release)(XboxCommandQueueImpl* This);
    
    // Core Command Queue Methods
    void    (__stdcall *ExecuteCommandLists)(XboxCommandQueueImpl* This, UINT NumCommandLists, ID3D12CommandList* const* ppCommandLists);
    HRESULT (__stdcall *Signal)(XboxCommandQueueImpl* This, ID3D12Fence* pFence, UINT64 Value);
    HRESULT (__stdcall *Wait)(XboxCommandQueueImpl* This, ID3D12Fence* pFence, UINT64 Value);
    
    // Monolithic PresentX Extension (Direct presentation from the command queue)
    HRESULT (__stdcall *PresentX)(
        XboxCommandQueueImpl* This,
        UINT PlaneCount,
        const D3D12XBOX_PRESENT_PLANE_PARAMETERS* pPlaneParameters,
        const D3D12XBOX_PRESENT_PARAMETERS* pPresentParameters);
};

struct XboxCommandQueueImpl {
    const ID3D12CommandQueueXboxVtbl* vtbl = nullptr;
    std::atomic<ULONG>                ref_count{1};
    ID3D12CommandQueue*               host_queue = nullptr;
    ScarlettDisplayEngine*            display_eng = nullptr;
    D3D12_COMMAND_LIST_TYPE           type;
};

// Creates a wrapped monolithic command queue
HRESULT CreateCommandQueueXbox(
    ID3D12Device10* device,
    const D3D12_COMMAND_QUEUE_DESC* pDesc,
    ScarlettDisplayEngine* display_eng,
    void** ppCommandQueue);

}