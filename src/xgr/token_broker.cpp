#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xgr/xuser.hpp"
#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace scarlett::xgr {

namespace {

std::string Base64Encode(const uint8_t* data, size_t len, bool url_safe) {
    static constexpr char kStdAlpha[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    static constexpr char kUrlAlpha[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    const char* alpha = url_safe ? kUrlAlpha : kStdAlpha;

    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = (i + 1 < len) ? data[i + 1] : 0U;
        const uint32_t b2 = (i + 2 < len) ? data[i + 2] : 0U;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;

        out.push_back(alpha[(triple >> 18) & 0x3FU]);
        out.push_back(alpha[(triple >> 12) & 0x3FU]);
        if (i + 1 < len) {
            out.push_back(alpha[(triple >> 6) & 0x3FU]);
        } else if (!url_safe) {
            out.push_back('=');
        }
        if (i + 2 < len) {
            out.push_back(alpha[triple & 0x3FU]);
        } else if (!url_safe) {
            out.push_back('=');
        }
    }
    return out;
}

uint64_t MixFnv64(uint64_t state, const uint8_t* bytes, size_t len) noexcept {
    for (size_t i = 0; i < len; ++i) {
        state ^= static_cast<uint64_t>(bytes[i]);
        state *= 1099511628211ULL;
    }
    return state;
}

uint64_t MixStr64(uint64_t state, std::string_view sv) noexcept {
    return MixFnv64(state, reinterpret_cast<const uint8_t*>(sv.data()), sv.size());
}

std::string JsonEscape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        if (c == '"' || c == '\\') {
            out.push_back('\\');
        }
        if (static_cast<unsigned char>(c) >= 0x20U) {
            out.push_back(c);
        }
    }
    return out;
}

std::array<uint8_t, 32> ComputeRequestDigest256(
    uint64_t xuid,
    std::string_view method,
    std::string_view url,
    std::string_view headers,
    const uint8_t* body,
    size_t body_size) noexcept {
    static constexpr uint64_t kSeeds[4] = {
        0xCBF29CE484222325ULL,
        0x9E3779B97F4A7C15ULL,
        0xBF58476D1CE4E5B9ULL,
        0x94D049BB133111EBULL
    };
    std::array<uint8_t, 32> digest{};
    for (size_t lane = 0; lane < 4; ++lane) {
        uint64_t h = kSeeds[lane] ^ (xuid * (lane + 1ULL));
        h = MixStr64(h, method);
        h = MixFnv64(h, reinterpret_cast<const uint8_t*>("\n"), 1);
        h = MixStr64(h, url);
        h = MixFnv64(h, reinterpret_cast<const uint8_t*>("\n"), 1);
        h = MixStr64(h, headers);
        h = MixFnv64(h, reinterpret_cast<const uint8_t*>("\n"), 1);
        if (body && body_size > 0) {
            h = MixFnv64(h, body, body_size);
        }
        h ^= (h >> 33);
        h *= 0xFF51AFD7ED558CCDULL;
        h ^= (h >> 33);
        std::memcpy(digest.data() + lane * 8, &h, sizeof(h));
    }
    return digest;
}

} // namespace

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Async(
    uint64_t userHandle,
    const char16_t* url,
    const char16_t* method,
    const char16_t* headers,
    size_t bodySize,
    const uint8_t* body,
    XAsyncBlock* async) noexcept {

    if (!async || !url || url[0] == u'\0') return E_INVALIDARG;
    if (!body && bodySize > 0) return E_INVALIDARG;

    XboxUserRecord user{};
    if (!TryGetXboxUserRecord(userHandle, user)) {
        return E_HANDLE;
    }

    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    const std::string url_utf8     = utf::ToUtf8(url);
    const std::string method_utf8  = method ? utf::ToUtf8(method) : "GET";
    const std::string headers_utf8 = headers ? utf::ToUtf8(headers) : "";

    uint64_t body_hash = 14695981039346656037ULL;
    if (body && bodySize > 0) {
        body_hash = MixFnv64(body_hash, body, bodySize);
    }

    char claims_buf[1024];
    std::snprintf(claims_buf, sizeof(claims_buf),
                  "{\"iss\":\"ScarlettHLE\",\"sub\":\"0x%016llX\",\"gtg\":\"%s\","
                  "\"aud\":\"%s\",\"mth\":\"%s\",\"bhash\":\"0x%016llX\"}",
                  static_cast<unsigned long long>(user.xuid),
                  JsonEscape(user.gamertag).c_str(),
                  JsonEscape(url_utf8).c_str(),
                  JsonEscape(method_utf8).c_str(),
                  static_cast<unsigned long long>(body_hash));

    static constexpr char kJwtHeader[] = "{\"alg\":\"HS256\",\"typ\":\"JWT\",\"kid\":\"scarlett-gdk-1\"}";
    const std::string hdr_b64    = Base64Encode(reinterpret_cast<const uint8_t*>(kJwtHeader), std::strlen(kJwtHeader), true);
    const std::string claims_b64 = Base64Encode(reinterpret_cast<const uint8_t*>(claims_buf), std::strlen(claims_buf), true);

    const auto sig_digest = ComputeRequestDigest256(
        user.xuid, method_utf8, url_utf8, headers_utf8, body, bodySize);
    const std::string tok_sig_b64 = Base64Encode(sig_digest.data(), sig_digest.size(), true);
    const std::string sig_std_b64 = Base64Encode(sig_digest.data(), sig_digest.size(), false);

    const std::string full_token_utf8 = "XBL3.0 x=scarlett;" + hdr_b64 + "." + claims_b64 + "." + tok_sig_b64;

    const std::u16string token_u16 = utf::ToUtf16(full_token_utf8);
    const std::u16string sig_u16   = utf::ToUtf16(sig_std_b64);

    const size_t token_bytes        = (token_u16.size() + 1) * sizeof(char16_t);
    const size_t sig_bytes          = (sig_u16.size() + 1) * sizeof(char16_t);
    const size_t total_payload_size = sizeof(XboxTokenAndSignature) + token_bytes + sig_bytes;

    std::vector<uint8_t> payload;
    payload.reserve(total_payload_size);
    payload.resize(sizeof(XboxTokenAndSignature), 0);
    const auto* tok_raw = reinterpret_cast<const uint8_t*>(token_u16.c_str());
    const auto* sig_raw = reinterpret_cast<const uint8_t*>(sig_u16.c_str());
    payload.insert(payload.end(), tok_raw, tok_raw + token_bytes);
    payload.insert(payload.end(), sig_raw, sig_raw + sig_bytes);

    std::fprintf(stdout,
                 "[XTOKEN_BROKER] Issued GDK token for User='%s' (XUID=0x%016llX) %s %s\n",
                 user.gamertag.c_str(),
                 static_cast<unsigned long long>(user.xuid),
                 method_utf8.c_str(),
                 url_utf8.c_str());

    CompleteAsyncBlock(async, S_OK, payload.data(), static_cast<uint32_t>(total_payload_size));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16GetResultSize(
    XAsyncBlock* async,
    size_t* bufferSize) noexcept {
    if (!bufferSize) return E_POINTER;
    return HLE_XAsyncGetResult(async, nullptr, 0, nullptr, bufferSize);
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
