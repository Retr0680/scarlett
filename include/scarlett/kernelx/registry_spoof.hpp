#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace scarlett::kernelx {

// Intercepts Game Core registry requests and injects synthetic Xbox environment parameters
LSTATUS __stdcall HLE_RegOpenKeyExW(
    HKEY hKey,
    LPCWSTR lpSubKey,
    DWORD ulOptions,
    REGSAM samDesired,
    PHKEY phkResult) noexcept;

LSTATUS __stdcall HLE_RegQueryValueExW(
    HKEY hKey,
    LPCWSTR lpValueName,
    LPDWORD lpReserved,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) noexcept;

LSTATUS __stdcall HLE_RegOpenKeyW(
    HKEY hKey,
    LPCWSTR lpSubKey,
    PHKEY phkResult) noexcept;

LSTATUS __stdcall HLE_RegCloseKey(HKEY hKey) noexcept;

}