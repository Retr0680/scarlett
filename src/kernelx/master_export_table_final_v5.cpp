#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/registry_spoof.hpp"
#include "scarlett/kernelx/topology.hpp"
#include "scarlett/kernelx/memory_tracker.hpp"
#include "scarlett/kernelx/plm_lifecycle.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/xstorage/xstorage_queue.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/security.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/spatial_audio.hpp"
#include "scarlett/xgr/acp_audio_hle.hpp"
#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/xgr/networking.hpp"
#include "scarlett/xgr/session.hpp"
#include "scarlett/xgr/media_decoder.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include <algorithm>
#include <cctype>
#include <string>
#include <string_view>

namespace scarlett::kernelx {

HRESULT SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient);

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
    {"kernelx.dll", "WaitOnAddress",                    reinterpret_cast<void*>(&SyncBridge::HLE_WaitOnAddress)},
    {"kernelx.dll", "WakeByAddressSingle",              reinterpret_cast<void*>(&SyncBridge::HLE_WakeByAddressSingle)},
    {"kernelx.dll", "WakeByAddressAll",                 reinterpret_cast<void*>(&SyncBridge::HLE_WakeByAddressAll)},
    {"kernelx.dll", "InitializeCriticalSectionAndSpinCount", reinterpret_cast<void*>(&SyncBridge::HLE_InitializeCriticalSectionAndSpinCount)},
    {"kernelx.dll", "EnterCriticalSection",             reinterpret_cast<void*>(&SyncBridge::HLE_EnterCriticalSection)},
    {"kernelx.dll", "LeaveCriticalSection",             reinterpret_cast<void*>(&SyncBridge::HLE_LeaveCriticalSection)},
    {"kernelx.dll", "DeleteCriticalSection",            reinterpret_cast<void*>(&SyncBridge::HLE_DeleteCriticalSection)},
    {"kernelx.dll", "AcquireSRWLockExclusive",          reinterpret_cast<void*>(&SyncBridge::HLE_AcquireSRWLockExclusive)},
    {"kernelx.dll", "ReleaseSRWLockExclusive",          reinterpret_cast<void*>(&SyncBridge::HLE_ReleaseSRWLockExclusive)},
    {"kernelx.dll", "AcquireSRWLockShared",             reinterpret_cast<void*>(&SyncBridge::HLE_AcquireSRWLockShared)},
    {"kernelx.dll", "ReleaseSRWLockShared",            reinterpret_cast<void*>(&SyncBridge::HLE_ReleaseSRWLockShared)},
    {"kernelx.dll", "RegOpenKeyExW",                    reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
    {"kernelx.dll", "RegQueryValueExW",                 reinterpret_cast<void*>(&HLE_RegQueryValueExW)},
    {"kernelx.dll", "SetThreadAffinityMask",            reinterpret_cast<void*>(&TopologySpoofer::HLE_SetThreadAffinityMask)},
    {"kernelx.dll", "GetLogicalProcessorInformation",   reinterpret_cast<void*>(&TopologySpoofer::HLE_GetSystemCpuSetInformation)},
    {"kernelx.dll", "GlobalMemoryStatusEx",             reinterpret_cast<void*>(&MemoryBudgetTracker::HLE_GlobalMemoryStatusEx)},
    {"kernelx.dll", "JobTitleMemoryStatus",             reinterpret_cast<void*>(&MemoryBudgetTracker::HLE_JobTitleMemoryStatus)},
    {"kernelx.dll", "RegisterAppStateChangeNotification",   reinterpret_cast<void*>(&PlmLifecycleEngine::HLE_RegisterAppStateChangeNotification)},
    {"kernelx.dll", "UnregisterAppStateChangeNotification", reinterpret_cast<void*>(&PlmLifecycleEngine::HLE_UnregisterAppStateChangeNotification)},
    {"kernelx.dll", "CreateFileW",                      reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFileW)},
    {"kernelx.dll", "CreateFile2",                      reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFile2)},
    {"kernelx.dll", "GetFileAttributesExW",             reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesExW)},
    {"kernelx.dll", "GetFileAttributesW",               reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW)},
    {"kernelx.dll", "WriteFile",                        reinterpret_cast<void*>(&::WriteFile)},
    {"kernelx.dll", "ReadFile",                         reinterpret_cast<void*>(&::ReadFile)},
    {"kernelx.dll", "CloseHandle",                      reinterpret_cast<void*>(&::CloseHandle)},

    // --- xgameruntime.dll (XTaskQueue, XAsync, XUser, XStore, XGameSave, Networking, Lifecycle) ---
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

    // --- gameinput.dll / xaudio2_9.dll / mmdevapi.dll / dStorage_x.dll / d3d12_x.dll ---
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