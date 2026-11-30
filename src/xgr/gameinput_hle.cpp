#include "scarlett/xgr/gameinput_hle.hpp"
#include <SDL3/SDL.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>

#pragma comment(lib, "xinput.lib")

namespace scarlett::xgr {

namespace {

std::mutex g_gamepad_mtx;
bool g_sdl_gamepad_init_attempted = false;
bool g_sdl_gamepad_ready = false;
SDL_JoystickID g_active_gamepad_id = 0;
SDL_Gamepad* g_active_gamepad = nullptr;

bool g_has_synthetic_state = false;
GameInputGamepadState g_synthetic_state{};
GameInputRumbleParams g_last_rumble{};
std::atomic<uint64_t> g_rumble_calls{0ULL};

bool EnsureSdlGamepadInitialized() noexcept {
    if (!g_sdl_gamepad_init_attempted) {
        g_sdl_gamepad_init_attempted = true;
        if (SDL_WasInit(SDL_INIT_GAMEPAD) != 0 || SDL_InitSubSystem(SDL_INIT_GAMEPAD)) {
            g_sdl_gamepad_ready = true;
        }
    }
    return g_sdl_gamepad_ready;
}

SDL_Gamepad* AcquireActiveSdlGamepadLocked() noexcept {
    if (!EnsureSdlGamepadInitialized()) {
        return nullptr;
    }
    SDL_UpdateGamepads();

    int count = 0;
    SDL_JoystickID* ids = SDL_GetGamepads(&count);
    if (!ids || count <= 0) {
        if (ids) SDL_free(ids);
        if (g_active_gamepad) {
            SDL_CloseGamepad(g_active_gamepad);
            g_active_gamepad = nullptr;
            g_active_gamepad_id = 0;
        }
        return nullptr;
    }

    const SDL_JoystickID first_id = ids[0];
    SDL_free(ids);

    if (g_active_gamepad && g_active_gamepad_id == first_id && SDL_GamepadConnected(g_active_gamepad)) {
        return g_active_gamepad;
    }
    if (g_active_gamepad) {
        SDL_CloseGamepad(g_active_gamepad);
        g_active_gamepad = nullptr;
        g_active_gamepad_id = 0;
    }
    g_active_gamepad = SDL_OpenGamepad(first_id);
    if (g_active_gamepad) {
        g_active_gamepad_id = first_id;
        std::fprintf(stdout, "[GAMEINPUT] Attached SDL3 Gamepad '%s' (ID=%u).\n",
                     SDL_GetGamepadName(g_active_gamepad) ? SDL_GetGamepadName(g_active_gamepad) : "Controller",
                     static_cast<unsigned>(first_id));
    }
    return g_active_gamepad;
}

float NormalizeSdlAxis(int16_t val, bool invert) noexcept {
    float norm = (val < 0)
        ? (static_cast<float>(val) / 32768.0f)
        : (static_cast<float>(val) / 32767.0f);
    if (invert) norm = -norm;
    return std::clamp(norm, -1.0f, 1.0f);
}

float NormalizeSdlTrigger(int16_t val) noexcept {
    return std::clamp(static_cast<float>(val) / 32767.0f, 0.0f, 1.0f);
}

} // namespace

struct GameInputDeviceImpl {
    const IGameInputDeviceVtbl* vtbl = nullptr;
    std::atomic<ULONG>          ref_count{1};
};

struct GameInputReadingImpl {
    const IGameInputReadingVtbl* vtbl = nullptr;
    std::atomic<ULONG>           ref_count{1};
    uint64_t                     timestamp_us = 0;
    uint64_t                     seq_num      = 1;
    GameInputGamepadState        gamepad{};
    GameInputDeviceImpl*         device       = nullptr;
};

struct GameInputImpl {
    const IGameInputVtbl* vtbl = nullptr;
    std::atomic<ULONG>    ref_count{1};
    std::atomic<uint64_t> seq_counter{1};
    GameInputDeviceImpl*  default_device = nullptr;
};

// --- IGameInputDevice ---

static HRESULT SCARLETT_MS_ABI Device_QueryInterface(void* raw, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    auto* This = static_cast<GameInputDeviceImpl*>(raw);
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
static ULONG SCARLETT_MS_ABI Device_AddRef(void* raw) {
    auto* This = static_cast<GameInputDeviceImpl*>(raw);
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}
static ULONG SCARLETT_MS_ABI Device_Release(void* raw) {
    auto* This = static_cast<GameInputDeviceImpl*>(raw);
    const ULONG r = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (r == 0) delete This;
    return r;
}
static const void* SCARLETT_MS_ABI Device_GetDeviceInfo(void*) { return nullptr; }
static uint32_t    SCARLETT_MS_ABI Device_GetDeviceStatus(void*) {
    std::scoped_lock lock(g_gamepad_mtx);
    return AcquireActiveSdlGamepadLocked() ? 0x00000001U : 0x00000001U;
}
static void        SCARLETT_MS_ABI Device_GetBatteryState(void*, void* state) {
    if (state) std::memset(state, 0, 16);
}
static HRESULT     SCARLETT_MS_ABI Device_CreateForceFeedbackEffect(void*, uint32_t, const void*, void**) { return E_NOTIMPL; }
static bool        SCARLETT_MS_ABI Device_IsForceFeedbackMotorPoweredOn(void*, uint32_t) { return true; }
static void        SCARLETT_MS_ABI Device_SetForceFeedbackMotorGain(void*, uint32_t, float) {}
static HRESULT     SCARLETT_MS_ABI Device_SetHapticMotorState(void*, uint32_t, const void*) { return S_OK; }

static void SCARLETT_MS_ABI Device_SetRumbleState(void*, const GameInputRumbleParams* params) {
    GameInputRumbleParams clamped{};
    if (params) {
        clamped.low_frequency  = std::clamp(params->low_frequency, 0.0f, 1.0f);
        clamped.high_frequency = std::clamp(params->high_frequency, 0.0f, 1.0f);
        clamped.left_trigger   = std::clamp(params->left_trigger, 0.0f, 1.0f);
        clamped.right_trigger  = std::clamp(params->right_trigger, 0.0f, 1.0f);
    }

    std::scoped_lock lock(g_gamepad_mtx);
    g_last_rumble = clamped;
    g_rumble_calls.fetch_add(1, std::memory_order_relaxed);

    if (SDL_Gamepad* gp = AcquireActiveSdlGamepadLocked()) {
        const Uint16 low  = static_cast<Uint16>(clamped.low_frequency * 65535.0f);
        const Uint16 high = static_cast<Uint16>(clamped.high_frequency * 65535.0f);
        const Uint16 lt   = static_cast<Uint16>(clamped.left_trigger * 65535.0f);
        const Uint16 rt   = static_cast<Uint16>(clamped.right_trigger * 65535.0f);
        (void)SDL_RumbleGamepad(gp, low, high, 250U);
        (void)SDL_RumbleGamepadTriggers(gp, lt, rt, 250U);
    }
}

static const IGameInputDeviceVtbl kDeviceVtbl = {
    &Device_QueryInterface,
    &Device_AddRef,
    &Device_Release,
    &Device_GetDeviceInfo,
    &Device_GetDeviceStatus,
    &Device_GetBatteryState,
    &Device_CreateForceFeedbackEffect,
    &Device_IsForceFeedbackMotorPoweredOn,
    &Device_SetForceFeedbackMotorGain,
    &Device_SetHapticMotorState,
    &Device_SetRumbleState
};

// --- IGameInputReading ---

static HRESULT SCARLETT_MS_ABI Reading_QueryInterface(void* raw, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    auto* This = static_cast<GameInputReadingImpl*>(raw);
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
static ULONG SCARLETT_MS_ABI Reading_AddRef(void* raw) {
    auto* This = static_cast<GameInputReadingImpl*>(raw);
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}
static ULONG SCARLETT_MS_ABI Reading_Release(void* raw) {
    auto* This = static_cast<GameInputReadingImpl*>(raw);
    const ULONG r = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (r == 0) {
        if (This->device) {
            This->device->vtbl->Release(This->device);
            This->device = nullptr;
        }
        delete This;
    }
    return r;
}
static uint32_t SCARLETT_MS_ABI Reading_GetInputKind(void*) { return GameInputKindGamepad; }
static uint64_t SCARLETT_MS_ABI Reading_GetSequenceNumber(void* raw, uint32_t) {
    return static_cast<GameInputReadingImpl*>(raw)->seq_num;
}
static uint64_t SCARLETT_MS_ABI Reading_GetTimestamp(void* raw) {
    return static_cast<GameInputReadingImpl*>(raw)->timestamp_us;
}
static void SCARLETT_MS_ABI Reading_GetDevice(void* raw, IGameInputDevice** dev) {
    if (!dev) return;
    auto* This = static_cast<GameInputReadingImpl*>(raw);
    *dev = reinterpret_cast<IGameInputDevice*>(This->device);
    if (This->device) {
        This->device->vtbl->AddRef(This->device);
    }
}
static bool     SCARLETT_MS_ABI Reading_GetStubFalse(void*, void*) { return false; }
static uint32_t SCARLETT_MS_ABI Reading_GetStubZero(void*) { return 0; }
static uint32_t SCARLETT_MS_ABI Reading_GetStubArr(void*, uint32_t, void*) { return 0; }
static uint32_t SCARLETT_MS_ABI Reading_GetStubFlt(void*, uint32_t, float*) { return 0; }
static uint32_t SCARLETT_MS_ABI Reading_GetStubBool(void*, uint32_t, bool*) { return 0; }
static bool     SCARLETT_MS_ABI Reading_GetTouchCount(void*) { return false; }

static bool SCARLETT_MS_ABI Reading_GetGamepadState(void* raw, GameInputGamepadState* state) {
    if (!state) return false;
    *state = static_cast<GameInputReadingImpl*>(raw)->gamepad;
    return true;
}

static const IGameInputReadingVtbl kReadingVtbl = {
    &Reading_QueryInterface,
    &Reading_AddRef,
    &Reading_Release,
    &Reading_GetInputKind,
    &Reading_GetSequenceNumber,
    &Reading_GetTimestamp,
    &Reading_GetDevice,
    reinterpret_cast<bool(SCARLETT_MS_ABI *)(void*, void**)>(&Reading_GetStubFalse),
    &Reading_GetStubZero,
    &Reading_GetStubFlt,
    &Reading_GetStubZero,
    &Reading_GetStubBool,
    &Reading_GetStubZero,
    &Reading_GetStubArr,
    &Reading_GetStubZero,
    &Reading_GetStubArr,
    &Reading_GetStubFalse,
    &Reading_GetTouchCount,
    &Reading_GetStubArr,
    &Reading_GetStubFalse,
    &Reading_GetStubFalse,
    &Reading_GetStubFalse,
    &Reading_GetGamepadState
};

// --- IGameInput Root Interface ---

static HRESULT SCARLETT_MS_ABI GI_QueryInterface(void* raw, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    auto* This = static_cast<GameInputImpl*>(raw);
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
static ULONG SCARLETT_MS_ABI GI_AddRef(void* raw) {
    auto* This = static_cast<GameInputImpl*>(raw);
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}
static ULONG SCARLETT_MS_ABI GI_Release(void* raw) {
    auto* This = static_cast<GameInputImpl*>(raw);
    const ULONG r = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (r == 0) {
        if (This->default_device) {
            This->default_device->vtbl->Release(This->default_device);
            This->default_device = nullptr;
        }
        std::scoped_lock lock(g_gamepad_mtx);
        if (g_active_gamepad) {
            SDL_CloseGamepad(g_active_gamepad);
            g_active_gamepad = nullptr;
            g_active_gamepad_id = 0;
        }
        delete This;
    }
    return r;
}
static uint64_t SCARLETT_MS_ABI GI_GetCurrentTimestamp(void*) {
    LARGE_INTEGER qpc{}, freq{};
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    return static_cast<uint64_t>((qpc.QuadPart * 1'000'000ULL) / freq.QuadPart);
}

static HRESULT SCARLETT_MS_ABI GI_GetCurrentReading(
    void* raw, uint32_t /*inputKind*/, IGameInputDevice* /*device*/, IGameInputReading** reading) {
    if (!reading) return E_POINTER;
    auto* This = static_cast<GameInputImpl*>(raw);

    auto* r         = new GameInputReadingImpl();
    r->vtbl         = &kReadingVtbl;
    r->timestamp_us = GI_GetCurrentTimestamp(This);
    r->seq_num      = This->seq_counter.fetch_add(1, std::memory_order_relaxed);
    r->device       = This->default_device;
    if (r->device) {
        r->device->vtbl->AddRef(r->device);
    }

    std::scoped_lock lock(g_gamepad_mtx);
    if (SDL_Gamepad* gp = AcquireActiveSdlGamepadLocked()) {
        uint32_t out_b = 0;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_START))          out_b |= GameInputGamepadMenu;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_BACK))           out_b |= GameInputGamepadView;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_SOUTH))          out_b |= GameInputGamepadA;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_EAST))           out_b |= GameInputGamepadB;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_WEST))           out_b |= GameInputGamepadX;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_NORTH))          out_b |= GameInputGamepadY;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_UP))        out_b |= GameInputGamepadDPadUp;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_DOWN))      out_b |= GameInputGamepadDPadDown;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_LEFT))      out_b |= GameInputGamepadDPadLeft;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_DPAD_RIGHT))     out_b |= GameInputGamepadDPadRight;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))  out_b |= GameInputGamepadLeftShoulder;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER)) out_b |= GameInputGamepadRightShoulder;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_LEFT_STICK))     out_b |= GameInputGamepadLeftThumbstick;
        if (SDL_GetGamepadButton(gp, SDL_GAMEPAD_BUTTON_RIGHT_STICK))    out_b |= GameInputGamepadRightThumbstick;

        r->gamepad.buttons            = out_b;
        r->gamepad.left_trigger       = NormalizeSdlTrigger(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFT_TRIGGER));
        r->gamepad.right_trigger      = NormalizeSdlTrigger(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER));
        r->gamepad.left_thumbstick_x  = NormalizeSdlAxis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTX), false);
        r->gamepad.left_thumbstick_y  = NormalizeSdlAxis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_LEFTY), true);
        r->gamepad.right_thumbstick_x = NormalizeSdlAxis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTX), false);
        r->gamepad.right_thumbstick_y = NormalizeSdlAxis(SDL_GetGamepadAxis(gp, SDL_GAMEPAD_AXIS_RIGHTY), true);
    } else if (g_has_synthetic_state) {
        r->gamepad = g_synthetic_state;
    } else {
        // Headless/keyboard fallback when no physical SDL3 gamepad is attached
        if (GetAsyncKeyState(VK_RETURN) & 0x8000) r->gamepad.buttons |= GameInputGamepadA;
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) r->gamepad.buttons |= GameInputGamepadB;
        if (GetAsyncKeyState(VK_SPACE)  & 0x8000) r->gamepad.buttons |= GameInputGamepadX;
    }

    *reading = reinterpret_cast<IGameInputReading*>(r);
    return S_OK;
}

