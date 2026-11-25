#include "scarlett/xgr/xtaskqueue.hpp"
#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>

namespace scarlett::xgr {

enum class XboxNetworkLinkState : uint32_t {
    Unknown      = 0,
    Disconnected = 1,
    Connected    = 2
};

struct XboxNetworkSecurityInformation {
    uint8_t security_id[16];   // Console Secure Association ID
    uint8_t spi_key[16];       // Security Association SPI key
};

// Spoofing network connectivity structures and capabilities
HRESULT __stdcall HLE_XNetworkingGetLinkState(
    XboxNetworkLinkState* state) noexcept;

HRESULT __stdcall HLE_XNetworkingQuerySecurityInformationAsync(
    const uint8_t* security_id,
    XAsyncBlock* async) noexcept;

HRESULT __stdcall HLE_XNetworkingQuerySecurityInformationResult(
    XAsyncBlock* async,
    XboxNetworkSecurityInformation* security_info) noexcept;

}