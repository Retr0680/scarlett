#include "scarlett/xgr/gameinput_hle.hpp"
#include <cmath>
#include <cstdio>

#pragma comment(lib, "xinput.lib")

namespace scarlett::xgr {

struct GameInputReadingImpl;
struct GameInputImpl;

struct IGameInputReadingVtbl {
    HRESULT  (__stdcall *QueryInterface)(GameInputReadingImpl* This, REFIID riid, void** ppvObj);
    ULONG    (__stdcall *AddRef)(GameInputReadingImpl* This);
    ULONG    (__stdcall *Release)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetInputKind)(GameInputReadingImpl* This);
    uint64_t (__stdcall *GetSequenceNumber)(GameInputReadingImpl* This, uint32_t inputKind);
    uint64_t (__stdcall *GetTimestamp)(GameInputReadingImpl* This);
    void     (__stdcall *GetDevice)(GameInputReadingImpl* This, void** device);
    bool     (__stdcall *GetRawReport)(GameInputReadingImpl* This, void** report);
    uint32_t (__stdcall *GetControllerAxisCount)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetControllerAxisState)(GameInputReadingImpl* This, uint32_t count, float* state);
    uint32_t (__stdcall *GetControllerButtonCount)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetControllerButtonState)(GameInputReadingImpl* This, uint32_t count, bool* state);
    uint32_t (__stdcall *GetControllerSwitchCount)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetControllerSwitchState)(GameInputReadingImpl* This, uint32_t count, void* state);
    uint32_t (__stdcall *GetKeyCount)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetKeyState)(GameInputReadingImpl* This, uint32_t count, void* state);
    bool     (__stdcall *GetMouseState)(GameInputReadingImpl* This, void* state);
    bool     (__stdcall *GetTouchCount)(GameInputReadingImpl* This);
    uint32_t (__stdcall *GetTouchState)(GameInputReadingImpl* This, uint32_t count, void* state);
    bool     (__stdcall *GetMotionState)(GameInputReadingImpl* This, void* state);
    bool     (__stdcall *GetArcadeStickState)(GameInputReadingImpl* This, void* state);
    bool     (__stdcall *GetFlightStickState)(GameInputReadingImpl* This, void* state);
    bool     (__stdcall *GetGamepadState)(GameInputReadingImpl* This, GameInputGamepadState* state);
};

struct GameInputReadingImpl {
    const IGameInputReadingVtbl* vtbl = nullptr;
    std::atomic<ULONG>           ref_count{1};
    uint64_t                     timestamp_us = 0;
    uint64_t                     seq_num      = 1;
    GameInputGamepadState        gamepad{};
};

