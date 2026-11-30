#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <xinput.h>
#include <cstdint>
#include <atomic>

namespace scarlett::xgr {

enum GameInputKind : uint32_t {
    GameInputKindUnknown    = 0x00000000,
    GameInputKindController = 0x00000002,
    GameInputKindKeyboard   = 0x00000004,
    GameInputKindMouse      = 0x00000008,
    GameInputKindGamepad    = 0x00040000
};

enum GameInputGamepadButtons : uint32_t {
    GameInputGamepadNone            = 0x00000000,
    GameInputGamepadMenu            = 0x00000001,
    GameInputGamepadView            = 0x00000002,
    GameInputGamepadA               = 0x00000004,
    GameInputGamepadB               = 0x00000008,
    GameInputGamepadX               = 0x00000010,
    GameInputGamepadY               = 0x00000020,
    GameInputGamepadDPadUp          = 0x00000040,
    GameInputGamepadDPadDown        = 0x00000080,
    GameInputGamepadDPadLeft        = 0x00000100,
    GameInputGamepadDPadRight       = 0x00000200,
    GameInputGamepadLeftShoulder    = 0x00000400,
    GameInputGamepadRightShoulder   = 0x00000800,
    GameInputGamepadLeftThumbstick  = 0x00001000,
    GameInputGamepadRightThumbstick = 0x00002000
};

// Exact 28-byte ABI layout of GameInputGamepadState
struct GameInputGamepadState {
    uint32_t buttons;          // +0x00: GameInputGamepadButtons bitmask
    float    left_trigger;     // +0x04: [0.0 .. 1.0]
    float    right_trigger;    // +0x08: [0.0 .. 1.0]
    float    left_thumbstick_x;// +0x0C: [-1.0 .. 1.0]
    float    left_thumbstick_y;// +0x10: [-1.0 .. 1.0]
    float    right_thumbstick_x;// +0x14: [-1.0 .. 1.0]
    float    right_thumbstick_y;// +0x18: [-1.0 .. 1.0]
};
static_assert(sizeof(GameInputGamepadState) == 28, "GameInputGamepadState ABI size must be 28 bytes");

// Exact 16-byte ABI layout of GameInputRumbleParams (4 motors including Xbox Impulse Triggers)
struct GameInputRumbleParams {
    float low_frequency;  // +0x00
    float high_frequency; // +0x04
    float left_trigger;   // +0x08
    float right_trigger;  // +0x0C
};
static_assert(sizeof(GameInputRumbleParams) == 16, "GameInputRumbleParams ABI size must be 16 bytes");

// COM-compatible GDK GameInput interfaces (ms_abi vtables)
struct IGameInputDeviceVtbl {
    HRESULT  (SCARLETT_MS_ABI *QueryInterface)(void* This, REFIID riid, void** ppvObj);
    ULONG    (SCARLETT_MS_ABI *AddRef)(void* This);
    ULONG    (SCARLETT_MS_ABI *Release)(void* This);
    const void* (SCARLETT_MS_ABI *GetDeviceInfo)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetDeviceStatus)(void* This);
    void     (SCARLETT_MS_ABI *GetBatteryState)(void* This, void* state);
    HRESULT  (SCARLETT_MS_ABI *CreateForceFeedbackEffect)(void* This, uint32_t motorIndex, const void* params, void** effect);
    bool     (SCARLETT_MS_ABI *IsForceFeedbackMotorPoweredOn)(void* This, uint32_t motorIndex);
    void     (SCARLETT_MS_ABI *SetForceFeedbackMotorGain)(void* This, uint32_t motorIndex, float masterGain);
    HRESULT  (SCARLETT_MS_ABI *SetHapticMotorState)(void* This, uint32_t motorIndex, const void* params);
    void     (SCARLETT_MS_ABI *SetRumbleState)(void* This, const GameInputRumbleParams* params);
};

struct IGameInputDevice {
    const IGameInputDeviceVtbl* vtbl;
};

struct IGameInputReadingVtbl {
    HRESULT  (SCARLETT_MS_ABI *QueryInterface)(void* This, REFIID riid, void** ppvObj);
    ULONG    (SCARLETT_MS_ABI *AddRef)(void* This);
    ULONG    (SCARLETT_MS_ABI *Release)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetInputKind)(void* This);
    uint64_t (SCARLETT_MS_ABI *GetSequenceNumber)(void* This, uint32_t inputKind);
    uint64_t (SCARLETT_MS_ABI *GetTimestamp)(void* This);
    void     (SCARLETT_MS_ABI *GetDevice)(void* This, IGameInputDevice** device);
    bool     (SCARLETT_MS_ABI *GetRawReport)(void* This, void** report);
    uint32_t (SCARLETT_MS_ABI *GetControllerAxisCount)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetControllerAxisState)(void* This, uint32_t count, float* state);
    uint32_t (SCARLETT_MS_ABI *GetControllerButtonCount)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetControllerButtonState)(void* This, uint32_t count, bool* state);
    uint32_t (SCARLETT_MS_ABI *GetControllerSwitchCount)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetControllerSwitchState)(void* This, uint32_t count, void* state);
    uint32_t (SCARLETT_MS_ABI *GetKeyCount)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetKeyState)(void* This, uint32_t count, void* state);
    bool     (SCARLETT_MS_ABI *GetMouseState)(void* This, void* state);
    bool     (SCARLETT_MS_ABI *GetTouchCount)(void* This);
    uint32_t (SCARLETT_MS_ABI *GetTouchState)(void* This, uint32_t count, void* state);
    bool     (SCARLETT_MS_ABI *GetMotionState)(void* This, void* state);
    bool     (SCARLETT_MS_ABI *GetArcadeStickState)(void* This, void* state);
    bool     (SCARLETT_MS_ABI *GetFlightStickState)(void* This, void* state);
    bool     (SCARLETT_MS_ABI *GetGamepadState)(void* This, GameInputGamepadState* state);
};

struct IGameInputReading {
    const IGameInputReadingVtbl* vtbl;
};

struct IGameInputVtbl {
    HRESULT  (SCARLETT_MS_ABI *QueryInterface)(void* This, REFIID riid, void** ppvObj);
    ULONG    (SCARLETT_MS_ABI *AddRef)(void* This);
    ULONG    (SCARLETT_MS_ABI *Release)(void* This);
    uint64_t (SCARLETT_MS_ABI *GetCurrentTimestamp)(void* This);
    HRESULT  (SCARLETT_MS_ABI *GetCurrentReading)(
        void* This, uint32_t inputKind, IGameInputDevice* device, IGameInputReading** reading);
};

struct IGameInput {
    const IGameInputVtbl* vtbl;
};

// Exported entry point for GameInput.dll!GameInputCreate
HRESULT SCARLETT_MS_ABI HLE_GameInputCreate(void** ppGameInput);

// Host/test telemetry & deterministic headless state injection
void HLE_GameInputSetSyntheticState(const GameInputGamepadState* state) noexcept;
GameInputRumbleParams HLE_GameInputGetLastRumbleState(uint64_t* out_rumble_calls = nullptr) noexcept;
bool HLE_GameInputHasPhysicalGamepad() noexcept;

}