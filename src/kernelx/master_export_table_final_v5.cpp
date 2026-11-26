#include "scarlett/win32_compat.hpp"
#include <string_view>
#include <cctype>

// Clean Flat Forward Declarations of HLE Methods (Decoupled from Class-Header constraints)
namespace scarlett::kernelx {
    void* SCARLETT_MS_ABI HLE_GetConsoleType() noexcept;
    void* SCARLETT_MS_ABI HLE_XSystemGetDeviceType() noexcept;
    void* SCARLETT_MS_ABI HLE_XMemAllocDefault(size_t, uint64_t);
    void  SCARLETT_MS_ABI HLE_XMemFreeDefault(void*, uint64_t);
    void* SCARLETT_MS_ABI HLE_VirtualAlloc(void*, SIZE_T, DWORD, DWORD);
    BOOL  SCARLETT_MS_ABI HLE_VirtualFree(void*, SIZE_T, DWORD);
    BOOL  SCARLETT_MS_ABI HLE_MapTitlePhysicalPages(void*, ULONG_PTR, ULONG, const ULONG_PTR*);
    BOOL  SCARLETT_MS_ABI HLE_QueryPerformanceCounter(LARGE_INTEGER*);
    BOOL  SCARLETT_MS_ABI HLE_QueryPerformanceFrequency(LARGE_INTEGER*);
    void  SCARLETT_MS_ABI HLE_OutputDebugStringA(LPCSTR);

    // Sync Primitives
    void* SCARLETT_MS_ABI HLE_WaitOnAddress(void*, void*, size_t, uint32_t);
    void* SCARLETT_MS_ABI HLE_WakeByAddressSingle(void*);
    void* SCARLETT_MS_ABI HLE_WakeByAddressAll(void*);
    void* SCARLETT_MS_ABI HLE_InitializeCriticalSectionAndSpinCount(void*, uint32_t);
    void* SCARLETT_MS_ABI HLE_EnterCriticalSection(void*);
    void* SCARLETT_MS_ABI HLE_LeaveCriticalSection(void*);
    void* SCARLETT_MS_ABI HLE_DeleteCriticalSection(void*);
    void* SCARLETT_MS_ABI HLE_AcquireSRWLockExclusive(void*);
    void* SCARLETT_MS_ABI HLE_ReleaseSRWLockExclusive(void*);
    void* SCARLETT_MS_ABI HLE_AcquireSRWLockShared(void*);
    void* SCARLETT_MS_ABI HLE_ReleaseSRWLockShared(void*);

    // Registry Spoofing
    LSTATUS SCARLETT_MS_ABI HLE_RegOpenKeyExW(HKEY, LPCWSTR, DWORD, REGSAM, PHKEY) noexcept;
    LSTATUS SCARLETT_MS_ABI HLE_RegQueryValueExW(HKEY, LPCWSTR, LPDWORD, LPDWORD, LPBYTE, LPDWORD) noexcept;

    // Topology & Memory Budget Shims
    DWORD_PTR SCARLETT_MS_ABI HLE_SetThreadAffinityMask(HANDLE, DWORD_PTR);
    BOOL      SCARLETT_MS_ABI HLE_GetSystemCpuSetInformation(void*, ULONG, ULONG*, HANDLE, ULONG);
    BOOL      SCARLETT_MS_ABI HLE_GlobalMemoryStatusEx(void*);
    BOOL      SCARLETT_MS_ABI HLE_JobTitleMemoryStatus(void*);

    // PLM App Lifecycle
    HRESULT   SCARLETT_MS_ABI HLE_RegisterAppStateChangeNotification(void*, void*, void**);
    void      SCARLETT_MS_ABI HLE_UnregisterAppStateChangeNotification(void*);

    // Audio Client
    HRESULT   SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID, void**);
}

