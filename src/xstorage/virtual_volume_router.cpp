#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cstdio>
#include <cwctype>

namespace scarlett::xstorage {

std::wstring VirtualVolumeRouter::g_drive_root_;
std::wstring VirtualVolumeRouter::t_drive_root_;
std::wstring VirtualVolumeRouter::s_drive_root_;

void VirtualVolumeRouter::Initialize(const std::filesystem::path& game_package_root) {
    const auto abs_root = std::filesystem::absolute(game_package_root);
    const auto t_path   = abs_root / "_title_scratch";
    const auto s_path   = abs_root / "_system_shared";

    std::filesystem::create_directories(t_path);
    std::filesystem::create_directories(s_path);

    g_drive_root_ = abs_root.wstring();
    if (!g_drive_root_.ends_with(L'/')) g_drive_root_ += L'/';

    t_drive_root_ = t_path.wstring() + L'/';
    s_drive_root_ = s_path.wstring() + L'/';

    std::fprintf(stdout,
        "[VFS] Mounted Virtual Volumes:\n"
        "      G:\\ & D:\\ -> %ls\n"
        "      T:\\       -> %ls\n",
        g_drive_root_.c_str(), t_drive_root_.c_str());
}

const wchar_t* VirtualVolumeRouter::TranslateGuestPath(const wchar_t* guest_path) noexcept {
    if (!guest_path) return nullptr;

    thread_local wchar_t tls_rewritten_path[1024];

    const wchar_t* p = guest_path;
    if ((p[0] == L'\\' && (p[1] == L'\\' || p[1] == L'?') && p[2] == L'?' && p[3] == L'\\')) {
        p += 4;
    }

    if (p[0] != L'\0' && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) {
        const wchar_t drive    = static_cast<wchar_t>(std::towupper(static_cast<wint_t>(p[0])));
        const wchar_t* subpath = p + 3;

        const std::wstring* target_root = nullptr;
        if (drive == L'G' || drive == L'D') {
            target_root = &g_drive_root_;
        } else if (drive == L'T') {
            target_root = &t_drive_root_;
        } else if (drive == L'S') {
            target_root = &s_drive_root_;
        }

        if (target_root && !target_root->empty()) {
            std::swprintf(tls_rewritten_path, std::size(tls_rewritten_path),
                          L"%ls%ls", target_root->c_str(), subpath);
            // Normalize Windows backslashes to POSIX forward slashes on Linux
            for (wchar_t* c = tls_rewritten_path; *c != L'\0'; ++c) {
                if (*c == L'\\') *c = L'/';
            }
            return tls_rewritten_path;
        }
    }

    return guest_path;
}

HANDLE SCARLETT_MS_ABI VirtualVolumeRouter::HLE_CreateFileW(
    LPCWSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile) {
    const wchar_t* host_path = TranslateGuestPath(lpFileName);
    return ::CreateFileW(
        host_path, dwDesiredAccess, dwShareMode, lpSecurityAttributes,
        dwCreationDisposition, dwFlagsAndAttributes, hTemplateFile);
}

HANDLE SCARLETT_MS_ABI VirtualVolumeRouter::HLE_CreateFile2(
    LPCWSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    DWORD dwCreationDisposition,
    LPCREATEFILE2_EXTENDED_PARAMETERS pCreateExParams) {
    const wchar_t* host_path = TranslateGuestPath(lpFileName);
    return ::CreateFile2(
        host_path, dwDesiredAccess, dwShareMode, dwCreationDisposition, pCreateExParams);
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesExW(
    LPCWSTR lpFileName,
    GET_FILEEX_INFO_LEVELS fInfoLevelId,
    LPVOID lpFileInformation) {
    const wchar_t* host_path = TranslateGuestPath(lpFileName);
    return ::GetFileAttributesExW(host_path, fInfoLevelId, lpFileInformation);
}

DWORD SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesW(LPCWSTR lpFileName) {
    const wchar_t* host_path = TranslateGuestPath(lpFileName);
    return ::GetFileAttributesW(host_path);
}

}