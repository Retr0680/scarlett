#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <atomic>
#include <cstdint>
#include <string>

namespace scarlett::xgr {

struct XboxGameSaveProviderObject {
    uint32_t              magic = 0x53475350; // 'SGSP'
    std::atomic<uint32_t> ref_count{1};
    std::u16string        save_directory_path;
    std::string           configuration_id;
    uint64_t              user_xuid = 0;
    int64_t               total_quota_bytes = 256LL * 1024LL * 1024LL;
};
using XboxGameSaveProviderHandle = XboxGameSaveProviderObject*;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProvider(
    const char* userContext,
    const char* configurationId,
    uint8_t syncOnDemand,
    XboxGameSaveProviderHandle* provider);

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderAsync(
    const char* userContext,
    const char* configurationId,
    uint8_t syncOnDemand,
    XAsyncBlock* async);

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderResult(
    XAsyncBlock* async,
    XboxGameSaveProviderHandle* provider);

void SCARLETT_MS_ABI HLE_XGameSaveCloseProvider(XboxGameSaveProviderHandle provider);

HRESULT SCARLETT_MS_ABI HLE_XGameSaveGetRemainingQuotaAsync(
    XboxGameSaveProviderHandle provider,
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveGetRemainingQuotaResult(
    XAsyncBlock* async,
    int64_t* remainingQuota) noexcept;

}
