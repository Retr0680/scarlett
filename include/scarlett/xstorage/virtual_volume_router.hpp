#pragma once
#include "scarlett/win32_compat.hpp"
#include <filesystem>
#include <string>
#include <string_view>

namespace scarlett::xstorage {

class VirtualVolumeRouter {
public:
    static void Initialize(const std::filesystem::path& game_package_root);

    static const wchar_t* TranslateGuestPath(const wchar_t* guest_path) noexcept;
    static std::string TranslateGuestPathUtf8(std::string_view guest_path);

    static HANDLE SCARLETT_MS_ABI HLE_CreateFileW(
        LPCWSTR lpFileName,
        DWORD dwDesiredAccess,
        DWORD dwShareMode,
        LPSECURITY_ATTRIBUTES lpSecurityAttributes,
        DWORD dwCreationDisposition,
        DWORD dwFlagsAndAttributes,
        HANDLE hTemplateFile);

    static HANDLE SCARLETT_MS_ABI HLE_CreateFile2(
        LPCWSTR lpFileName,
        DWORD dwDesiredAccess,
        DWORD dwShareMode,
        DWORD dwCreationDisposition,
        LPCREATEFILE2_EXTENDED_PARAMETERS pCreateExParams);

    static BOOL SCARLETT_MS_ABI HLE_GetFileAttributesExW(
        LPCWSTR lpFileName,
        GET_FILEEX_INFO_LEVELS fInfoLevelId,
        LPVOID lpFileInformation);

    static DWORD SCARLETT_MS_ABI HLE_GetFileAttributesW(LPCWSTR lpFileName);

private:
    static std::wstring g_drive_root_; // Maps G: and D: to <game_package_root>
    static std::wstring t_drive_root_; // Maps T: to <game_package_root>/_title_scratch
    static std::wstring s_drive_root_; // Maps S: to <game_package_root>/_system_shared
};

}