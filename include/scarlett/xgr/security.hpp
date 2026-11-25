#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>

namespace scarlett::xgr {

#pragma pack(push, 1)
struct XboxGameLicense {
    char     sku_id[17];           // +0x00 (17 bytes)
    bool     is_trial;             // +0x11 (1 byte)
    bool     is_active;            // +0x12 (1 byte)
    char     store_id[17];         // +0x13 (17 bytes -> reaches 36 bytes)
    uint32_t trial_time_remaining; // +0x24 (4 bytes  -> reaches 40 bytes)
};
#pragma pack(pop)
static_assert(sizeof(XboxGameLicense) == 40, "XboxGameLicense ABI structure alignment mismatch");

HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseAsync(XAsyncBlock* async) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XStoreQueryGameLicenseResult(XAsyncBlock* async, XboxGameLicense* license) noexcept;

}