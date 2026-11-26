#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cstdio>

namespace scarlett::xgr {

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderAsync(
    const char* /*userContext*/,
    const char* /*configurationId*/,
    uint8_t /*syncOnDemand*/,
    XAsyncBlock* async) {

    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    auto* provider = new XboxGameSaveProviderObject();
    const char16_t* host_save_dir = xstorage::VirtualVolumeRouter::TranslateGuestPath(u"T:\\ConnectedStorage");
    provider->save_directory_path = host_save_dir ? host_save_dir : u"./ConnectedStorage";

    CreateDirectoryW(provider->save_directory_path.c_str(), nullptr);

    std::fprintf(stdout, "[XGAMESAVE] Save Provider initialized asynchronously.\n");
    CompleteAsyncBlock(async, S_OK, &provider, sizeof(XboxGameSaveProviderHandle));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderResult(
    XAsyncBlock* async,
    XboxGameSaveProviderHandle* provider) {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(XboxGameSaveProviderHandle), provider, nullptr);
}

void SCARLETT_MS_ABI HLE_XGameSaveCloseProvider(XboxGameSaveProviderHandle provider) {
    if (!provider) return;
    if (provider->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete provider;
    }
}

}