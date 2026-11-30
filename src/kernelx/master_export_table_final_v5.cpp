#include "scarlett/win32_compat.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/registry_spoof.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/security.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/spatial_audio.hpp"
#include "scarlett/xgr/acp_audio_hle.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include <cctype>
#include <string_view>

namespace scarlett::kernelx {

HRESULT SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient);

struct ExportEntry {
    std::string_view module_name;
    std::string_view function_name;
    void*            hle_func_ptr;
};

static const ExportEntry kMasterExports[] = {
    // --- kernelx.dll (Core OS, Unified Memory, VFS, Registry, File I/O) ---
    {"kernelx.dll", "GetConsoleType",            reinterpret_cast<void*>(&HLE_GetConsoleType)},
    {"kernelx.dll", "XSystemGetDeviceType",      reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
    {"kernelx.dll", "XMemAllocDefault",          reinterpret_cast<void*>(&HLE_XMemAllocDefault)},
    {"kernelx.dll", "XMemFreeDefault",           reinterpret_cast<void*>(&HLE_XMemFreeDefault)},
    {"kernelx.dll", "VirtualAlloc",              reinterpret_cast<void*>(&HLE_VirtualAlloc)},
    {"kernelx.dll", "VirtualFree",               reinterpret_cast<void*>(&HLE_VirtualFree)},
    {"kernelx.dll", "MapTitlePhysicalPages",     reinterpret_cast<void*>(&HLE_MapTitlePhysicalPages)},
    {"kernelx.dll", "QueryPerformanceCounter",   reinterpret_cast<void*>(&HLE_QueryPerformanceCounter)},
    {"kernelx.dll", "QueryPerformanceFrequency", reinterpret_cast<void*>(&HLE_QueryPerformanceFrequency)},
    {"kernelx.dll", "OutputDebugStringA",        reinterpret_cast<void*>(&HLE_OutputDebugStringA)},
    {"kernelx.dll", "RegOpenKeyExW",             reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
    {"kernelx.dll", "RegQueryValueExW",          reinterpret_cast<void*>(&HLE_RegQueryValueExW)},
    {"kernelx.dll", "CreateFileW",               reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW)},
    {"kernelx.dll", "CreateFile2",               reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFile2)},
    {"kernelx.dll", "GetFileAttributesExW",      reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileAttributesExW)},
    {"kernelx.dll", "GetFileAttributesW",        reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW)},
    {"kernelx.dll", "GetFileSizeEx",             reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileSizeEx)},
    {"kernelx.dll", "SetFilePointerEx",          reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_SetFilePointerEx)},
    {"kernelx.dll", "FindFirstFileW",            reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindFirstFileW)},
    {"kernelx.dll", "FindNextFileW",             reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindNextFileW)},
    {"kernelx.dll", "FindClose",                 reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindClose)},
    {"kernelx.dll", "CreateDirectoryW",          reinterpret_cast<void*>(&::CreateDirectoryW)},
    {"kernelx.dll", "WriteFile",                 reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_WriteFile)},
    {"kernelx.dll", "ReadFile",                  reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_ReadFile)},
    {"kernelx.dll", "CloseHandle",               reinterpret_cast<void*>(&HLE_CloseHandle)},
    {"kernelx.dll", "CreateThread",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_CreateThread)},
    {"kernelx.dll", "GetExitCodeThread",         reinterpret_cast<void*>(&HLE_GetExitCodeThread)},
    {"kernelx.dll", "ResumeThread",              reinterpret_cast<void*>(&HLE_ResumeThread)},
    {"kernelx.dll", "CreateEventW",              reinterpret_cast<void*>(&HLE_CreateEventW)},
    {"kernelx.dll", "SetEvent",                  reinterpret_cast<void*>(&HLE_SetEvent)},
    {"kernelx.dll", "ResetEvent",                reinterpret_cast<void*>(&HLE_ResetEvent)},
    {"kernelx.dll", "WaitForSingleObject",       reinterpret_cast<void*>(&HLE_WaitForSingleObject)},
    {"kernelx.dll", "WaitForSingleObjectEx",     reinterpret_cast<void*>(&HLE_WaitForSingleObjectEx)},
    {"kernelx.dll", "WaitForMultipleObjects",    reinterpret_cast<void*>(&HLE_WaitForMultipleObjects)},
    {"kernelx.dll", "InitializeCriticalSection", reinterpret_cast<void*>(&HLE_InitializeCriticalSection)},
    {"kernelx.dll", "InitializeCriticalSectionAndSpinCount", reinterpret_cast<void*>(&HLE_InitializeCriticalSectionAndSpinCount)},
    {"kernelx.dll", "EnterCriticalSection",      reinterpret_cast<void*>(&HLE_EnterCriticalSection)},
    {"kernelx.dll", "TryEnterCriticalSection",   reinterpret_cast<void*>(&HLE_TryEnterCriticalSection)},
    {"kernelx.dll", "LeaveCriticalSection",      reinterpret_cast<void*>(&HLE_LeaveCriticalSection)},
    {"kernelx.dll", "DeleteCriticalSection",     reinterpret_cast<void*>(&HLE_DeleteCriticalSection)},
    {"kernelx.dll", "GetModuleHandleA",          reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetModuleHandleA)},
    {"kernelx.dll", "GetModuleHandleW",          reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetModuleHandleW)},
    {"kernelx.dll", "LoadLibraryA",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_LoadLibraryA)},
    {"kernelx.dll", "LoadLibraryW",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_LoadLibraryW)},
    {"kernelx.dll", "GetProcAddress",            reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetProcAddress)},
    {"kernelx.dll", "RtlAddVectoredExceptionHandler",    reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RtlAddVectoredExceptionHandler)},
    {"kernelx.dll", "RtlRemoveVectoredExceptionHandler", reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RtlRemoveVectoredExceptionHandler)},
    {"kernelx.dll", "SetUnhandledExceptionFilter",       reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_SetUnhandledExceptionFilter)},
    {"kernelx.dll", "RaiseException",                    reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RaiseException)},

    // --- xgameruntime.dll (XTaskQueue, XAsync, XUser, XStore, XGameSave) ---
    {"xgameruntime.dll", "XTaskQueueCreate",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueCreate)},
    {"xgameruntime.dll", "XTaskQueueCloseHandle",                reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueCloseHandle)},
    {"xgameruntime.dll", "XTaskQueueSubmitCallback",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueSubmitCallback)},
    {"xgameruntime.dll", "XTaskQueueDispatch",                   reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueDispatch)},
    {"xgameruntime.dll", "XAsyncGetStatus",                      reinterpret_cast<void*>(&scarlett::xgr::HLE_XAsyncGetStatus)},
    {"xgameruntime.dll", "XAsyncGetResult",                      reinterpret_cast<void*>(&scarlett::xgr::HLE_XAsyncGetResult)},
    {"xgameruntime.dll", "XUserAddAsync",                        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserAddAsync)},
    {"xgameruntime.dll", "XUserAddResult",                       reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserAddResult)},
    {"xgameruntime.dll", "XUserCloseHandle",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserCloseHandle)},
    {"xgameruntime.dll", "XUserDuplicateHandle",                 reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserDuplicateHandle)},
    {"xgameruntime.dll", "XUserGetId",                           reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetId)},
    {"xgameruntime.dll", "XUserGetState",                        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetState)},
    {"xgameruntime.dll", "XUserGetGamertag",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetGamertag)},
    {"xgameruntime.dll", "XUserCheckPrivilege",                  reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserCheckPrivilege)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Async",         reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Async)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16GetResultSize", reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16GetResultSize)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Result",        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Result)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseAsync",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XStoreQueryGameLicenseAsync)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseResult",         reinterpret_cast<void*>(&scarlett::xgr::HLE_XStoreQueryGameLicenseResult)},
    {"xgameruntime.dll", "XGameSaveInitializeProvider",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProvider)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderAsync",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProviderAsync)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderResult",    reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProviderResult)},
    {"xgameruntime.dll", "XGameSaveCloseProvider",               reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseProvider)},
    {"xgameruntime.dll", "XGameSaveGetRemainingQuotaAsync",      reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveGetRemainingQuotaAsync)},
    {"xgameruntime.dll", "XGameSaveGetRemainingQuotaResult",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveGetRemainingQuotaResult)},
    {"xgameruntime.dll", "XGameSaveCreateContainer",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCreateContainer)},
    {"xgameruntime.dll", "XGameSaveCloseContainer",              reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseContainer)},
    {"xgameruntime.dll", "XGameSaveDeleteContainerAsync",        reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveDeleteContainerAsync)},
    {"xgameruntime.dll", "XGameSaveDeleteContainerResult",       reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveDeleteContainerResult)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataAsync",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataAsync)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataGetResultSize",   reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataGetResultSize)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataResult",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataResult)},
    {"xgameruntime.dll", "XGameSaveEnumerateContainerInfo",      reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateContainerInfo)},
    {"xgameruntime.dll", "XGameSaveEnumerateContainerInfoByName",reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateContainerInfoByName)},
    {"xgameruntime.dll", "XGameSaveEnumerateBlobInfo",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateBlobInfo)},
    {"xgameruntime.dll", "XGameSaveEnumerateBlobInfoByName",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateBlobInfoByName)},
    {"xgameruntime.dll", "XGameSaveCreateUpdate",                reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCreateUpdate)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobWrite",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitBlobWrite)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobDelete",            reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitBlobDelete)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateAsync",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitUpdateAsync)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateResult",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitUpdateResult)},
    {"xgameruntime.dll", "XGameSaveCloseUpdate",                 reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseUpdate)},

    // --- gameinput.dll / xaudio2_9.dll / mmdevapi.dll / d3d12_x.dll ---
    {"gameinput.dll", "GameInputCreate",            reinterpret_cast<void*>(&scarlett::xgr::HLE_GameInputCreate)},
    {"xaudio2_9.dll", "XAudio2Create",              reinterpret_cast<void*>(&scarlett::xgr::HLE_XAudio2Create)},
    {"mmdevapi.dll",  "ActivateSpatialAudioClient", reinterpret_cast<void*>(&HLE_XSpatialAudioCreateClient)},
    {"d3d12_x.dll",   "D3D12XboxCreateDevice",      reinterpret_cast<void*>(&scarlett::gx12::HLE_D3D12XboxCreateDevice)}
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

void ForEachMasterScarlettExport(
    void (*callback)(std::string_view module_name, std::string_view func_name, void* func_ptr, void* user_ctx),
    void* user_ctx) noexcept {
    if (!callback) return;
    for (const auto& entry : kMasterExports) {
        callback(entry.module_name, entry.function_name, entry.hle_func_ptr, user_ctx);
    }
}

}