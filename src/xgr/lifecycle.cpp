#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

static std::atomic<uint64_t>         g_NextLifecycleToken{1};
static std::atomic<uint32_t>         g_XgrInitRefCount{0};
static std::atomic<XTaskQueueHandle> g_XgrDefaultTaskQueue{nullptr};

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitializeWithOptions(
    const XGameRuntimeOptions* options) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeInitializeWithOptions");
    if (options != nullptr) {
        // Basic canonical user-space sanity check before dereferencing options
        const uintptr_t raw = reinterpret_cast<uintptr_t>(options);
        if (raw < 0x10000ULL || (raw & 0xFFFF000000000000ULL) != 0ULL) {
            return E_INVALIDARG;
        }
        g_XgrDefaultTaskQueue.store(options->defaultTaskQueue, std::memory_order_release);
    }
    const uint32_t refs = g_XgrInitRefCount.fetch_add(1U, std::memory_order_acq_rel) + 1U;
    std::fprintf(stdout,
                 "[XGR_LIFECYCLE] XGameRuntimeInitializeWithOptions(Options=%p, Queue=%p, Refs=%u) -> S_OK.\n",
                 static_cast<const void*>(options),
                 static_cast<void*>(g_XgrDefaultTaskQueue.load(std::memory_order_acquire)),
                 refs);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitialize() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeInitialize");
    return HLE_XGameRuntimeInitializeWithOptions(nullptr);
}

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeUninitialize() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeUninitialize");
    uint32_t cur = g_XgrInitRefCount.load(std::memory_order_acquire);
    while (cur > 0U && !g_XgrInitRefCount.compare_exchange_weak(cur, cur - 1U, std::memory_order_acq_rel)) {
    }
    if (cur <= 1U) {
        g_XgrDefaultTaskQueue.store(nullptr, std::memory_order_release);
    }
    std::fprintf(stdout,
                 "[XGR_LIFECYCLE] XGameRuntimeUninitialize(RemainingRefs=%u) -> S_OK.\n",
                 cur > 0U ? (cur - 1U) : 0U);
    return S_OK;
}

bool IsXGameRuntimeInitialized() noexcept {
    return g_XgrInitRefCount.load(std::memory_order_acquire) > 0U;
}

HRESULT __stdcall HLE_XPackageGetStatus(
    const char* package_id,
    XPackageStatus* status) noexcept {
    
    if (!status) return E_INVALIDARG;
    
    // Always report a completed installation state for requested packages on the host
    *status = XPackageStatus::Completed;
    std::fprintf(stdout, "[XPACKAGE] GetStatus for package '%s' -> Completed.\n", package_id ? package_id : "Main");
    return S_OK;
}

HRESULT __stdcall HLE_XPackageGetCurrentProcessPackageIdentifier(
    size_t buffer_size,
    char* buffer,
    size_t* buffer_used) noexcept {
    
    const char* fake_pkg_id = "PKG-RETAIL-SCARLETT-MAIN-001";
    const size_t len = std::strlen(fake_pkg_id) + 1;

    if (buffer_used) {
        *buffer_used = len;
    }

    if (!buffer) {
        return S_OK;
    }

    if (buffer_size < len) {
        return E_NOT_SUFFICIENT_BUFFER;
    }

    std::memcpy(buffer, fake_pkg_id, len);
    return S_OK;
}

HRESULT __stdcall HLE_XGameLifecycleRegisterCallbacks(
    XTaskQueueHandle /*queue*/,
    void* /*context*/,
    XGameLifecycleCallback /*suspending_callback*/,
    XGameLifecycleCallback /*resuming_callback*/,
    uint64_t* registration_token) noexcept {
    
    if (!registration_token) return E_INVALIDARG;

    // Output a valid unique callback registration handle
    *registration_token = g_NextLifecycleToken.fetch_add(1, std::memory_order_relaxed);
    
    std::fprintf(stdout, "[XGR_LIFECYCLE] Game Lifecycle Suspend/Resume callbacks registered successfully.\n");
    return S_OK;
}

void __stdcall HLE_XGameLifecycleUnregisterCallbacks(
    uint64_t registration_token) noexcept {
    std::fprintf(stdout, "[XGR_LIFECYCLE] Unregistered lifecycle callback token: %llu.\n", 
                 static_cast<unsigned long long>(registration_token));
}

}