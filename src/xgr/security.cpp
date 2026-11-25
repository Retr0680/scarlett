#include "scarlett/xgr/security.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

HRESULT __stdcall HLE_XStoreQueryGameLicenseAsync(XAsyncBlock* async) noexcept {
    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    // Initialize a valid, retail console license structure
    XboxGameLicense fake_license{};
    std::strncpy(fake_license.sku_id, "0010-RETAIL-PROD", 16);
    fake_license.is_trial             = false;
    fake_license.trial_time_remaining = 0;
    fake_license.is_active            = true;
    std::strncpy(fake_license.store_id, "9NZSRET2026XBOX", 16);

    std::fprintf(stdout, "[XSTORE] QueryGameLicenseAsync called. Entitling retail play session.\n");

    // Push the asynchronous result through our task queue system
    CompleteAsyncBlock(async, S_OK, &fake_license, sizeof(fake_license));
    return S_OK;
}

HRESULT __stdcall HLE_XStoreQueryGameLicenseResult(XAsyncBlock* async, XboxGameLicense* license) noexcept {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(XboxGameLicense), license, nullptr);
}

}