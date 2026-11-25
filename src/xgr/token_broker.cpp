#include "scarlett/xgr/token_broker.hpp"
#include <cwchar>
#include <cstdio>
#include <vector>

namespace scarlett::xgr {

HRESULT __stdcall HLE_XUserGetTokenAndSignatureUtf16Async(
    uint64_t /*user_handle*/,
    const wchar_t* url,
    const wchar_t* /*httpMethod*/,
    const wchar_t* /*headers*/,
    size_t /*requestBodySize*/,
    const void* /*requestBody*/,
    XAsyncBlock* async) noexcept {

    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    std::fprintf(stdout, "[XTOKEN_BROKER] Generating secure GDK token for URL: %ws\n", url ? url : L"Global");

    // Synthesize a dummy JWT token payload
    const std::wstring dummy_token = L"eyJhbGciOiJSUzI1NiIsImtpZCI6IjEifQ.eyJhZGRyZXNzIjoiSHJpdGh2aWsuMjkxNjlAc3R1LnVwZXMuYWMuaW4iLCJpc3MiOiJTY2FybGV0dEhMRSIsInN1YiI6IjB4MTY5In0";
    const std::wstring dummy_signature = L"M0U0MTQwNDY0MzQy...SIG";

    // Layout the raw bytes we'll return in the output buffer:
    // [XboxTokenAndSignature struct] + [Token Wide String Data] + [Signature Wide String Data]
    const size_t struct_size = sizeof(XboxTokenAndSignature);
    const size_t token_bytes = (dummy_token.length() + 1) * sizeof(wchar_t);
    const size_t sig_bytes   = (dummy_signature.length() + 1) * sizeof(wchar_t);
    const size_t total_payload_size = struct_size + token_bytes + sig_bytes;

    std::vector<uint8_t> payload(total_payload_size, 0);
    auto* header_struct = reinterpret_cast<XboxTokenAndSignature*>(payload.data());

    // Offset string pointers within the contiguous returned buffer
    auto* token_ptr = reinterpret_cast<wchar_t*>(payload.data() + struct_size);
    auto* sig_ptr   = reinterpret_cast<wchar_t*>(payload.data() + struct_size + token_bytes);

    std::wcscpy(token_ptr, dummy_token.c_str());
    std::wcscpy(sig_ptr, dummy_signature.c_str());

    header_struct->token     = token_ptr;
    header_struct->signature = sig_ptr;

    CompleteAsyncBlock(async, S_OK, payload.data(), static_cast<uint32_t>(total_payload_size));
    return S_OK;
}

HRESULT __stdcall HLE_XUserGetTokenAndSignatureUtf16Result(
    XAsyncBlock* async,
    size_t bufferSize,
    void* buffer,
    XboxTokenAndSignature** tokenAndSignature,
    size_t* bufferUsed) noexcept {

    if (!async || !buffer) return E_INVALIDARG;

    size_t actual_used = 0;
    HRESULT hr = HLE_XAsyncGetResult(async, nullptr, bufferSize, buffer, &actual_used);
    if (SUCCEEDED(hr)) {
        if (bufferUsed) {
            *bufferUsed = actual_used;
        }
        if (tokenAndSignature) {
            // Point the output token pointer directly to the head of the output buffer
            *tokenAndSignature = reinterpret_cast<XboxTokenAndSignature*>(buffer);
            
            // Adjust internal pointers inside the copied struct relative to the new buffer placement
            const uintptr_t old_base = reinterpret_cast<uintptr_t>((*tokenAndSignature)->token) - sizeof(XboxTokenAndSignature);
            const uintptr_t new_base = reinterpret_cast<uintptr_t>(buffer);
            const intptr_t offset = new_base - old_base;

            (*tokenAndSignature)->token     = reinterpret_cast<const wchar_t*>(reinterpret_cast<uintptr_t>((*tokenAndSignature)->token) + offset);
            (*tokenAndSignature)->signature = reinterpret_cast<const wchar_t*>(reinterpret_cast<uintptr_t>((*tokenAndSignature)->signature) + offset);
        }
    }
    return hr;
}

}