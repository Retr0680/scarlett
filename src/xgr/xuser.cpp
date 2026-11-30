#include "scarlett/xgr/xuser.hpp"
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

namespace scarlett::xgr {

namespace {

struct UserRegistry {
    std::mutex mtx;
    uint64_t next_handle = 0x0000000100000001ULL;
    uint64_t next_xuid   = 0x0009000000000001ULL;
    uint32_t next_local  = 1U;
    std::unordered_map<uint64_t, XboxUserRecord> users;
};

UserRegistry& GetUserRegistry() {
    static UserRegistry reg;
    return reg;
}

XboxUserRecord MakeSyntheticLegacyUser() {
    XboxUserRecord rec{};
    rec.handle    = 1ULL;
    rec.xuid      = 0x0009000000000001ULL;
    rec.local_id  = 1U;
    rec.gamertag  = "ScarlettPlayer1";
    rec.state     = XUserState::SignedIn;
    rec.ref_count = 1U;
    rec.is_guest  = false;
    return rec;
}

} // namespace

bool TryGetXboxUserRecord(uint64_t userHandle, XboxUserRecord& out) noexcept {
    if (userHandle == 0ULL) return false;
    auto& reg = GetUserRegistry();
    std::scoped_lock lock(reg.mtx);
    if (auto it = reg.users.find(userHandle); it != reg.users.end()) {
        out = it->second;
        return true;
    }
    // Preserve compatibility with callers passing legacy synthetic handle 1 without XUserAddAsync
    if (userHandle == 1ULL) {
        out = MakeSyntheticLegacyUser();
        return true;
    }
    return false;
}

HRESULT SCARLETT_MS_ABI HLE_XUserAddAsync(uint32_t options, XAsyncBlock* async) {
    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    const bool is_guest = (options & 0x2U) != 0U;
    uint64_t new_handle = 0ULL;
    uint64_t new_xuid   = 0ULL;
    std::string tag;

    {
        auto& reg = GetUserRegistry();
        std::scoped_lock lock(reg.mtx);
        new_handle = reg.next_handle++;
        new_xuid   = reg.next_xuid++;
        const uint32_t local_id = reg.next_local++;
        tag = is_guest
            ? ("ScarlettGuest" + std::to_string(local_id))
            : ("ScarlettPlayer" + std::to_string(local_id));

        reg.users.emplace(new_handle, XboxUserRecord{
            .handle    = new_handle,
            .xuid      = new_xuid,
            .local_id  = local_id,
            .gamertag  = tag,
            .state     = XUserState::SignedIn,
            .ref_count = 1U,
            .is_guest  = is_guest
        });
    }

    std::fprintf(stdout, "[XUSER] Added user '%s' (Handle=0x%016llX, XUID=0x%016llX, Guest=%d).\n",
                 tag.c_str(),
                 static_cast<unsigned long long>(new_handle),
                 static_cast<unsigned long long>(new_xuid),
                 is_guest ? 1 : 0);

    CompleteAsyncBlock(async, S_OK, &new_handle, sizeof(new_handle));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserAddResult(XAsyncBlock* async, uint64_t* newUserHandle) {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(uint64_t), newUserHandle, nullptr);
}

void SCARLETT_MS_ABI HLE_XUserCloseHandle(uint64_t userHandle) noexcept {
    if (userHandle == 0ULL || userHandle == 1ULL) return;
    auto& reg = GetUserRegistry();
    std::scoped_lock lock(reg.mtx);
    if (auto it = reg.users.find(userHandle); it != reg.users.end()) {
        if (it->second.ref_count <= 1U) {
            reg.users.erase(it);
        } else {
            --it->second.ref_count;
        }
    }
}

HRESULT SCARLETT_MS_ABI HLE_XUserDuplicateHandle(uint64_t userHandle, uint64_t* duplicatedHandle) noexcept {
    if (!duplicatedHandle) return E_POINTER;
    if (userHandle == 0ULL) return E_HANDLE;

    auto& reg = GetUserRegistry();
    std::scoped_lock lock(reg.mtx);
    if (auto it = reg.users.find(userHandle); it != reg.users.end()) {
        ++it->second.ref_count;
        *duplicatedHandle = userHandle;
        return S_OK;
    }
    if (userHandle == 1ULL) {
        *duplicatedHandle = 1ULL;
        return S_OK;
    }
    return E_HANDLE;
}

HRESULT SCARLETT_MS_ABI HLE_XUserGetId(uint64_t userHandle, uint64_t* userId) noexcept {
    if (!userId) return E_POINTER;
    XboxUserRecord rec{};
    if (!TryGetXboxUserRecord(userHandle, rec)) {
        return E_HANDLE;
    }
    *userId = rec.xuid;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserGetState(uint64_t userHandle, XUserState* state) noexcept {
    if (!state) return E_POINTER;
    XboxUserRecord rec{};
    if (!TryGetXboxUserRecord(userHandle, rec)) {
        return E_HANDLE;
    }
    *state = rec.state;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserGetGamertag(
    uint64_t userHandle,
    XUserGamertagComponent component,
    size_t gamertagSize,
    char* gamertag,
    size_t* gamertagUsed) noexcept {
    XboxUserRecord rec{};
    if (!TryGetXboxUserRecord(userHandle, rec)) {
        return E_HANDLE;
    }

    std::string formatted = rec.gamertag;
    if (component == XUserGamertagComponent::ModernSuffix) {
        formatted = "0001";
    } else if (component == XUserGamertagComponent::UniqueModern) {
        formatted = rec.gamertag + "#0001";
    }

    const size_t required = formatted.size() + 1;
    if (gamertagUsed) *gamertagUsed = required;
    if (!gamertag) {
        return (gamertagSize == 0) ? S_OK : E_POINTER;
    }
    if (gamertagSize < required) {
        return E_NOT_SUFFICIENT_BUFFER;
    }
    std::memcpy(gamertag, formatted.c_str(), required);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XUserCheckPrivilege(
    uint64_t userHandle,
    uint32_t /*options*/,
    uint32_t /*privilege*/,
    bool* hasPrivilege,
    uint32_t* reason) noexcept {
    if (!hasPrivilege) return E_POINTER;
    XboxUserRecord rec{};
    if (!TryGetXboxUserRecord(userHandle, rec)) {
        return E_HANDLE;
    }
    *hasPrivilege = (rec.state == XUserState::SignedIn);
    if (reason) *reason = 0U;
    return S_OK;
}

} // namespace scarlett::xgr
