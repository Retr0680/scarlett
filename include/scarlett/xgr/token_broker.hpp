#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>
#include <string>

namespace scarlett::xgr {

// Exact GDK ABI representation for an acquired token and signature
struct XboxTokenAndSignature {
    const wchar_t* token;      // Null-terminated UTF-16 token string
    const wchar_t* signature;  // Null-terminated UTF-16 signature string
};
static_assert(sizeof(XboxTokenAndSignature) == 16, "XboxTokenAndSignature ABI layout mismatch");

HRESULT __stdcall HLE_XUserGetTokenAndSignatureUtf16Async(
    uint64_t user_handle,
    const wchar_t* url,
    const wchar_t* httpMethod,
    const wchar_t* headers,
    size_t requestBodySize,
    const void* requestBody,
    XAsyncBlock* async) noexcept;

HRESULT __stdcall HLE_XUserGetTokenAndSignatureUtf16Result(
    XAsyncBlock* async,
    size_t bufferSize,
    void* buffer,
    XboxTokenAndSignature** tokenAndSignature,
    size_t* bufferUsed) noexcept;

}