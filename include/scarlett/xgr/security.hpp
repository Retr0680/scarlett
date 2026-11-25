#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>

namespace scarlett::xgr {

// Exact GDK Entitlement structure matching console ABI
struct XboxGameLicense {
    char      sku_id[17];            // SKU Identification String
    bool      is_trial;              // Trial Flag
    uint32_t  trial_time_remaining;  // Remaining time in seconds
    bool      is_active;             // Entitlement active state
    char      store_id[17];          // Store identifier string
};
static_assert(sizeof(XboxGameLicense) == 40, "XboxGameLicense ABI structure alignment mismatch");

// Spoofs store query responses to simulate a fully purchased retail title
HRESULT __stdcall HLE_XStoreQueryGameLicenseAsync(XAsyncBlock* async) noexcept;
HRESULT __stdcall HLE_XStoreQueryGameLicenseResult(XAsyncBlock* async, XboxGameLicense* license) noexcept;

}