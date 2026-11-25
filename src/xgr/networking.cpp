#include <atomic>
#include "scarlett/xgr/networking.hpp"
#include <cstring>
#include <cstdio>

namespace scarlett::xgr {

HRESULT __stdcall HLE_XNetworkingGetLinkState(
    XboxNetworkLinkState* state) noexcept {
    
    if (!state) return E_INVALIDARG;
    
    // Always simulate a healthy, connected internet link to bypass offline blockades
    *state = XboxNetworkLinkState::Connected;
    return S_OK;
}

HRESULT __stdcall HLE_XNetworkingQuerySecurityInformationAsync(
    const uint8_t* /*security_id*/,
    XAsyncBlock* async) noexcept {
    
    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    XboxNetworkSecurityInformation fake_info{};
    std::memset(fake_info.security_id, 0xAA, 16);
    std::memset(fake_info.spi_key, 0xBB, 16);

    std::fprintf(stdout, "[XNETWORKING] Security information queried asynchronously.\n");

    CompleteAsyncBlock(async, S_OK, &fake_info, sizeof(fake_info));
    return S_OK;
}

HRESULT __stdcall HLE_XNetworkingQuerySecurityInformationResult(
    XAsyncBlock* async,
    XboxNetworkSecurityInformation* security_info) noexcept {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(XboxNetworkSecurityInformation), security_info, nullptr);
}

}