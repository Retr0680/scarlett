#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cwchar>
#include <cstdio>

namespace scarlett::xgr {

HRESULT __stdcall HLE_XGameSaveInitializeProviderAsync(
    const char* /*serviceConfigurationId*/,
    const char* /*scid*/,
    uint64_t /*user_handle*/,
    XAsyncBlock* async) noexcept {

    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    auto* obj = new XboxGameSaveProviderObject();
    
    // Mount the save path dynamically inside the sandboxed T:\ scratch drive
    const wchar_t* translated_t = xstorage::VirtualVolumeRouter::TranslateGuestPath(L"T:\\saves\\");
    std::wcscpy(obj->save_directory_path, translated_t);
    CreateDirectoryW(obj->save_directory_path, nullptr);

    std::fprintf(stdout, "[XGAMESAVE] Save Provider initialized asynchronously.\n");

    CompleteAsyncBlock(async, S_OK, &obj, sizeof(obj));
    return S_OK;
}

HRESULT __stdcall HLE_XGameSaveInitializeProviderResult(
    XAsyncBlock* async,
    XboxGameSaveProviderHandle* provider) noexcept {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(XboxGameSaveProviderHandle), provider, nullptr);
}

void __stdcall HLE_XGameSaveCloseProvider(XboxGameSaveProviderHandle provider) noexcept {
    if (!provider) return;
    if (provider->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete provider;
    }
}

}