// Flat bindings to VirtualVolumeRouter hooks
namespace scarlett::xstorage {
    HANDLE SCARLETT_MS_ABI HLE_CreateFileW(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
    HANDLE SCARLETT_MS_ABI HLE_CreateFile2(LPCWSTR, DWORD, DWORD, DWORD, LPCREATEFILE2_EXTENDED_PARAMETERS);
    BOOL   SCARLETT_MS_ABI HLE_GetFileAttributesExW(LPCWSTR, GET_FILEEX_INFO_LEVELS, LPVOID);
    DWORD  SCARLETT_MS_ABI HLE_GetFileAttributesW(LPCWSTR);
    HRESULT SCARLETT_MS_ABI HLE_DStorageGetFactory(REFIID, void**);
}

namespace scarlett::gx12 {
    HRESULT SCARLETT_MS_ABI HLE_D3D12XboxCreateDevice(IUnknown*, const void*, REFIID, void**);
}

namespace scarlett::xgr {
    // Task Queues & Async Engine
    HRESULT SCARLETT_MS_ABI HLE_XTaskQueueCreate(uint32_t, uint32_t, void**);
    void    SCARLETT_MS_ABI HLE_XTaskQueueCloseHandle(void*);
    HRESULT SCARLETT_MS_ABI HLE_XTaskQueueSubmitCallback(void*, uint32_t, void*, void*);
    bool    SCARLETT_MS_ABI HLE_XTaskQueueDispatch(void*, uint32_t, uint32_t);
    HRESULT SCARLETT_MS_ABI HLE_XAsyncGetStatus(void*, bool);
    HRESULT SCARLETT_MS_ABI HLE_XAsyncGetResult(void*, const void*, size_t, void*, size_t*);
    HRESULT SCARLETT_MS_ABI HLE_XUserAddAsync(uint32_t, void*);
    HRESULT SCARLETT_MS_ABI HLE_XUserAddResult(void*, uint64_t*);
    HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Async(uint64_t, const char16_t*, const char16_t*, const char16_t*, size_t, const uint8_t*, void*);
    HRESULT SCARLETT_MS_ABI HLE_XUserGetTokenAndSignatureUtf16Result(void*, size_t, void*, void**, size_t*);
    HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseAsync(void*);
    HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseResult(void*, void*);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderAsync(const char*, const char*, uint8_t, void*);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderResult(void*, void**);
    void    SCARLETT_MS_ABI HLE_XGameSaveCloseProvider(void*);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveCreateUpdate(void*, const char*, void**);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobWrite(void*, const char*, const uint8_t*, uint32_t);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobDelete(void*, const char*);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateAsync(void*, void*);
    HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateResult(void*);
    void    SCARLETT_MS_ABI HLE_XGameSaveCloseUpdate(void*);
    HRESULT SCARLETT_MS_ABI HLE_XNetworkingGetConnectivityHint(void*);
    HRESULT SCARLETT_MS_ABI HLE_XNetworkingRegisterConnectivityHintChanged(void*, void*, void**);
    void    SCARLETT_MS_ABI HLE_XNetworkingUnregisterConnectivityHintChanged(void*);
    HRESULT SCARLETT_MS_ABI HLE_XAppCaptureRegisterIsCapturingChanged(void*, void*, void**);

