#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cstdio>

namespace scarlett::xstorage {

std::u16string VirtualVolumeRouter::g_drive_root_;
std::u16string VirtualVolumeRouter::t_drive_root_;
std::u16string VirtualVolumeRouter::s_drive_root_;

void VirtualVolumeRouter::Initialize(const std::filesystem::path& game_package_root) {
    const auto abs_root = std::filesystem::absolute(game_package_root);
    const auto t_path   = abs_root / "_title_scratch";
    const auto s_path   = abs_root / "_system_shared";

    std::filesystem::create_directories(t_path);
    std::filesystem::create_directories(s_path);

    g_drive_root_ = utf::ToUtf16(abs_root.string());
    if (!g_drive_root_.ends_with(u'/')) g_drive_root_ += u'/';

    t_drive_root_ = utf::ToUtf16(t_path.string()) + u'/';
    s_drive_root_ = utf::ToUtf16(s_path.string()) + u'/';

    std::fprintf(stdout,
        "[VFS] Mounted Virtual Volumes (Strict 2-Byte UTF-16 Guest ABI):\n"
        "      G:\\ & D:\\ -> %s\n"
        "      T:\\       -> %s\n",
        utf::ToUtf8(g_drive_root_.c_str()).c_str(),
        utf::ToUtf8(t_drive_root_.c_str()).c_str());
}

bool VirtualVolumeRouter::IsInitialized() noexcept {
    return !g_drive_root_.empty() && !t_drive_root_.empty();
}

const char16_t* VirtualVolumeRouter::TranslateGuestPath(const char16_t* guest_path) noexcept {
    if (!guest_path) return nullptr;

    thread_local char16_t tls_rewritten_path[1024];

    const char16_t* p = guest_path;
    if ((p[0] == u'\\' && (p[1] == u'\\' || p[1] == u'?') && p[2] == u'?' && p[3] == u'\\')) {
        p += 4;
    }

    if (p[0] != u'\0' && p[1] == u':' && (p[2] == u'\\' || p[2] == u'/' || p[2] == u'\0')) {
        char16_t drive = p[0];
        if (drive >= u'a' && drive <= u'z') drive = static_cast<char16_t>(drive - u'a' + u'A');
        const char16_t* subpath = (p[2] == u'\0') ? (p + 2) : (p + 3);

        const std::u16string* target_root = nullptr;
        if (drive == u'G' || drive == u'D') {
            target_root = &g_drive_root_;
        } else if (drive == u'T') {
            target_root = &t_drive_root_;
        } else if (drive == u'S') {
            target_root = &s_drive_root_;
        }

        if (target_root && !target_root->empty()) {
            size_t out_idx = 0;
            for (char16_t c : *target_root) {
                if (out_idx + 1 < std::size(tls_rewritten_path)) {
                    tls_rewritten_path[out_idx++] = (c == u'\\') ? u'/' : c;
                }
            }
            for (size_t i = 0; subpath[i] != u'\0' && (out_idx + 1 < std::size(tls_rewritten_path)); ++i) {
                tls_rewritten_path[out_idx++] = (subpath[i] == u'\\') ? u'/' : subpath[i];
            }
            tls_rewritten_path[out_idx] = u'\0';
            return tls_rewritten_path;
        }
    }

    return guest_path;
}

std::string VirtualVolumeRouter::TranslateGuestPathUtf8(std::string_view guest_path) {
    if (guest_path.empty()) return {};

    std::string_view p = guest_path;
    if (p.size() >= 4 && p[0] == '\\' && (p[1] == '\\' || p[1] == '?') && p[2] == '?' && p[3] == '\\') {
        p.remove_prefix(4);
    }

    if (p.size() >= 2 && p[1] == ':' && (p.size() == 2 || p[2] == '\\' || p[2] == '/')) {
        char drive = p[0];
        if (drive >= 'a' && drive <= 'z') drive = static_cast<char>(drive - 'a' + 'A');
        const std::string_view subpath = (p.size() == 2) ? std::string_view{} : p.substr(3);

        const std::u16string* target_root = nullptr;
        if (drive == 'G' || drive == 'D') {
            target_root = &g_drive_root_;
        } else if (drive == 'T') {
            target_root = &t_drive_root_;
        } else if (drive == 'S') {
            target_root = &s_drive_root_;
        }

        if (target_root && !target_root->empty()) {
            std::string out = utf::ToUtf8(target_root->c_str());
            for (char& c : out) {
                if (c == '\\') c = '/';
            }
            out.reserve(out.size() + subpath.size());
            for (char c : subpath) {
                out.push_back((c == '\\') ? '/' : c);
            }
            return out;
        }
    }

    std::string normalized(guest_path);
    for (char& c : normalized) {
        if (c == '\\') c = '/';
    }
    return normalized;
}

HANDLE SCARLETT_MS_ABI VirtualVolumeRouter::HLE_CreateFileW(
    LPCWSTR lpFileName,
    DWORD dwDesiredAccess,
    DWORD dwShareMode,
    LPSECURITY_ATTRIBUTES lpSecurityAttributes,
    DWORD dwCreationDisposition,
    DWORD dwFlagsAndAttributes,
    HANDLE hTemplateFile) {
    const char16_t* host_path = TranslateGuestPath(lpFileName);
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
    const char16_t* host_path = TranslateGuestPath(lpFileName);
    return ::CreateFile2(
        host_path, dwDesiredAccess, dwShareMode, dwCreationDisposition, pCreateExParams);
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesExW(
    LPCWSTR lpFileName,
    GET_FILEEX_INFO_LEVELS fInfoLevelId,
    LPVOID lpFileInformation) {
    const char16_t* host_path = TranslateGuestPath(lpFileName);
    return ::GetFileAttributesExW(host_path, fInfoLevelId, lpFileInformation);
}

DWORD SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesW(LPCWSTR lpFileName) {
    const char16_t* host_path = TranslateGuestPath(lpFileName);
    return ::GetFileAttributesW(host_path);
}

}