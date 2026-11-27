#include "scarlett/xgr/token_broker.hpp"
#include <cstring>
#include <cstdio>
#include <vector>

namespace scarlett::xgr {

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Async(
    uint64_t /*userHandle*/,
    const char16_t* url,
    const char16_t* /*method*/,
    const char16_t* /*headers*/,
    size_t /*bodySize*/,
    const uint8_t* /*body*/,
    XAsyncBlock* async) noexcept {

    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    const std::string url_utf8 = utf::ToUtf8(url ? url : u"<null>");
    std::fprintf(stdout, "[XTOKEN_BROKER] Generating secure GDK token for URL: %s\n", url_utf8.c_str());

    static constexpr char16_t dummy_token[] =
        u"eyJhbGciOiJSUzI1NiIsImtpZCI6IjEifQ.eyJhZGRyZXNzIjoiSHJpdGh2aWsuMjkxNjlAc3R1LnVwZXMuYWMuaW4iLCJpc3MiOiJTY2FybGV0dEhMRSIsInN1YiI6IjB4MTY5In0";
    static constexpr char16_t dummy_signature[] = u"U2NhcmxldHRITEVTaWduYXR1cmU=";

    const size_t token_bytes = sizeof(dummy_token);
    const size_t sig_bytes   = sizeof(dummy_signature);
    const size_t total_payload_size = sizeof(XboxTokenAndSignature) + token_bytes + sig_bytes;

    std::vector<uint8_t> payload(total_payload_size, 0);
    std::memcpy(payload.data() + sizeof(XboxTokenAndSignature), dummy_token, token_bytes);
    std::memcpy(payload.data() + sizeof(XboxTokenAndSignature) + token_bytes, dummy_signature, sig_bytes);

    CompleteAsyncBlock(async, S_OK, payload.data(), static_cast<uint32_t>(total_payload_size));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Result(
    XAsyncBlock* async,
    size_t bufferSize,
    void* buffer,
    XboxTokenAndSignature** ptrToBuffer,
    size_t* bufferUsed) noexcept {

    size_t used = 0;
    HRESULT hr = HLE_XAsyncGetResult(async, nullptr, bufferSize, buffer, &used);
    if (FAILED(hr)) return hr;

    if (buffer && ptrToBuffer) {
        auto* header    = static_cast<XboxTokenAndSignature*>(buffer);
        auto* raw_bytes = static_cast<uint8_t*>(buffer);

        header->token = reinterpret_cast<const char16_t*>(raw_bytes + sizeof(XboxTokenAndSignature));
        const size_t token_len_bytes = (utf::Len16(header->token) + 1) * sizeof(char16_t);
        header->signature = reinterpret_cast<const char16_t*>(
            raw_bytes + sizeof(XboxTokenAndSignature) + token_len_bytes);

        *ptrToBuffer = header;
    }

    if (bufferUsed) *bufferUsed = used;
    return S_OK;
}

}