#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <filesystem>
#include <string>
#include <string_view>

namespace scarlett::xstorage {

class VirtualVolumeRouter {
public:
    static void Initialize(const std::filesystem::path& game_package_root);

    // Translates Xbox paths ("G:\startup.rpf", "\\?\G:\x64\audio.rpf", "T:\pso_cache.bin")
    // into host filesystem paths using a zero-allocation thread_local buffer.
    static const wchar_t* TranslateGuestPath(const wchar_t* guest_path) noexcept;
    static std::string TranslateGuestPathUtf8(std::string_view guest_path);

    // Win32 / KernelX File I/O HLE Shims
    static HANDLE __stdcall HLE_CreateFileW(
        LPCWSTR lpFileName,
        DWORD dwDesiredAccess,
        DWORD dwShareMode,
        LPSECURITY_ATTRIBUTES lpSecurityAttributes,
        DWORD dwCreationDisposition,
        DWORD dwFlagsAndAttributes,
        HANDLE hTemplateFile);

    static HANDLE __stdcall HLE_CreateFile2(
        LPCWSTR lpFileName,
        DWORD dwDesiredAccess,
        DWORD dwShareMode,
        DWORD dwCreationDisposition,
        LPCREATEFILE2_EXTENDED_PARAMETERS pCreateExParams);

    static BOOL __stdcall HLE_GetFileAttributesExW(
        LPCWSTR lpFileName,
        GET_FILEEX_INFO_LEVELS fInfoLevelId,
        LPVOID lpFileInformation);

    static DWORD __stdcall HLE_GetFileAttributesW(LPCWSTR lpFileName);

private:
    static std::wstring g_drive_root_;   // Maps G:\ and D:\ -> <game_package_root>\
    static std::wstring t_drive_root_;   // Maps T:\         -> <game_package_root>\_title_scratch\
    static std::wstring s_drive_root_;   // Maps S:\         -> <game_package_root>\_system_shared\
};

}