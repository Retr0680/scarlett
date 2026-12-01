#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstddef>
#include <cstdint>

namespace scarlett::kernelx {

// --- Generic C++ / Middleware Constructors & Status Stubs ---
void*   SCARLETT_MS_ABI HLE_MsCtorStub(void* self) noexcept;
void    SCARLETT_MS_ABI HLE_MsDtorStub(void* self) noexcept;
HRESULT SCARLETT_MS_ABI HLE_StubReturnOk() noexcept;
int32_t SCARLETT_MS_ABI HLE_StubReturnTrue() noexcept;

// --- Win32 Windowing (ext-ms-win-rtcore-ntuser-* / user32.dll) ---
WORD    SCARLETT_MS_ABI HLE_RegisterClassExA(const void* lpwcx) noexcept;
HWND    SCARLETT_MS_ABI HLE_CreateWindowExA(DWORD dwExStyle, LPCSTR lpClassName, LPCSTR lpWindowName,
                                            DWORD dwStyle, int X, int Y, int nWidth, int nHeight,
                                            HWND hWndParent, HMENU hMenu, HINSTANCE hInstance, LPVOID lpParam) noexcept;
BOOL    SCARLETT_MS_ABI HLE_ShowWindow(HWND hWnd, int nCmdShow) noexcept;
BOOL    SCARLETT_MS_ABI HLE_PeekMessageA(void* lpMsg, HWND hWnd, UINT wMsgFilterMin, UINT wMsgFilterMax, UINT wRemoveMsg) noexcept;
BOOL    SCARLETT_MS_ABI HLE_TranslateMessage(const void* lpMsg) noexcept;
LRESULT SCARLETT_MS_ABI HLE_DispatchMessageA(const void* lpMsg) noexcept;
LRESULT SCARLETT_MS_ABI HLE_DefWindowProcA(HWND hWnd, UINT Msg, WPARAM wParam, LPARAM lParam) noexcept;

// --- Win32 COM (api-ms-win-core-com-l1-1-0.dll / ole32.dll) ---
HRESULT SCARLETT_MS_ABI HLE_CoInitializeEx(LPVOID pvReserved, DWORD dwCoInit) noexcept;
void    SCARLETT_MS_ABI HLE_CoUninitialize() noexcept;
HRESULT SCARLETT_MS_ABI HLE_CoCreateGuid(void* pguid) noexcept;
HRESULT SCARLETT_MS_ABI HLE_CoCreateInstance(const void* rclsid, void* pUnkOuter, DWORD dwClsContext, const void* riid, void** ppv) noexcept;
void    SCARLETT_MS_ABI HLE_CoTaskMemFree(LPVOID pv) noexcept;
HRESULT SCARLETT_MS_ABI HLE_PropVariantClear(void* pvar) noexcept;
int     SCARLETT_MS_ABI HLE_StringFromGUID2(const void* rguid, LPWSTR lpsz, int cchMax) noexcept;

// --- FidelityFX, Audio & Media Middleware (amd_fidelityfx_loader_xbox / chad / xapu / AcpHal / Bink2Scarlett) ---
int32_t SCARLETT_MS_ABI HLE_ffxCreateContext(void** context, const void* desc, const void* allocs) noexcept;
int32_t SCARLETT_MS_ABI HLE_ffxQuery(void** context, void* header) noexcept;
int32_t SCARLETT_MS_ABI HLE_ffxDispatch(void** context, const void* desc) noexcept;
int32_t SCARLETT_MS_ABI HLE_ffxDestroyContext(void** context, const void* allocs) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XDspCreate(void** ppDsp) noexcept;
void    SCARLETT_MS_ABI HLE_XDspDestroy(void* pDsp) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XDspProcess(void* pDsp, const void* src, void* dst, uint32_t frames) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XApuCreateHeap(uint64_t cachedBytes, uint64_t nonCachedBytes, void** ppHeap) noexcept;
void    SCARLETT_MS_ABI HLE_XApuDestroyHeap(void* pHeap) noexcept;
void*   SCARLETT_MS_ABI HLE_XApuAllocateBuffer(void* pHeap, size_t size, uint32_t alignment) noexcept;
void    SCARLETT_MS_ABI HLE_XApuFreeBuffer(void* pBuffer) noexcept;

HRESULT SCARLETT_MS_ABI HLE_AcpHalAllocateShapeContexts(uint32_t numSrc, uint32_t numEq, uint32_t numFilt, uint32_t numDma, uint32_t numPcm, uint32_t numMix, void** ppOut) noexcept;
void    SCARLETT_MS_ABI HLE_AcpHalReleaseShapeContexts(void* pCtx) noexcept;
HRESULT SCARLETT_MS_ABI HLE_AcpHalCreate(void** ppHal) noexcept;
void    SCARLETT_MS_ABI HLE_AcpHalDestroy(void* pHal) noexcept;
HRESULT SCARLETT_MS_ABI HLE_ApuAlloc(void** virtualAddress, void** physicalAddress, uint32_t sizeInBytes, uint32_t alignmentInBytes, uint32_t flags) noexcept;
HRESULT SCARLETT_MS_ABI HLE_ApuFree(void* virtualAddress) noexcept;

void*   SCARLETT_MS_ABI HLE_BinkOpen(const char* name, uint32_t flags) noexcept;
void*   SCARLETT_MS_ABI HLE_BinkOpenWithOptions(const char* name, const void* openOptions, uint32_t flags) noexcept;
void    SCARLETT_MS_ABI HLE_BinkClose(void* bink) noexcept;
int32_t SCARLETT_MS_ABI HLE_BinkDoFrame(void* bink) noexcept;
void    SCARLETT_MS_ABI HLE_BinkNextFrame(void* bink) noexcept;
int32_t SCARLETT_MS_ABI HLE_BinkWait(void* bink) noexcept;
int32_t SCARLETT_MS_ABI HLE_BinkCopyToBuffer(void* bink, void* dest, int32_t destpitch, uint32_t destheight, uint32_t destx, uint32_t desty, uint32_t flags) noexcept;
int32_t SCARLETT_MS_ABI HLE_BinkSetSoundSystem(void* open, void* param) noexcept;

// --- WS2_32.dll / WINHTTP.dll / libHttpClient.GDK.dll ---
int32_t  SCARLETT_MS_ABI HLE_WSAStartup(WORD wVersionRequested, void* lpWSAData) noexcept;
int32_t  SCARLETT_MS_ABI HLE_WSACleanup() noexcept;
int32_t  SCARLETT_MS_ABI HLE_WSAGetLastError() noexcept;
intptr_t SCARLETT_MS_ABI HLE_WsaSocketError() noexcept;
int32_t  SCARLETT_MS_ABI HLE_WsaZeroOk() noexcept;
int32_t  SCARLETT_MS_ABI HLE_WsaSocketOpError() noexcept;
uint32_t SCARLETT_MS_ABI HLE_htonl(uint32_t hostlong) noexcept;
uint16_t SCARLETT_MS_ABI HLE_htons(uint16_t hostshort) noexcept;
uint32_t SCARLETT_MS_ABI HLE_ntohl(uint32_t netlong) noexcept;
uint16_t SCARLETT_MS_ABI HLE_ntohs(uint16_t netshort) noexcept;
uint32_t SCARLETT_MS_ABI HLE_inet_addr(const char* cp) noexcept;
const char* SCARLETT_MS_ABI HLE_inet_ntoa(uint32_t in_addr) noexcept;
int32_t  SCARLETT_MS_ABI HLE_gethostname(char* name, int namelen) noexcept;
void*    SCARLETT_MS_ABI HLE_gethostbyname(const char* name) noexcept;
int32_t  SCARLETT_MS_ABI HLE_getaddrinfo(const char* nodename, const char* servname, const void* hints, void** res) noexcept;
void     SCARLETT_MS_ABI HLE_freeaddrinfo(void* res) noexcept;
int32_t  SCARLETT_MS_ABI HLE_WsaFdIsSet(intptr_t fd, void* set) noexcept;

void* SCARLETT_MS_ABI HLE_WinHttpOpen(LPCWSTR pszAgent, DWORD dwAccessType, LPCWSTR pszProxy, LPCWSTR pszProxyBypass, DWORD dwFlags) noexcept;
void* SCARLETT_MS_ABI HLE_WinHttpConnect(void* hSession, LPCWSTR pswzServerName, uint16_t nServerPort, DWORD dwReserved) noexcept;
void* SCARLETT_MS_ABI HLE_WinHttpOpenRequest(void* hConnect, LPCWSTR pwszVerb, LPCWSTR pwszObjectName, LPCWSTR pwszVersion, LPCWSTR pwszReferrer, const LPCWSTR* ppwszAcceptTypes, DWORD dwFlags) noexcept;
BOOL  SCARLETT_MS_ABI HLE_WinHttpCloseHandle(void* hInternet) noexcept;
BOOL  SCARLETT_MS_ABI HLE_WinHttpFailIo() noexcept;

HRESULT SCARLETT_MS_ABI HLE_HCInitialize(const void* args) noexcept;
void    SCARLETT_MS_ABI HLE_HCCleanup() noexcept;
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallCreate(void** call) noexcept;
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallCloseHandle(void* call) noexcept;
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallPerformAsync(void* call, void* asyncBlock) noexcept;
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallResponseGetStatusCode(void* call, uint32_t* statusCode) noexcept;
HRESULT SCARLETT_MS_ABI HLE_HCHttpCallResponseGetResponseString(void* call, const char** responseString) noexcept;

// --- MFPlat.DLL / MFReadWrite.dll ---
HRESULT SCARLETT_MS_ABI HLE_MFStartup(uint32_t Version, DWORD dwFlags) noexcept;
HRESULT SCARLETT_MS_ABI HLE_MFShutdown() noexcept;
HRESULT SCARLETT_MS_ABI HLE_MFCreateOutHandle(void** ppOut) noexcept;
HRESULT SCARLETT_MS_ABI HLE_MFCreateSourceReaderFromMediaSource(void* pMediaSource, void* pAttributes, void** ppSourceReader) noexcept;

// --- RPCRT4.dll ---
uint32_t SCARLETT_MS_ABI HLE_UuidCreate(GUID* outUuid) noexcept;

} // namespace scarlett::kernelx
