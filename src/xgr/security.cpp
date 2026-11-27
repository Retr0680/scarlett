#include "scarlett/xgr/security.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseAsync(XAsyncBlock* async) noexcept {
    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    // Initialize a valid, retail console license structure
    XboxGameLicense fake_license{};
    static constexpr char kSkuId[]   = "0010-RETAIL-PROD";
    static constexpr char kStoreId[] = "9NZSRET2026XBOX";

    std::memcpy(fake_license.sku_id, kSkuId, sizeof(kSkuId));
    fake_license.is_trial             = false;
    fake_license.trial_time_remaining = 0;
    fake_license.is_active            = true;
    std::memcpy(fake_license.store_id, kStoreId, sizeof(kStoreId));

    std::fprintf(stdout, "[XSTORE] QueryGameLicenseAsync called. Entitling retail play session.\n");

    // Push the asynchronous result through our task queue system
    CompleteAsyncBlock(async, S_OK, &fake_license, sizeof(fake_license));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseResult(XAsyncBlock* async, XboxGameLicense* license) noexcept {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(XboxGameLicense), license, nullptr);
}

}