    // Audio & GameInput
    HRESULT SCARLETT_MS_ABI HLE_GameInputCreate(void**);
    HRESULT SCARLETT_MS_ABI HLE_XAudio2Create(void**, UINT32, UINT32);
}

namespace scarlett::kernelx {

struct ExportEntry {
    std::string_view module_name;
    std::string_view function_name;
    void*            hle_func_ptr;
};

static const ExportEntry kMasterExports[] = {
    // --- kernelx.dll (Core OS, Memory, Sync, VFS, Registry, Topology, PLM) ---
    {"kernelx.dll", "GetConsoleType",                   reinterpret_cast<void*>(&HLE_GetConsoleType)},
    {"kernelx.dll", "XSystemGetDeviceType",             reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
    {"kernelx.dll", "XMemAllocDefault",                 reinterpret_cast<void*>(&HLE_XMemAllocDefault)},
    {"kernelx.dll", "XMemFreeDefault",                  reinterpret_cast<void*>(&HLE_XMemFreeDefault)},
    {"kernelx.dll", "VirtualAlloc",                     reinterpret_cast<void*>(&HLE_VirtualAlloc)},
    {"kernelx.dll", "VirtualFree",                      reinterpret_cast<void*>(&HLE_VirtualFree)},
    {"kernelx.dll", "MapTitlePhysicalPages",            reinterpret_cast<void*>(&HLE_MapTitlePhysicalPages)},
    {"kernelx.dll", "QueryPerformanceCounter",          reinterpret_cast<void*>(&HLE_QueryPerformanceCounter)},
    {"kernelx.dll", "QueryPerformanceFrequency",        reinterpret_cast<void*>(&HLE_QueryPerformanceFrequency)},
    {"kernelx.dll", "OutputDebugStringA",               reinterpret_cast<void*>(&HLE_OutputDebugStringA)},
    {"kernelx.dll", "WaitOnAddress",                    reinterpret_cast<void*>(&HLE_WaitOnAddress)},
    {"kernelx.dll", "WakeByAddressSingle",              reinterpret_cast<void*>(&HLE_WakeByAddressSingle)},
    {"kernelx.dll", "WakeByAddressAll",                 reinterpret_cast<void*>(&HLE_WakeByAddressAll)},
    {"kernelx.dll", "InitializeCriticalSectionAndSpinCount", reinterpret_cast<void*>(&HLE_InitializeCriticalSectionAndSpinCount)},
    {"kernelx.dll", "EnterCriticalSection",             reinterpret_cast<void*>(&HLE_EnterCriticalSection)},
    {"kernelx.dll", "LeaveCriticalSection",             reinterpret_cast<void*>(&HLE_LeaveCriticalSection)},
    {"kernelx.dll", "DeleteCriticalSection",            reinterpret_cast<void*>(&HLE_DeleteCriticalSection)},
    {"kernelx.dll", "AcquireSRWLockExclusive",          reinterpret_cast<void*>(&HLE_AcquireSRWLockExclusive)},
    {"kernelx.dll", "ReleaseSRWLockExclusive",          reinterpret_cast<void*>(&HLE_ReleaseSRWLockExclusive)},
    {"kernelx.dll", "AcquireSRWLockShared",             reinterpret_cast<void*>(&HLE_AcquireSRWLockShared)},
    {"kernelx.dll", "ReleaseSRWLockShared",            reinterpret_cast<void*>(&HLE_ReleaseSRWLockShared)},
    {"kernelx.dll", "RegOpenKeyExW",                    reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
    {"kernelx.dll", "RegQueryValueExW",                 reinterpret_cast<void*>(&HLE_RegQueryValueExW)},
    {"kernelx.dll", "SetThreadAffinityMask",            reinterpret_cast<void*>(&HLE_SetThreadAffinityMask)},
    {"kernelx.dll", "GetLogicalProcessorInformation",   reinterpret_cast<void*>(&HLE_GetSystemCpuSetInformation)},
    {"kernelx.dll", "GlobalMemoryStatusEx",             reinterpret_cast<void*>(&HLE_GlobalMemoryStatusEx)},
    {"kernelx.dll", "JobTitleMemoryStatus",             reinterpret_cast<void*>(&HLE_JobTitleMemoryStatus)},
    {"kernelx.dll", "RegisterAppStateChangeNotification",   reinterpret_cast<void*>(&HLE_RegisterAppStateChangeNotification)},
    {"kernelx.dll", "UnregisterAppStateChangeNotification", reinterpret_cast<void*>(&HLE_UnregisterAppStateChangeNotification)},
    
    // Bind flat resolved functions from scarlett::xstorage directly (eliminates VirtualVolumeRouter compilation checks here)
    {"kernelx.dll", "CreateFileW",                      reinterpret_cast<void*>(&scarlett::xstorage::HLE_CreateFileW)},
    {"kernelx.dll", "CreateFile2",                      reinterpret_cast<void*>(&scarlett::xstorage::HLE_CreateFile2)},
    {"kernelx.dll", "GetFileAttributesExW",             reinterpret_cast<void*>(&scarlett::xstorage::HLE_GetFileAttributesExW)},
    {"kernelx.dll", "GetFileAttributesW",               reinterpret_cast<void*>(&scarlett::xstorage::HLE_GetFileAttributesW)},
    {"kernelx.dll", "WriteFile",                        reinterpret_cast<void*>(&::WriteFile)},
    {"kernelx.dll", "ReadFile",                         reinterpret_cast<void*>(&::ReadFile)},
    {"kernelx.dll", "CloseHandle",                      reinterpret_cast<void*>(&::CloseHandle)},

    // --- xgameruntime.dll ---
    {"xgameruntime.dll", "XTaskQueueCreate",                         reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCreate)},
    {"xgameruntime.dll", "XTaskQueueCloseHandle",                    reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCloseHandle)},
    {"xgameruntime.dll", "XTaskQueueSubmitCallback",                 reinterpret_cast<void*>(&xgr::HLE_XTaskQueueSubmitCallback)},
    {"xgameruntime.dll", "XTaskQueueDispatch",                       reinterpret_cast<void*>(&xgr::HLE_XTaskQueueDispatch)},
    {"xgameruntime.dll", "XAsyncGetStatus",                          reinterpret_cast<void*>(&xgr::HLE_XAsyncGetStatus)},
    {"xgameruntime.dll", "XAsyncGetResult",                          reinterpret_cast<void*>(&xgr::HLE_XAsyncGetResult)},
    {"xgameruntime.dll", "XUserAddAsync",                            reinterpret_cast<void*>(&xgr::HLE_XUserAddAsync)},
    {"xgameruntime.dll", "XUserAddResult",                           reinterpret_cast<void*>(&xgr::HLE_XUserAddResult)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Async",      reinterpret_cast<void*>(&xgr::HLE_XUserGetTokenAndSignatureUtf16Async)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Result",     reinterpret_cast<void*>(&xgr::HLE_XUserGetTokenAndSignatureUtf16Result)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseAsync",              reinterpret_cast<void*>(&xgr::HLE_XStoreQueryGameLicenseAsync)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseResult",             reinterpret_cast<void*>(&xgr::HLE_XStoreQueryGameLicenseResult)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderAsync",         reinterpret_cast<void*>(&xgr::HLE_XGameSaveInitializeProviderAsync)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderResult",        reinterpret_cast<void*>(&xgr::HLE_XGameSaveInitializeProviderResult)},
    {"xgameruntime.dll", "XGameSaveCloseProvider",                   reinterpret_cast<void*>(&xgr::HLE_XGameSaveCloseProvider)},
    {"xgameruntime.dll", "XGameSaveCreateUpdate",                    reinterpret_cast<void*>(&xgr::HLE_XGameSaveCreateUpdate)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobWrite",                 reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitBlobWrite)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobDelete",                reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitBlobDelete)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateAsync",               reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitUpdateAsync)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateResult",              reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitUpdateResult)},
    {"xgameruntime.dll", "XGameSaveCloseUpdate",                     reinterpret_cast<void*>(&xgr::HLE_XGameSaveCloseUpdate)},
    {"xgameruntime.dll", "XNetworkingGetConnectivityHint",           reinterpret_cast<void*>(&xgr::HLE_XNetworkingGetConnectivityHint)},
    {"xgameruntime.dll", "XNetworkingRegisterConnectivityHintChanged",   reinterpret_cast<void*>(&xgr::HLE_XNetworkingRegisterConnectivityHintChanged)},
    {"xgameruntime.dll", "XNetworkingUnregisterConnectivityHintChanged", reinterpret_cast<void*>(&xgr::HLE_XNetworkingUnregisterConnectivityHintChanged)},
    {"xgameruntime.dll", "XAppCaptureRegisterIsCapturingChanged",    reinterpret_cast<void*>(&xgr::HLE_XAppCaptureRegisterIsCapturingChanged)},

