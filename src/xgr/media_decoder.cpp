#include "scarlett/xgr/media_decoder.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::xgr {

extern vmem::UnifiedMemoryManager* g_vmem;

HRESULT __stdcall HLE_XMemAllocVideoPool(
    size_t size,
    void** ppAddress) noexcept {
    
    if (!ppAddress || !g_vmem) return E_INVALIDARG;

    // Direct our physical video allocations directly through our Unified Memory Manager
    auto phys_res = g_vmem->AllocatePhysicalPages(size, vmem::UnifiedMemoryManager::kGranularity64K, vmem::kPageGraphics);
    if (!phys_res) {
        return E_OUTOFMEMORY;
    }

    auto va_res = g_vmem->ReserveVirtualRange(nullptr, size, vmem::UnifiedMemoryManager::kGranularity64K);
    if (!va_res) {
        return E_OUTOFMEMORY;
    }

    auto map_res = g_vmem->MapVirtualPages(*va_res, size, *phys_res, 0, vmem::kPageReadWrite | vmem::kPageGraphics);
    if (!map_res) {
        return E_FAIL;
    }

    *ppAddress = *map_res;
    std::fprintf(stdout, "[XMEM_VIDEO] Allocated video hardware memory pool at 0x%p (%zu bytes).\n", *ppAddress, size);
    return S_OK;
}

void __stdcall HLE_XMemFreeVideoPool(void* pAddress) noexcept {
    if (!pAddress || !g_vmem) return;
    
    // Unmapping and clean-up of the video physical allocation
    (void)g_vmem->UnmapVirtualPages(pAddress, vmem::UnifiedMemoryManager::kGranularity64K); // Simple baseline unmap
    std::fprintf(stdout, "[XMEM_VIDEO] Released video memory pool at 0x%p\n", pAddress);
}

HRESULT __stdcall HLE_XVideoDecoderCreate(
    uint32_t width,
    uint32_t height,
    void* pVideoMemoryPool,
    XboxVideoDecoderHandle* decoder) noexcept {
    
    if (!decoder || !pVideoMemoryPool) return E_INVALIDARG;

    auto* obj = new XboxVideoDecoderObject();
    obj->width                 = width;
    obj->height                = height;
    obj->stride                = width * 4; // Assuming standard 32-bit output frame layout (RGBA)
    obj->video_memory_pool_ptr = pVideoMemoryPool;

    *decoder = obj;
    std::fprintf(stdout, "[XVIDEO_DECODER] Created video decoder instance for surface size %ux%u.\n", width, height);
    return S_OK;
}

HRESULT __stdcall HLE_XVideoDecoderDecodeFrameAsync(
    XboxVideoDecoderHandle decoder,
    const uint8_t* /*pCompressedData*/,
    uint32_t /*compressedDataSize*/,
    void* pOutputMemGraphicsAddress,
    XAsyncBlock* async) noexcept {
    
    if (!decoder || !pOutputMemGraphicsAddress || !async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    // In a full implementation, we decode using standard host Media Foundation IMFSourceReader components.
    // For our clean-room stub, we simulate a fast, successful decode by filling the output surface with black/gray
    const size_t output_size = static_cast<size_t>(decoder->stride) * decoder->height;
    std::memset(pOutputMemGraphicsAddress, 0x1A, output_size); // Clear with dark background to indicate a decoded frame

    CompleteAsyncBlock(async, S_OK);
    return S_OK;
}

HRESULT __stdcall HLE_XVideoDecoderDecodeFrameResult(XAsyncBlock* async) noexcept {
    return HLE_XAsyncGetStatus(async, true);
}

void __stdcall HLE_XVideoDecoderClose(XboxVideoDecoderHandle decoder) noexcept {
    if (!decoder) return;
    if (decoder->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete decoder;
    }
}

}