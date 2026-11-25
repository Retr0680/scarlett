#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>

namespace scarlett::xgr {

struct XboxGameSaveProviderObject;
using XboxGameSaveProviderHandle = XboxGameSaveProviderObject*;

struct XboxGameSaveProviderObject {
    uint32_t              magic = 0x53415645; // 'SAVE'
    std::atomic<uint32_t> ref_count{1};
    wchar_t               save_directory_path[MAX_PATH];
};

// Initializes the title's sandboxed storage provider path on the host
HRESULT __stdcall HLE_XGameSaveInitializeProviderAsync(
    const char* serviceConfigurationId,
    const char* scid,
    uint64_t user_handle,
    XAsyncBlock* async) noexcept;

HRESULT __stdcall HLE_XGameSaveInitializeProviderResult(
    XAsyncBlock* async,
    XboxGameSaveProviderHandle* provider) noexcept;

void __stdcall HLE_XGameSaveCloseProvider(XboxGameSaveProviderHandle provider) noexcept;

}