    // --- gameinput.dll / xaudio2_9.dll / mmdevapi.dll / dstorage_x.dll / d3d12_x.dll ---
    {"gameinput.dll",   "GameInputCreate",              reinterpret_cast<void*>(&xgr::HLE_GameInputCreate)},
    {"xaudio2_9.dll",   "XAudio2Create",                reinterpret_cast<void*>(&xgr::HLE_XAudio2Create)},
    {"mmdevapi.dll",    "ActivateSpatialAudioClient",   reinterpret_cast<void*>(&HLE_XSpatialAudioCreateClient)},
    {"dstorage_x.dll",  "DStorageGetFactory",           reinterpret_cast<void*>(&xstorage::HLE_DStorageGetFactory)},
    {"d3d12_x.dll",     "D3D12XboxCreateDevice",        reinterpret_cast<void*>(&gx12::HLE_D3D12XboxCreateDevice)}
};

static bool CaseInsensitiveEquals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name) noexcept {
    for (const auto& entry : kMasterExports) {
        if (CaseInsensitiveEquals(entry.module_name, dll_name) &&
            entry.function_name == func_name) {
            return entry.hle_func_ptr;
        }
    }
    for (const auto& entry : kMasterExports) {
        if (entry.function_name == func_name) {
            return entry.hle_func_ptr;
        }
    }
    return nullptr;
}

}