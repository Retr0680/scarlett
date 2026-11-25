#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/security.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/spatial_audio.hpp"
#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/xgr/networking.hpp"
#include "scarlett/xgr/session.hpp"
#include "scarlett/xgr/media_decoder.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/registry_spoof.hpp"
#include "scarlett/kernelx/topology.hpp"
#include "scarlett/kernelx/memory_tracker.hpp"
#include <string_view>
#include <unordered_map>

namespace scarlett::kernelx {

HRESULT __stdcall HLE_XGameRuntimeInitialize();
uint32_t __stdcall HLE_XSystemGetDeviceType();
void* __stdcall HLE_VirtualAllocEx_X(HANDLE, void*, SIZE_T, DWORD, DWORD);
BOOL __stdcall HLE_SetThreadpoolAffinityMask_X(HANDLE, DWORD_PTR);
HRESULT __stdcall HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient);

void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name) {
    static const std::unordered_map<std::string_view, void*> kMasterExports = {
        // --- KernelX Core Threading, Identity, & Memory ---
        {"XGameRuntimeInitialize",           reinterpret_cast<void*>(&HLE_XGameRuntimeInitialize)},
        {"XSystemGetDeviceType",             reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
        {"VirtualAllocEx",                   reinterpret_cast<void*>(&HLE_VirtualAllocEx_X)},
        {"SetThreadAffinityMask",            reinterpret_cast<void*>(&HLE_SetThreadpoolAffinityMask_X)},
        {"XAcquireSpinLock",                 reinterpret_cast<void*>(&HLE_XAcquireSpinLock)},
        {"XReleaseSpinLock",                 reinterpret_cast<void*>(&HLE_XReleaseSpinLock)},
        {"XSystemGetActiveProcessorMask",    reinterpret_cast<void*>(&HLE_XSystemGetActiveProcessorMask)},
        {"XSystemGetProcessorCount",         reinterpret_cast<void*>(&HLE_XSystemGetProcessorCount)},
        {"XSystemGetProcessorIdForLogicalCore", reinterpret_cast<void*>(&HLE_XSystemGetProcessorIdForLogicalCore)},
        {"GetTitleMemoryInfo",               reinterpret_cast<void*>(&HLE_GetTitleMemoryInfo)},
        {"RegOpenKeyExW",                    reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
        {"RegQueryValueExW",                 reinterpret_cast<void*>(&HLE_RegQueryValueExW)},

        // --- XTaskQueue & XAsync Engine ---
        {"XTaskQueueCreate",                 reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCreate)},
        {"XTaskQueueCloseHandle",            reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCloseHandle)},
        {"XTaskQueueSubmitCallback",         reinterpret_cast<void*>(&xgr::HLE_XTaskQueueSubmitCallback)},
        {"XTaskQueueDispatch",               reinterpret_cast<void*>(&xgr::HLE_XTaskQueueDispatch)},
        {"XAsyncGetStatus",                  reinterpret_cast<void*>(&xgr::HLE_XAsyncGetStatus)},
        {"XAsyncGetResult",                  reinterpret_cast<void*>(&xgr::HLE_XAsyncGetResult)},
        {"XUserAddAsync",                    reinterpret_cast<void*>(&xgr::HLE_XUserAddAsync)},
        {"XUserAddResult",                   reinterpret_cast<void*>(&xgr::HLE_XUserAddResult)},

        // --- GDK Store, Security, Save Management, Audio, Lifecycle, Networking & Token Broker ---
        {"XStoreQueryGameLicenseAsync",      reinterpret_cast<void*>(&xgr::HLE_XStoreQueryGameLicenseAsync)},
        {"XStoreQueryGameLicenseResult",     reinterpret_cast<void*>(&xgr::HLE_XStoreQueryGameLicenseResult)},
        {"XGameSaveInitializeProviderAsync",  reinterpret_cast<void*>(&xgr::HLE_XGameSaveInitializeProviderAsync)},
        {"XGameSaveInitializeProviderResult", reinterpret_cast<void*>(&xgr::HLE_XGameSaveInitializeProviderResult)},
        {"XGameSaveCloseProvider",            reinterpret_cast<void*>(&xgr::HLE_XGameSaveCloseProvider)},
        {"XGameSaveCreateUpdate",            reinterpret_cast<void*>(&xgr::HLE_XGameSaveCreateUpdate)},
        {"XGameSaveSubmitBlobWrite",         reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitBlobWrite)},
        {"XGameSaveSubmitBlobDelete",        reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitBlobDelete)},
        {"XGameSaveSubmitUpdateAsync",       reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitUpdateAsync)},
        {"XGameSaveSubmitUpdateResult",      reinterpret_cast<void*>(&xgr::HLE_XGameSaveSubmitUpdateResult)},
        {"XGameSaveCloseUpdate",             reinterpret_cast<void*>(&xgr::HLE_XGameSaveCloseUpdate)},
        {"XSpatialAudioCreateClient",        reinterpret_cast<void*>(&HLE_XSpatialAudioCreateClient)},
        {"XPackageGetStatus",                reinterpret_cast<void*>(&xgr::HLE_XPackageGetStatus)},
        {"XPackageGetCurrentProcessPackageIdentifier", reinterpret_cast<void*>(&xgr::HLE_XPackageGetCurrentProcessPackageIdentifier)},
        {"XGameLifecycleRegisterCallbacks",  reinterpret_cast<void*>(&xgr::HLE_XGameLifecycleRegisterCallbacks)},
        {"XGameLifecycleUnregisterCallbacks",reinterpret_cast<void*>(&xgr::HLE_XGameLifecycleUnregisterCallbacks)},
        {"XNetworkingGetLinkState",          reinterpret_cast<void*>(&xgr::HLE_XNetworkingGetLinkState)},
        {"XNetworkingQuerySecurityInformationAsync",  reinterpret_cast<void*>(&xgr::HLE_XNetworkingQuerySecurityInformationAsync)},
        {"XNetworkingQuerySecurityInformationResult", reinterpret_cast<void*>(&xgr::HLE_XNetworkingQuerySecurityInformationResult)},
        {"XGameSessionCreate",               reinterpret_cast<void*>(&xgr::HLE_XGameSessionCreate)},
        {"XGameSessionCloseHandle",          reinterpret_cast<void*>(&xgr::HLE_XGameSessionCloseHandle)},
        {"XGameSessionGetId",                reinterpret_cast<void*>(&xgr::HLE_XGameSessionGetId)},
        {"XUserGetTokenAndSignatureUtf16Async",  reinterpret_cast<void*>(&xgr::HLE_XUserGetTokenAndSignatureUtf16Async)},
        {"XUserGetTokenAndSignatureUtf16Result", reinterpret_cast<void*>(&xgr::HLE_XUserGetTokenAndSignatureUtf16Result)},

        // --- Scarlett Media & Video Decoding ---
        {"XMemAllocVideoPool",               reinterpret_cast<void*>(&xgr::HLE_XMemAllocVideoPool)},
        {"XMemFreeVideoPool",                reinterpret_cast<void*>(&xgr::HLE_XMemFreeVideoPool)},
        {"XVideoDecoderCreate",              reinterpret_cast<void*>(&xgr::HLE_XVideoDecoderCreate)},
        {"XVideoDecoderDecodeFrameAsync",    reinterpret_cast<void*>(&xgr::HLE_XVideoDecoderDecodeFrameAsync)},
        {"XVideoDecoderDecodeFrameResult",   reinterpret_cast<void*>(&xgr::HLE_XVideoDecoderDecodeFrameResult)},
        {"XVideoDecoderClose",               reinterpret_cast<void*>(&xgr::HLE_XVideoDecoderClose)},

        // --- Virtual Volume Router (G:\, D:\, T:\ VFS) ---
        {"CreateFileW",                      reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFileW)},
        {"CreateFile2",                      reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFile2)},
        {"GetFileAttributesExW",             reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesExW)},
        {"GetFileAttributesW",               reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW)},

        // --- Monolithic D3D12.X & GameInput ---
        {"D3D12XboxCreateDevice",            reinterpret_cast<void*>(&gx12::HLE_D3D12XboxCreateDevice)},
        {"GameInputCreate",                  reinterpret_cast<void*>(&xgr::HLE_GameInputCreate)}
    };

    if (auto it = kMasterExports.find(func_name); it != kMasterExports.end()) {
        return it->second;
    }

    // Default system dll fallback pass-through
    if (dll_name == "KERNEL32.dll" || dll_name == "kernelx.dll" ||
        dll_name.starts_with("api-ms-win-core-")) {
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
            if (void* p = reinterpret_cast<void*>(GetProcAddress(k32, func_name.data()))) {
                return p;
            }
        }
    }

    return nullptr; // Falls back to runtime diagnostic stub generation via SyscallTracer
}

}