#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdint>
#include <string>

namespace scarlett::xgr {

enum class XUserState : uint32_t {
    SignedIn   = 0,
    SigningOut = 1,
    SignedOut  = 2
};

enum class XUserGamertagComponent : uint32_t {
    Classic      = 0,
    Modern       = 1,
    ModernSuffix = 2,
    UniqueModern = 3
};

struct XboxUserRecord {
    uint64_t    handle    = 0;
    uint64_t    xuid      = 0;
    uint32_t    local_id  = 0;
    std::string gamertag;
    XUserState  state     = XUserState::SignedIn;
    uint32_t    ref_count = 1;
    bool        is_guest  = false;
};

[[nodiscard]] bool TryGetXboxUserRecord(uint64_t userHandle, XboxUserRecord& out) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XUserAddAsync(uint32_t options, XAsyncBlock* async);
HRESULT SCARLETT_MS_ABI HLE_XUserAddResult(XAsyncBlock* async, uint64_t* newUserHandle);
void    SCARLETT_MS_ABI HLE_XUserCloseHandle(uint64_t userHandle) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XUserDuplicateHandle(uint64_t userHandle, uint64_t* duplicatedHandle) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XUserGetId(uint64_t userHandle, uint64_t* userId) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XUserGetState(uint64_t userHandle, XUserState* state) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XUserGetGamertag(
    uint64_t userHandle,
    XUserGamertagComponent component,
    size_t gamertagSize,
    char* gamertag,
    size_t* gamertagUsed) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XUserCheckPrivilege(
    uint64_t userHandle,
    uint32_t options,
    uint32_t privilege,
    bool* hasPrivilege,
    uint32_t* reason) noexcept;

} // namespace scarlett::xgr
