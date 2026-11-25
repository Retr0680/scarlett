#include "scarlett/xgr/lifecycle.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

static std::atomic<uint64_t> g_NextLifecycleToken{1};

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

    std::std::memcpy(buffer, fake_pkg_id, len);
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