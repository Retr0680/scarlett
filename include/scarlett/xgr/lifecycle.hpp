#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <atomic>

namespace scarlett::xgr {

enum class XPackageStatus : uint32_t {
    Unknown   = 0,
    Installing= 1,
    Completed = 2
};

struct XPackageDetails {
    char     package_id[128]; // Unique package hash identifier
    bool     is_dlc;          // Is DLC Package flag
    uint64_t size_bytes;      // Physical package footprint
};

struct XGameRuntimeOptions {
    XTaskQueueHandle defaultTaskQueue;
};

using XGameLifecycleCallback = void(__stdcall*)(void* context);

// GDK Runtime initialization and teardown (xgameruntime.dll)
HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitialize() noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitializeWithOptions(
    const XGameRuntimeOptions* options) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeUninitialize() noexcept;

[[nodiscard]] bool IsXGameRuntimeInitialized() noexcept;

// Registers and tracks Game Core PLM transitions
HRESULT __stdcall HLE_XPackageGetStatus(
    const char* package_id,
    XPackageStatus* status) noexcept;

HRESULT __stdcall HLE_XPackageGetCurrentProcessPackageIdentifier(
    size_t buffer_size,
    char* buffer,
    size_t* buffer_used) noexcept;

HRESULT __stdcall HLE_XGameLifecycleRegisterCallbacks(
    XTaskQueueHandle queue,
    void* context,
    XGameLifecycleCallback suspending_callback,
    XGameLifecycleCallback resuming_callback,
    uint64_t* registration_token) noexcept;

void __stdcall HLE_XGameLifecycleUnregisterCallbacks(
    uint64_t registration_token) noexcept;

}