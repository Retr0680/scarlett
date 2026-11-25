#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <atomic>

namespace scarlett::xgr {

struct XboxGameSessionObject {
    uint32_t              magic = 0x53455353; // 'SESS'
    std::atomic<uint32_t> ref_count{1};
    char                  session_template_name[64];
    char                  session_name[64];
    uint64_t              session_id;
};
using XboxGameSessionHandle = XboxGameSessionObject*;

// Spoofing Game Core Session Management
HRESULT __stdcall HLE_XGameSessionCreate(
    const char* templateName,
    const char* sessionName,
    XboxGameSessionHandle* session) noexcept;

void __stdcall HLE_XGameSessionCloseHandle(
    XboxGameSessionHandle session) noexcept;

HRESULT __stdcall HLE_XGameSessionGetId(
    XboxGameSessionHandle session,
    uint64_t* sessionId) noexcept;

}