static const IGameInputVtbl kGameInputVtbl = {
    &GI_QueryInterface,
    &GI_AddRef,
    &GI_Release,
    &GI_GetCurrentTimestamp,
    &GI_GetCurrentReading
};

HRESULT SCARLETT_MS_ABI HLE_GameInputCreate(void** ppGameInput) {
    if (!ppGameInput) return E_POINTER;
    auto* dev = new GameInputDeviceImpl();
    dev->vtbl = &kDeviceVtbl;

    auto* gi = new GameInputImpl();
    gi->vtbl = &kGameInputVtbl;
    gi->default_device = dev;

    bool has_sdl = false;
    {
        std::scoped_lock lock(g_gamepad_mtx);
        has_sdl = (AcquireActiveSdlGamepadLocked() != nullptr);
    }

    *ppGameInput = gi;
    std::fprintf(stdout, "[GAMEINPUT] Initialized IGameInput -> SDL3 Gamepad Bridge (PhysicalConnected=%d).\n",
                 has_sdl ? 1 : 0);
    return S_OK;
}

void HLE_GameInputSetSyntheticState(const GameInputGamepadState* state) noexcept {
    std::scoped_lock lock(g_gamepad_mtx);
    if (state) {
        g_synthetic_state = *state;
        g_has_synthetic_state = true;
    } else {
        g_synthetic_state = GameInputGamepadState{};
        g_has_synthetic_state = false;
    }
}

GameInputRumbleParams HLE_GameInputGetLastRumbleState(uint64_t* out_rumble_calls) noexcept {
    std::scoped_lock lock(g_gamepad_mtx);
    if (out_rumble_calls) {
        *out_rumble_calls = g_rumble_calls.load(std::memory_order_relaxed);
    }
    return g_last_rumble;
}

bool HLE_GameInputHasPhysicalGamepad() noexcept {
    std::scoped_lock lock(g_gamepad_mtx);
    return AcquireActiveSdlGamepadLocked() != nullptr;
}

}
