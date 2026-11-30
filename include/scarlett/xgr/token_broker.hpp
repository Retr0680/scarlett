#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>

namespace scarlett::xgr {

struct XboxTokenAndSignature {
    const char16_t* token;
    const char16_t* signature;
};

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Async(
    uint64_t userHandle,
    const char16_t* url,
    const char16_t* method,
    const char16_t* headers,
    size_t bodySize,
    const uint8_t* body,
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16GetResultSize(
    XAsyncBlock* async,
    size_t* bufferSize) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Result(
    XAsyncBlock* async,
    size_t bufferSize,
    void* buffer,
    XboxTokenAndSignature** ptrToBuffer,
    size_t* bufferUsed) noexcept;

}