static HRESULT __stdcall Reading_QueryInterface(GameInputReadingImpl* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
static ULONG __stdcall Reading_AddRef(GameInputReadingImpl* This) {
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}
static ULONG __stdcall Reading_Release(GameInputReadingImpl* This) {
    const ULONG r = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (r == 0) delete This;
    return r;
}
static uint32_t __stdcall Reading_GetInputKind(GameInputReadingImpl*) { return GameInputKindGamepad; }
static uint64_t __stdcall Reading_GetSequenceNumber(GameInputReadingImpl* This, uint32_t) { return This->seq_num; }
static uint64_t __stdcall Reading_GetTimestamp(GameInputReadingImpl* This) { return This->timestamp_us; }
static void     __stdcall Reading_GetDevice(GameInputReadingImpl*, void** dev) { if (dev) *dev = reinterpret_cast<void*>(0x1001ULL); }
static bool     __stdcall Reading_GetStubFalse(GameInputReadingImpl*, void*) { return false; }
static uint32_t __stdcall Reading_GetStubZero(GameInputReadingImpl*) { return 0; }
static uint32_t __stdcall Reading_GetStubArr(GameInputReadingImpl*, uint32_t, void*) { return 0; }
static uint32_t __stdcall Reading_GetStubFlt(GameInputReadingImpl*, uint32_t, float*) { return 0; }
static uint32_t __stdcall Reading_GetStubBool(GameInputReadingImpl*, uint32_t, bool*) { return 0; }
static bool     __stdcall Reading_GetTouchCount(GameInputReadingImpl*) { return false; }

static bool __stdcall Reading_GetGamepadState(GameInputReadingImpl* This, GameInputGamepadState* state) {
    if (!state) return false;
    *state = This->gamepad;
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
    reinterpret_cast<bool(__stdcall*)(GameInputReadingImpl*, void**)>(&Reading_GetStubFalse),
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

struct IGameInputVtbl {
    HRESULT  (__stdcall *QueryInterface)(GameInputImpl* This, REFIID riid, void** ppvObj);
    ULONG    (__stdcall *AddRef)(GameInputImpl* This);
    ULONG    (__stdcall *Release)(GameInputImpl* This);
    uint64_t (__stdcall *GetCurrentTimestamp)(GameInputImpl* This);
    HRESULT  (__stdcall *GetCurrentReading)(
        GameInputImpl* This, uint32_t inputKind, void* device, GameInputReadingImpl** reading);
};

struct GameInputImpl {
    const IGameInputVtbl* vtbl = nullptr;
    std::atomic<ULONG>    ref_count{1};
    std::atomic<uint64_t> seq_counter{1};
};

static HRESULT __stdcall GI_QueryInterface(GameInputImpl* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = This;
    This->ref_count.fetch_add(1, std::memory_order_relaxed);
    return S_OK;
}
static ULONG __stdcall GI_AddRef(GameInputImpl* This) {
    return This->ref_count.fetch_add(1, std::memory_order_relaxed) + 1;
}
static ULONG __stdcall GI_Release(GameInputImpl* This) {
    const ULONG r = This->ref_count.fetch_sub(1, std::memory_order_acq_rel) - 1;
    if (r == 0) delete This;
    return r;
}
static uint64_t __stdcall GI_GetCurrentTimestamp(GameInputImpl*) {
    LARGE_INTEGER qpc{}, freq{};
    QueryPerformanceCounter(&qpc);
    QueryPerformanceFrequency(&freq);
    return static_cast<uint64_t>((qpc.QuadPart * 1'000'000ULL) / freq.QuadPart);
}

static HRESULT __stdcall GI_GetCurrentReading(
    GameInputImpl* This, uint32_t /*inputKind*/, void* /*device*/, GameInputReadingImpl** reading) {
    if (!reading) return E_POINTER;

    auto* r         = new GameInputReadingImpl();
    r->vtbl         = &kReadingVtbl;
    r->timestamp_us = GI_GetCurrentTimestamp(This);
    r->seq_num      = This->seq_counter.fetch_add(1, std::memory_order_relaxed);

    // Poll Host XInput Controller 0 (with Keyboard fallback for Enter -> Gamepad A)
    XINPUT_STATE xs{};
    if (XInputGetState(0, &xs) == ERROR_SUCCESS) {
        const WORD b = xs.Gamepad.wButtons;
        uint32_t out_b = 0;
        if (b & XINPUT_GAMEPAD_START)          out_b |= GameInputGamepadMenu;
        if (b & XINPUT_GAMEPAD_BACK)           out_b |= GameInputGamepadView;
        if (b & XINPUT_GAMEPAD_A)              out_b |= GameInputGamepadA;
        if (b & XINPUT_GAMEPAD_B)              out_b |= GameInputGamepadB;
        if (b & XINPUT_GAMEPAD_X)              out_b |= GameInputGamepadX;
        if (b & XINPUT_GAMEPAD_Y)              out_b |= GameInputGamepadY;
        if (b & XINPUT_GAMEPAD_DPAD_UP)        out_b |= GameInputGamepadDPadUp;
        if (b & XINPUT_GAMEPAD_DPAD_DOWN)      out_b |= GameInputGamepadDPadDown;
        if (b & XINPUT_GAMEPAD_DPAD_LEFT)      out_b |= GameInputGamepadDPadLeft;
        if (b & XINPUT_GAMEPAD_DPAD_RIGHT)     out_b |= GameInputGamepadDPadRight;
        if (b & XINPUT_GAMEPAD_LEFT_SHOULDER)  out_b |= GameInputGamepadLeftShoulder;
        if (b & XINPUT_GAMEPAD_RIGHT_SHOULDER) out_b |= GameInputGamepadRightShoulder;
        if (b & XINPUT_GAMEPAD_LEFT_THUMB)     out_b |= GameInputGamepadLeftThumbstick;
        if (b & XINPUT_GAMEPAD_RIGHT_THUMB)    out_b |= GameInputGamepadRightThumbstick;

        r->gamepad.buttons            = out_b;
        r->gamepad.left_trigger       = xs.Gamepad.bLeftTrigger  / 255.0f;
        r->gamepad.right_trigger      = xs.Gamepad.bRightTrigger / 255.0f;
        r->gamepad.left_thumbstick_x  = xs.Gamepad.sThumbLX / 32768.0f;
        r->gamepad.left_thumbstick_y  = xs.Gamepad.sThumbLY / 32768.0f;
        r->gamepad.right_thumbstick_x = xs.Gamepad.sThumbRX / 32768.0f;
        r->gamepad.right_thumbstick_y = xs.Gamepad.sThumbRY / 32768.0f;
    } else {
        // Keyboard fallback so user can navigate menus without a physical gamepad plugged in
        if (GetAsyncKeyState(VK_RETURN) & 0x8000) r->gamepad.buttons |= GameInputGamepadA;
        if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) r->gamepad.buttons |= GameInputGamepadB;
        if (GetAsyncKeyState(VK_SPACE)  & 0x8000) r->gamepad.buttons |= GameInputGamepadX;
    }

    *reading = r;
    return S_OK;
}

static const IGameInputVtbl kGameInputVtbl = {
    &GI_QueryInterface,
    &GI_AddRef,
    &GI_Release,
    &GI_GetCurrentTimestamp,
    &GI_GetCurrentReading
};

HRESULT __stdcall HLE_GameInputCreate(void** ppGameInput) {
    if (!ppGameInput) return E_POINTER;
    auto* gi = new GameInputImpl();
    gi->vtbl = &kGameInputVtbl;
    *ppGameInput = gi;
    std::fprintf(stdout, "[GAMEINPUT] Initialized Clean-Room IGameInput -> XInput1_4 / Keyboard Bridge.\n");
    return S_OK;
}

}