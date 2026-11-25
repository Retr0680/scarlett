#include "scarlett/kernelx/registry_spoof.hpp"
#include <cwchar>
#include <cstring>

namespace scarlett::kernelx {

// Internal dummy handle value for our spoofed GameCore key
static constexpr HKEY kFakeGameCoreHkey = reinterpret_cast<HKEY>(static_cast<uintptr_t>(0xDEADBEEF00000001ULL));

LSTATUS __stdcall HLE_RegOpenKeyExW(
    HKEY hKey,
    LPCWSTR lpSubKey,
    DWORD ulOptions,
    REGSAM samDesired,
    PHKEY phkResult) noexcept {

    if (lpSubKey && std::wcsstr(lpSubKey, L"Software\\Microsoft\\GameCore") != nullptr) {
        if (phkResult) {
            *phkResult = kFakeGameCoreHkey;
            return ERROR_SUCCESS;
        }
    }

    // Fall back to actual OS registry querying if it's not a GameCore query
    return ::RegOpenKeyExW(hKey, lpSubKey, ulOptions, samDesired, phkResult);
}

LSTATUS __stdcall HLE_RegQueryValueExW(
    HKEY hKey,
    LPCWSTR lpValueName,
    LPDWORD lpReserved,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) noexcept {

    if (hKey == kFakeGameCoreHkey && lpValueName) {
        if (std::wcscmp(lpValueName, L"ConsoleOSVersionMajor") == 0) {
            if (lpType) *lpType = REG_DWORD;
            if (lpData && lpcbData && *lpcbData >= sizeof(DWORD)) {
                *reinterpret_cast<DWORD*>(lpData) = 10; // Xbox Series X OS matches Win10/Win11 base
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
            if (lpcbData) {
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
        } else if (std::wcscmp(lpValueName, L"ConsoleHardwareRevision") == 0) {
            if (lpType) *lpType = REG_DWORD;
            if (lpData && lpcbData && *lpcbData >= sizeof(DWORD)) {
                // Anaconda / Xbox Series X Hardware Revision Tag
                *reinterpret_cast<DWORD*>(lpData) = 0x00000007; 
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
            if (lpcbData) {
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
        }
    }

    // Pass-through to original Win32 registry query
    return ::RegQueryValueExW(hKey, lpValueName, lpReserved, lpType, lpData, lpcbData);
}

}