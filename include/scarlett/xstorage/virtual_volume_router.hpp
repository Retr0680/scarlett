#pragma once
#include "scarlett/win32_compat.hpp"
#include <filesystem>
#include <string>
#include <string_view>

namespace scarlett::xstorage {

class VirtualVolumeRouter {
public:
    static void Initialize(const std::filesystem::path& game_package_root);
    static void Initialize(
        const std::filesystem::path& package_root,
        const std::filesystem::path& content_root,
        const std::filesystem::path& title_storage_root = {},
        const std::filesystem::path& scratch_root = {});
    [[nodiscard]] static bool IsInitialized() noexcept;

    static const char16_t* TranslateGuestPath(const char16_t* guest_path) noexcept;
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

    static BOOL SCARLETT_MS_ABI HLE_ReadFile(
        HANDLE hFile,
        LPVOID lpBuffer,
        DWORD nNumberOfBytesToRead,
        LPDWORD lpNumberOfBytesRead,
        OVERLAPPED* lpOverlapped);

    static BOOL SCARLETT_MS_ABI HLE_WriteFile(
        HANDLE hFile,
        LPCVOID lpBuffer,
        DWORD nNumberOfBytesToWrite,
        LPDWORD lpNumberOfBytesWritten,
        OVERLAPPED* lpOverlapped);

    static BOOL SCARLETT_MS_ABI HLE_GetFileSizeEx(
        HANDLE hFile,
        LARGE_INTEGER* lpFileSize);

    static BOOL SCARLETT_MS_ABI HLE_SetFilePointerEx(
        HANDLE hFile,
        LARGE_INTEGER liDistanceToMove,
        LARGE_INTEGER* lpNewFilePointer,
        DWORD dwMoveMethod);

    static HANDLE SCARLETT_MS_ABI HLE_FindFirstFileW(
        LPCWSTR lpFileName,
        WIN32_FIND_DATAW* lpFindFileData);

    static BOOL SCARLETT_MS_ABI HLE_FindNextFileW(
        HANDLE hFindFile,
        WIN32_FIND_DATAW* lpFindFileData);

    static BOOL SCARLETT_MS_ABI HLE_FindClose(HANDLE hFindFile);

    static BOOL SCARLETT_MS_ABI HLE_GetFileAttributesExW(
        LPCWSTR lpFileName,
        GET_FILEEX_INFO_LEVELS fInfoLevelId,
        LPVOID lpFileInformation);

    static DWORD SCARLETT_MS_ABI HLE_GetFileAttributesW(LPCWSTR lpFileName);

private:
    static std::u16string g_drive_root_; // Maps G: to <package_root>
    static std::u16string d_drive_root_; // Maps D: to <content_root> (defaults to <package_root>)
    static std::u16string t_drive_root_; // Maps T: to <title_storage_root> (<package_root>/_title_scratch)
    static std::u16string s_drive_root_; // Maps S: to <scratch_root> (<package_root>/_system_shared)
};

}