#include "scarlett/kernelx/registry_spoof.hpp"

namespace scarlett::kernelx {

static const HKEY kFakeGameCoreHkey = reinterpret_cast<HKEY>(static_cast<uintptr_t>(0xDEADBEEF00000001ULL));

LSTATUS SCARLETT_MS_ABI HLE_RegOpenKeyExW(
    HKEY /*hKey*/,
    LPCWSTR lpSubKey,
    DWORD /*ulOptions*/,
    REGSAM /*samDesired*/,
    PHKEY phkResult) noexcept {

    if (lpSubKey && utf::FindSubstr16(lpSubKey, u"Software\\Microsoft\\GameCore") != nullptr) {
        if (phkResult) {
            *phkResult = kFakeGameCoreHkey;
            return ERROR_SUCCESS;
        }
    }

    return ERROR_FILE_NOT_FOUND;
}

LSTATUS SCARLETT_MS_ABI HLE_RegQueryValueExW(
    HKEY hKey,
    LPCWSTR lpValueName,
    LPDWORD /*lpReserved*/,
    LPDWORD lpType,
    LPBYTE lpData,
    LPDWORD lpcbData) noexcept {

    if (hKey == kFakeGameCoreHkey && lpValueName) {
        if (utf::Cmp16(lpValueName, u"ConsoleOSVersionMajor") == 0) {
            if (lpType) *lpType = REG_DWORD;
            if (lpData && lpcbData && *lpcbData >= sizeof(DWORD)) {
                *reinterpret_cast<DWORD*>(lpData) = 10;
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
            if (lpcbData) {
                *lpcbData = sizeof(DWORD);
                return ERROR_SUCCESS;
            }
        } else if (utf::Cmp16(lpValueName, u"ConsoleHardwareRevision") == 0) {
            if (lpType) *lpType = REG_DWORD;
            if (lpData && lpcbData && *lpcbData >= sizeof(DWORD)) {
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

    return ERROR_FILE_NOT_FOUND;
}

LSTATUS SCARLETT_MS_ABI HLE_RegOpenKeyW(
    HKEY hKey,
    LPCWSTR lpSubKey,
    PHKEY phkResult) noexcept {
    return HLE_RegOpenKeyExW(hKey, lpSubKey, 0U, 0x20019U, phkResult);
}

LSTATUS SCARLETT_MS_ABI HLE_RegCloseKey(HKEY /*hKey*/) noexcept {
    return ERROR_SUCCESS;
}

}