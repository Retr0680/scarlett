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

// Exported entry point for GameInput.dll!GameInputCreate
HRESULT __stdcall HLE_GameInputCreate(void** ppGameInput);

}