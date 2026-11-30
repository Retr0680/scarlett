#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cctype>
#include <cstdio>
#include <filesystem>

namespace scarlett::xgr {

namespace {

std::string SanitizeConfigId(const char* configurationId) {
    if (!configurationId || configurationId[0] == '\0') {
        return "default";
    }
    std::string out;
    for (size_t i = 0; configurationId[i] != '\0' && out.size() < 64; ++i) {
        const unsigned char ch = static_cast<unsigned char>(configurationId[i]);
        if (std::isalnum(ch) || ch == '-' || ch == '_') {
            out.push_back(static_cast<char>(ch));
        } else {
            out.push_back('_');
        }
    }
    return out.empty() ? "default" : out;
}

} // namespace

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProvider(
    const char* userContext,
    const char* configurationId,
    uint8_t syncOnDemand,
    XboxGameSaveProviderHandle* provider) {
    if (!provider) return E_POINTER;
    XAsyncBlock async{};
    HRESULT hr = HLE_XGameSaveInitializeProviderAsync(userContext, configurationId, syncOnDemand, &async);
    if (FAILED(hr)) return hr;
    hr = HLE_XAsyncGetStatus(&async, true);
    if (FAILED(hr)) return hr;
    return HLE_XGameSaveInitializeProviderResult(&async, provider);
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveInitializeProviderAsync(
    const char* userContext,
    const char* configurationId,
    uint8_t /*syncOnDemand*/,
    XAsyncBlock* async) {

    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    const std::string scid = SanitizeConfigId(configurationId);

    fs::path save_root;
    if (xstorage::VirtualVolumeRouter::IsInitialized()) {
        const char16_t* host_save_dir = xstorage::VirtualVolumeRouter::TranslateGuestPath(u"T:\\ConnectedStorage");
        save_root = fs::path(utf::ToUtf8(host_save_dir ? host_save_dir : u"./_title_scratch/ConnectedStorage")) / scid;
    } else {
        save_root = fs::current_path() / "_title_scratch" / "ConnectedStorage" / scid;
    }

    std::error_code ec;
    fs::create_directories(save_root, ec);
    if (ec) {
        CompleteAsyncBlock(async, E_FAIL);
        return S_OK;
    }

    auto* provider = new XboxGameSaveProviderObject();
    provider->save_directory_path = utf::ToUtf16(save_root.string());
    provider->configuration_id    = scid;

    const uint64_t maybe_handle = reinterpret_cast<uintptr_t>(userContext);
    XboxUserRecord user_rec{};
    if (maybe_handle != 0 && TryGetXboxUserRecord(maybe_handle, user_rec)) {
        provider->user_xuid = user_rec.xuid;
    } else {
        provider->user_xuid = 0x0009000000000001ULL;
    }

    std::fprintf(stdout, "[XGAMESAVE] Save Provider initialized (SCID='%s', Path='%s').\n",
                 scid.c_str(), save_root.string().c_str());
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

HRESULT SCARLETT_MS_ABI HLE_XGameSaveGetRemainingQuotaAsync(
    XboxGameSaveProviderHandle provider,
    XAsyncBlock* async) noexcept {
    if (!provider || !async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    const fs::path root(utf::ToUtf8(provider->save_directory_path.c_str()));
    int64_t used_bytes = 0;

    std::error_code ec;
    if (fs::exists(root, ec)) {
        for (const auto& entry : fs::recursive_directory_iterator(root, ec)) {
            if (ec) break;
            if (entry.is_regular_file(ec)) {
                const std::string fname = entry.path().filename().string();
                if (fname != ".scarlett_container.meta" && !fname.ends_with(".tmp")) {
                    used_bytes += static_cast<int64_t>(entry.file_size(ec));
                }
            }
        }
    }

    const int64_t remaining = (provider->total_quota_bytes > used_bytes)
                            ? (provider->total_quota_bytes - used_bytes)
                            : 0LL;
    CompleteAsyncBlock(async, S_OK, &remaining, sizeof(remaining));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveGetRemainingQuotaResult(
    XAsyncBlock* async,
    int64_t* remainingQuota) noexcept {
    if (!remainingQuota) return E_POINTER;
    return HLE_XAsyncGetResult(async, nullptr, sizeof(int64_t), remainingQuota, nullptr);
}

}
