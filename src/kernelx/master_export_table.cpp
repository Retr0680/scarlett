#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <string_view>
#include <unordered_map>

namespace scarlett::kernelx {

// Forward declarations from Phase 1 kernelx_mvp.cpp
HRESULT __stdcall HLE_XGameRuntimeInitialize();
uint32_t __stdcall HLE_XSystemGetDeviceType();
void* __stdcall HLE_VirtualAllocEx_X(HANDLE, void*, SIZE_T, DWORD, DWORD);
BOOL __stdcall HLE_SetThreadpoolAffinityMask_X(HANDLE, DWORD_PTR);

void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name) {
    static const std::unordered_map<std::string_view, void*> kMasterExports = {
        // --- Phase 1: KernelX & System Identity ---
        {"XGameRuntimeInitialize",   reinterpret_cast<void*>(&HLE_XGameRuntimeInitialize)},
        {"XSystemGetDeviceType",     reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
        {"VirtualAllocEx",           reinterpret_cast<void*>(&HLE_VirtualAllocEx_X)},
        {"SetThreadAffinityMask",    reinterpret_cast<void*>(&HLE_SetThreadpoolAffinityMask_X)},

        // --- Phase 3: XTaskQueue & XAsync Engine (xgameruntime.dll) ---
        {"XTaskQueueCreate",         reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCreate)},
        {"XTaskQueueCloseHandle",    reinterpret_cast<void*>(&xgr::HLE_XTaskQueueCloseHandle)},
        {"XTaskQueueSubmitCallback", reinterpret_cast<void*>(&xgr::HLE_XTaskQueueSubmitCallback)},
        {"XTaskQueueDispatch",       reinterpret_cast<void*>(&xgr::HLE_XTaskQueueDispatch)},
        {"XAsyncGetStatus",          reinterpret_cast<void*>(&xgr::HLE_XAsyncGetStatus)},
        {"XAsyncGetResult",          reinterpret_cast<void*>(&xgr::HLE_XAsyncGetResult)},
        {"XUserAddAsync",            reinterpret_cast<void*>(&xgr::HLE_XUserAddAsync)},
        {"XUserAddResult",           reinterpret_cast<void*>(&xgr::HLE_XUserAddResult)},

        // --- Phase 5: Virtual Volume Router (G:\, D:\, T:\ VFS) ---
        {"CreateFileW",              reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFileW)},
        {"CreateFile2",              reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_CreateFile2)},
        {"GetFileAttributesExW",     reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesExW)},
        {"GetFileAttributesW",       reinterpret_cast<void*>(&xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW)},

        // --- Phase 7: Monolithic D3D12.X & GameInput ---
        {"D3D12XboxCreateDevice",    reinterpret_cast<void*>(&gx12::HLE_D3D12XboxCreateDevice)},
        {"GameInputCreate",          reinterpret_cast<void*>(&xgr::HLE_GameInputCreate)}
    };

    if (auto it = kMasterExports.find(func_name); it != kMasterExports.end()) {
        return it->second;
    }

    // Safe pass-through to host Windows 11 kernel32.dll / ntdll.dll for standard Win32 APIs
    if (dll_name == "KERNEL32.dll" || dll_name == "kernelx.dll" ||
        dll_name.starts_with("api-ms-win-core-")) {
        if (HMODULE k32 = GetModuleHandleW(L"kernel32.dll")) {
            if (void* p = reinterpret_cast<void*>(GetProcAddress(k32, func_name.data()))) {
                return p;
            }
        }
    }

    return nullptr; // Emits a 64-byte JIT diagnostic stub via SyscallTracer
}

}