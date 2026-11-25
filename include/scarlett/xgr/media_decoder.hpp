#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>
#include <atomic>
#include <vector>

namespace scarlett::xgr {

struct XboxVideoDecoderObject {
    uint32_t              magic = 0x56444543; // 'VDEC'
    std::atomic<uint32_t> ref_count{1};
    uint32_t              width;
    uint32_t              height;
    uint32_t              stride;
    void*                 video_memory_pool_ptr;
};
using XboxVideoDecoderHandle = XboxVideoDecoderObject*;

// Exact GDK/Xbox hardware-accelerated video decoding APIs
HRESULT __stdcall HLE_XMemAllocVideoPool(
    size_t size,
    void** ppAddress) noexcept;

void __stdcall HLE_XMemFreeVideoPool(
    void* pAddress) noexcept;

HRESULT __stdcall HLE_XVideoDecoderCreate(
    uint32_t width,
    uint32_t height,
    void* pVideoMemoryPool,
    XboxVideoDecoderHandle* decoder) noexcept;

HRESULT __stdcall HLE_XVideoDecoderDecodeFrameAsync(
    XboxVideoDecoderHandle decoder,
    const uint8_t* pCompressedData,
    uint32_t compressedDataSize,
    void* pOutputMemGraphicsAddress,
    XAsyncBlock* async) noexcept;

HRESULT __stdcall HLE_XVideoDecoderDecodeFrameResult(
    XAsyncBlock* async) noexcept;

void __stdcall HLE_XVideoDecoderClose(
    XboxVideoDecoderHandle decoder) noexcept;

}