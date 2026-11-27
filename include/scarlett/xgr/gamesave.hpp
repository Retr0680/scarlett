#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <string>

namespace scarlett::xgr {

struct XboxGameSaveProviderObject {
    uint32_t              magic = 0x53475350; // 'SGSP'
    std::atomic<uint32_t> ref_count{1};
    std::u16string        save_directory_path;
};
using XboxGameSaveProviderHandle = XboxGameSaveProviderObject*;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderAsync(
    const char* userContext,
    const char* configurationId,
    uint8_t syncOnDemand,
    XAsyncBlock* async);

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderResult(
    XAsyncBlock* async,
    XboxGameSaveProviderHandle* provider);

void SCARLETT_MS_ABI HLE_XGameSaveCloseProvider(XboxGameSaveProviderHandle provider);

}