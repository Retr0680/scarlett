#include "scarlett/kernelx/engine_middleware_hle.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include <arpa/inet.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <random>
#include <unistd.h>

namespace scarlett::kernelx {

namespace {

std::atomic<uint64_t> g_next_middleware_handle{0x580000010000ULL};
thread_local int32_t  tl_wsa_last_error = 0;

void* AllocHandleTag(uint64_t tag_base) noexcept {
    const uint64_t id = g_next_middleware_handle.fetch_add(0x10ULL, std::memory_order_relaxed);
    return reinterpret_cast<void*>(static_cast<uintptr_t>(tag_base ^ id));
}

} // namespace

// --- Generic C++ / Middleware Constructors & Status Stubs ---

void* SCARLETT_MS_ABI HLE_MsCtorStub(void* self) noexcept {
    if (self) {
        std::memset(self, 0, 16U);
    }
    return self;
}

void SCARLETT_MS_ABI HLE_MsDtorStub(void* /*self*/) noexcept {}

HRESULT SCARLETT_MS_ABI HLE_StubReturnOk() noexcept {
    return S_OK;
}

int32_t SCARLETT_MS_ABI HLE_StubReturnTrue() noexcept {
    return TRUE;
}

// --- Win32 Windowing ---

WORD SCARLETT_MS_ABI HLE_RegisterClassExA(const void* /*lpwcx*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("ext-ms-win-rtcore-ntuser-window-l1-1-0.dll", "RegisterClassExA");
    return 1U;
}

HWND SCARLETT_MS_ABI HLE_CreateWindowExA(
    DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID) noexcept {
    scarlett::cpu::RecordRecentHleCall("ext-ms-win-rtcore-ntuser-window-l1-1-0.dll", "CreateWindowExA");
    return reinterpret_cast<HWND>(static_cast<uintptr_t>(0x0000000000011001ULL));
}

BOOL SCARLETT_MS_ABI HLE_ShowWindow(HWND /*hWnd*/, int /*nCmdShow*/) noexcept {
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_PeekMessageA(
    void* lpMsg, HWND, UINT, UINT, UINT) noexcept {
    if (lpMsg) {
        std::memset(lpMsg, 0, 48U);
    }
    return FALSE;
}

BOOL SCARLETT_MS_ABI HLE_TranslateMessage(const void* /*lpMsg*/) noexcept {
    return TRUE;
}

LRESULT SCARLETT_MS_ABI HLE_DispatchMessageA(const void* /*lpMsg*/) noexcept {
    return 0;
}

LRESULT SCARLETT_MS_ABI HLE_DefWindowProcA(HWND, UINT, WPARAM, LPARAM) noexcept {
    return 0;
}

// --- Win32 COM ---

HRESULT SCARLETT_MS_ABI HLE_CoInitializeEx(LPVOID /*pvReserved*/, DWORD /*dwCoInit*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-core-com-l1-1-0.dll", "CoInitializeEx");
    return S_OK;
}

void SCARLETT_MS_ABI HLE_CoUninitialize() noexcept {}

HRESULT SCARLETT_MS_ABI HLE_CoCreateGuid(void* pguid) noexcept {
    if (!pguid) return E_INVALIDARG;
    auto* bytes = static_cast<uint8_t*>(pguid);
    if (HLE_BCryptGenRandom(nullptr, bytes, 16U, 0x2U) != 0) {
        std::memset(bytes, 0x42, 16U);
    }
    bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0FU) | 0x40U); // UUID v4
    bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3FU) | 0x80U); // RFC 4122 variant
    return S_OK;
}

uint32_t SCARLETT_MS_ABI HLE_UuidCreate(GUID* outUuid) noexcept {
    scarlett::cpu::RecordRecentHleCall("rpcrt4.dll", "UuidCreate");
    if (!outUuid) {
        std::fprintf(stdout, "[RPC] UuidCreate(null) -> RPC_S_OK\n");
        return 0U;
    }

    static thread_local std::mt19937_64 tl_rng([]() {
        std::random_device rd;
        const uint64_t hi = static_cast<uint64_t>(rd());
        const uint64_t lo = static_cast<uint64_t>(rd());
        return (hi << 32) ^ lo ^ static_cast<uint64_t>(::getpid());
    }());

    const uint64_t hi = tl_rng();
    const uint64_t lo = tl_rng();
    uint8_t raw[16]{};
    std::memcpy(raw, &hi, 8U);
    std::memcpy(raw + 8U, &lo, 8U);
    std::memcpy(outUuid, raw, sizeof(GUID));
    outUuid->Data3    = static_cast<uint16_t>((outUuid->Data3 & 0x0FFFU) | 0x4000U); // RFC 4122 v4
    outUuid->Data4[0] = static_cast<uint8_t>((outUuid->Data4[0] & 0x3FU) | 0x80U);  // RFC 4122 variant

    std::fprintf(stdout,
                 "[RPC] UuidCreate({%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}) -> RPC_S_OK\n",
                 outUuid->Data1, outUuid->Data2, outUuid->Data3,
                 outUuid->Data4[0], outUuid->Data4[1], outUuid->Data4[2], outUuid->Data4[3],
                 outUuid->Data4[4], outUuid->Data4[5], outUuid->Data4[6], outUuid->Data4[7]);
    return 0U; // RPC_S_OK
}

HRESULT SCARLETT_MS_ABI HLE_CoCreateInstance(
    const void*, void*, DWORD, const void*, void** ppv) noexcept {
    if (ppv) *ppv = nullptr;
    return static_cast<HRESULT>(0x80040154U); // REGDB_E_CLASSNOTREG
}

void SCARLETT_MS_ABI HLE_CoTaskMemFree(LPVOID pv) noexcept {
    HLE_free(pv);
}

HRESULT SCARLETT_MS_ABI HLE_PropVariantClear(void* pvar) noexcept {
    if (pvar) {
        std::memset(pvar, 0, 24U);
    }
    return S_OK;
}

int SCARLETT_MS_ABI HLE_StringFromGUID2(const void* rguid, LPWSTR lpsz, int cchMax) noexcept {
    if (!rguid || !lpsz || cchMax < 39) return 0;
    const auto* g = static_cast<const uint8_t*>(rguid);
    const uint32_t d1 = static_cast<uint32_t>(g[0]) | (static_cast<uint32_t>(g[1]) << 8) |
                        (static_cast<uint32_t>(g[2]) << 16) | (static_cast<uint32_t>(g[3]) << 24);
    const uint16_t d2 = static_cast<uint16_t>(g[4] | (g[5] << 8));
    const uint16_t d3 = static_cast<uint16_t>(g[6] | (g[7] << 8));
    char ascii[48]{};
    const int n = std::snprintf(
        ascii, sizeof(ascii),
        "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        d1, d2, d3, g[8], g[9], g[10], g[11], g[12], g[13], g[14], g[15]);
    if (n <= 0 || n + 1 > cchMax) return 0;
    for (int i = 0; i <= n; ++i) {
        lpsz[i] = static_cast<char16_t>(static_cast<unsigned char>(ascii[i]));
    }
    return n + 1;
}

// --- FidelityFX, Audio & Media Middleware ---

int32_t SCARLETT_MS_ABI HLE_ffxCreateContext(void** context, const void*, const void*) noexcept {
    scarlett::cpu::RecordRecentHleCall("amd_fidelityfx_loader_xbox.dll", "ffxCreateContext");
    if (context) *context = AllocHandleTag(0xFF0000000000ULL);
    return 0;
}

int32_t SCARLETT_MS_ABI HLE_ffxQuery(void**, void*) noexcept { return 0; }
int32_t SCARLETT_MS_ABI HLE_ffxDispatch(void**, const void*) noexcept { return 0; }
int32_t SCARLETT_MS_ABI HLE_ffxDestroyContext(void** context, const void*) noexcept {
    if (context) *context = nullptr;
    return 0;
}

HRESULT SCARLETT_MS_ABI HLE_XDspCreate(void** ppDsp) noexcept {
    if (ppDsp) *ppDsp = AllocHandleTag(0xD50000000000ULL);
    return S_OK;
}
void    SCARLETT_MS_ABI HLE_XDspDestroy(void*) noexcept {}
HRESULT SCARLETT_MS_ABI HLE_XDspProcess(void*, const void*, void*, uint32_t) noexcept { return S_OK; }

HRESULT SCARLETT_MS_ABI HLE_XApuCreateHeap(uint64_t, uint64_t, void** ppHeap) noexcept {
    if (ppHeap) *ppHeap = AllocHandleTag(0xA90000000000ULL);
    return S_OK;
}
void    SCARLETT_MS_ABI HLE_XApuDestroyHeap(void*) noexcept {}
void*   SCARLETT_MS_ABI HLE_XApuAllocateBuffer(void*, size_t size, uint32_t /*alignment*/) noexcept {
    return HLE_malloc(size > 0U ? size : 64U);
}
void    SCARLETT_MS_ABI HLE_XApuFreeBuffer(void* pBuffer) noexcept {
    HLE_free(pBuffer);
}

HRESULT SCARLETT_MS_ABI HLE_AcpHalAllocateShapeContexts(
    uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, void** ppOut) noexcept {
    if (ppOut) *ppOut = AllocHandleTag(0xAC0000000000ULL);
    return S_OK;
}
void    SCARLETT_MS_ABI HLE_AcpHalReleaseShapeContexts(void*) noexcept {}
HRESULT SCARLETT_MS_ABI HLE_AcpHalCreate(void** ppHal) noexcept {
    if (ppHal) *ppHal = AllocHandleTag(0xAC1000000000ULL);
    return S_OK;
}
void    SCARLETT_MS_ABI HLE_AcpHalDestroy(void*) noexcept {}

HRESULT SCARLETT_MS_ABI HLE_ApuAlloc(
    void** virtualAddress, void** physicalAddress, uint32_t sizeInBytes, uint32_t /*alignmentInBytes*/, uint32_t) noexcept {
    void* ptr = HLE_malloc(sizeInBytes > 0U ? sizeInBytes : 64U);
    if (!ptr) return E_OUTOFMEMORY;
    std::memset(ptr, 0, sizeInBytes > 0U ? sizeInBytes : 64U);
    if (virtualAddress) *virtualAddress = ptr;
    if (physicalAddress) *physicalAddress = ptr;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_ApuFree(void* virtualAddress) noexcept {
    HLE_free(virtualAddress);
    return S_OK;
}

void* SCARLETT_MS_ABI HLE_BinkOpen(const char*, uint32_t) noexcept {
    void* fake = HLE_malloc(256U);
    if (fake) {
        std::memset(fake, 0, 256U);
        auto* words = static_cast<uint32_t*>(fake);
        words[0] = 1920U; // Width
        words[1] = 1080U; // Height
        words[2] = 1U;    // Frames
        words[3] = 1U;    // FrameNum
    }
    return fake;
}
void* SCARLETT_MS_ABI HLE_BinkOpenWithOptions(const char* name, const void*, uint32_t flags) noexcept {
    return HLE_BinkOpen(name, flags);
}
void    SCARLETT_MS_ABI HLE_BinkClose(void* bink) noexcept { HLE_free(bink); }
int32_t SCARLETT_MS_ABI HLE_BinkDoFrame(void*) noexcept { return 0; }
void    SCARLETT_MS_ABI HLE_BinkNextFrame(void*) noexcept {}
int32_t SCARLETT_MS_ABI HLE_BinkWait(void*) noexcept { return 0; }
int32_t SCARLETT_MS_ABI HLE_BinkCopyToBuffer(void*, void*, int32_t, uint32_t, uint32_t, uint32_t, uint32_t) noexcept { return 0; }
int32_t SCARLETT_MS_ABI HLE_BinkSetSoundSystem(void*, void*) noexcept { return 1; }

// --- WS2_32.dll / WINHTTP.dll / libHttpClient.GDK.dll ---

int32_t SCARLETT_MS_ABI HLE_WSAStartup(WORD wVersionRequested, void* lpWSAData) noexcept {
    scarlett::cpu::RecordRecentHleCall("ws2_32.dll", "WSAStartup");
    if (lpWSAData) {
        std::memset(lpWSAData, 0, 408U);
        auto* words = static_cast<uint16_t*>(lpWSAData);
        words[0] = wVersionRequested ? wVersionRequested : 0x0202U;
        words[1] = 0x0202U;
    }
    tl_wsa_last_error = 0;
    return 0;
}

int32_t SCARLETT_MS_ABI HLE_WSACleanup() noexcept {
    tl_wsa_last_error = 0;
    return 0;
}

int32_t SCARLETT_MS_ABI HLE_WSAGetLastError() noexcept {
    return tl_wsa_last_error;
}

intptr_t SCARLETT_MS_ABI HLE_WsaSocketError() noexcept {
    tl_wsa_last_error = 10049; // WSAEADDRNOTAVAIL
    return -1;
}

int32_t SCARLETT_MS_ABI HLE_WsaZeroOk() noexcept {
    tl_wsa_last_error = 0;
    return 0;
}

int32_t SCARLETT_MS_ABI HLE_WsaSocketOpError() noexcept {
    tl_wsa_last_error = 10057; // WSAENOTCONN
    return -1;
}

uint32_t SCARLETT_MS_ABI HLE_htonl(uint32_t hostlong) noexcept { return htonl(hostlong); }
uint16_t SCARLETT_MS_ABI HLE_htons(uint16_t hostshort) noexcept { return htons(hostshort); }
uint32_t SCARLETT_MS_ABI HLE_ntohl(uint32_t netlong) noexcept { return ntohl(netlong); }
uint16_t SCARLETT_MS_ABI HLE_ntohs(uint16_t netshort) noexcept { return ntohs(netshort); }

uint32_t SCARLETT_MS_ABI HLE_inet_addr(const char* cp) noexcept {
    if (!cp) return 0xFFFFFFFFU;
    struct in_addr addr{};
    if (::inet_aton(cp, &addr) == 0) return 0xFFFFFFFFU;
    return static_cast<uint32_t>(addr.s_addr);
}

const char* SCARLETT_MS_ABI HLE_inet_ntoa(uint32_t in_addr_val) noexcept {
    static thread_local char tl_buf[32]{};
    struct in_addr addr{};
    addr.s_addr = in_addr_val;
    const char* s = ::inet_ntoa(addr);
    if (!s) return "0.0.0.0";
    std::snprintf(tl_buf, sizeof(tl_buf), "%s", s);
    return tl_buf;
}

int32_t SCARLETT_MS_ABI HLE_gethostname(char* name, int namelen) noexcept {
    if (!name || namelen <= 0) return -1;
    if (::gethostname(name, static_cast<size_t>(namelen)) != 0) {
        std::snprintf(name, static_cast<size_t>(namelen), "scarlett-console");
    }
    return 0;
}

void* SCARLETT_MS_ABI HLE_gethostbyname(const char* /*name*/) noexcept {
    tl_wsa_last_error = 11001; // WSAHOST_NOT_FOUND
    return nullptr;
}

int32_t SCARLETT_MS_ABI HLE_getaddrinfo(const char*, const char*, const void*, void** res) noexcept {
    if (res) *res = nullptr;
    tl_wsa_last_error = 11001;
    return 11001;
}

void SCARLETT_MS_ABI HLE_freeaddrinfo(void*) noexcept {}

int32_t SCARLETT_MS_ABI HLE_WsaFdIsSet(intptr_t, void*) noexcept { return 0; }

void* SCARLETT_MS_ABI HLE_WinHttpOpen(LPCWSTR, DWORD, LPCWSTR, LPCWSTR, DWORD) noexcept {
    return AllocHandleTag(0x485400000000ULL);
}
void* SCARLETT_MS_ABI HLE_WinHttpConnect(void*, LPCWSTR, uint16_t, DWORD) noexcept {
    return AllocHandleTag(0x485500000000ULL);
}
void* SCARLETT_MS_ABI HLE_WinHttpOpenRequest(void*, LPCWSTR, LPCWSTR, LPCWSTR, LPCWSTR, const LPCWSTR*, DWORD) noexcept {
    return AllocHandleTag(0x485600000000ULL);
}
BOOL  SCARLETT_MS_ABI HLE_WinHttpCloseHandle(void*) noexcept { return TRUE; }
BOOL  SCARLETT_MS_ABI HLE_WinHttpFailIo() noexcept { return FALSE; }

HRESULT SCARLETT_MS_ABI HLE_HCInitialize(const void*) noexcept { return S_OK; }
void    SCARLETT_MS_ABI HLE_HCCleanup() noexcept {}
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallCreate(void** call) noexcept {
    if (call) *call = AllocHandleTag(0x484300000000ULL);
    return S_OK;
}
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallCloseHandle(void*) noexcept { return S_OK; }
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallPerformAsync(void*, void* asyncBlock) noexcept {
    if (asyncBlock) {
        scarlett::xgr::CompleteAsyncBlock(static_cast<scarlett::xgr::XAsyncBlock*>(asyncBlock), E_FAIL);
    }
    return S_OK;
}
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallResponseGetStatusCode(void*, uint32_t* statusCode) noexcept {
    if (statusCode) *statusCode = 0U;
    return S_OK;
}
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallResponseGetResponseString(void*, const char** responseString) noexcept {
    if (responseString) *responseString = "";
    return S_OK;
}

// --- MFPlat.DLL / MFReadWrite.dll ---

HRESULT SCARLETT_MS_ABI HLE_MFStartup(uint32_t, DWORD) noexcept { return S_OK; }
HRESULT SCARLETT_MS_ABI HLE_MFShutdown() noexcept { return S_OK; }
HRESULT SCARLETT_MS_ABI HLE_MFCreateOutHandle(void** ppOut) noexcept {
    if (ppOut) *ppOut = AllocHandleTag(0x4D4600000000ULL);
    return S_OK;
}
HRESULT SCARLETT_MS_ABI HLE_MFCreateSourceReaderFromMediaSource(void*, void*, void** ppSourceReader) noexcept {
    if (ppSourceReader) *ppSourceReader = AllocHandleTag(0x4D5200000000ULL);
    return S_OK;
}

} // namespace scarlett::kernelx
