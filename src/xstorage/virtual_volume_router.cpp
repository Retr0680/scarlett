#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace scarlett::xstorage {

namespace {

struct FindEntry {
    std::string name;
    bool        is_dir = false;
    uint64_t    size   = 0;
};

struct FindState {
    std::vector<FindEntry> entries;
    size_t                 cursor = 0;
};

std::mutex g_find_mtx;
std::unordered_map<HANDLE, std::unique_ptr<FindState>> g_find_handles;

bool WildcardMatchCaseInsensitive(std::string_view pattern, std::string_view text) noexcept {
    size_t p = 0, t = 0;
    size_t star_p = std::string_view::npos;
    size_t star_t = 0;

    while (t < text.size()) {
        if (p < pattern.size() &&
            (pattern[p] == '?' ||
             std::tolower(static_cast<unsigned char>(pattern[p])) ==
                 std::tolower(static_cast<unsigned char>(text[t])))) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star_p = p++;
            star_t = t;
        } else if (star_p != std::string_view::npos) {
            p = star_p + 1;
            t = ++star_t;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

void FillFindData(const FindEntry& src, WIN32_FIND_DATAW* dst) noexcept {
    std::memset(dst, 0, sizeof(WIN32_FIND_DATAW));
    dst->dwFileAttributes = src.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
    dst->nFileSizeHigh    = static_cast<DWORD>(src.size >> 32);
    dst->nFileSizeLow     = static_cast<DWORD>(src.size & 0xFFFFFFFFULL);
    const std::u16string wname = utf::ToUtf16(src.name);
    const size_t copy_len = std::min<size_t>(wname.size(), MAX_PATH - 1);
    for (size_t i = 0; i < copy_len; ++i) {
        dst->cFileName[i] = wname[i];
    }
    dst->cFileName[copy_len] = u'\0';
}

} // namespace

std::u16string VirtualVolumeRouter::g_drive_root_;
std::u16string VirtualVolumeRouter::d_drive_root_;
std::u16string VirtualVolumeRouter::t_drive_root_;
std::u16string VirtualVolumeRouter::s_drive_root_;

void VirtualVolumeRouter::Initialize(const std::filesystem::path& game_package_root) {
    const auto abs_root = std::filesystem::absolute(game_package_root);
    Initialize(abs_root, abs_root, abs_root / "_title_scratch", abs_root / "_system_shared");
}

void VirtualVolumeRouter::Initialize(
    const std::filesystem::path& package_root,
    const std::filesystem::path& content_root,
    const std::filesystem::path& title_storage_root,
    const std::filesystem::path& scratch_root) {
    const auto abs_pkg  = std::filesystem::absolute(package_root);
    const auto abs_data = content_root.empty() ? abs_pkg : std::filesystem::absolute(content_root);
    const auto t_path   = title_storage_root.empty() ? (abs_pkg / "_title_scratch") : std::filesystem::absolute(title_storage_root);
    const auto s_path   = scratch_root.empty() ? (abs_pkg / "_system_shared") : std::filesystem::absolute(scratch_root);

    std::filesystem::create_directories(abs_pkg);
    std::filesystem::create_directories(abs_data);
    std::filesystem::create_directories(t_path);
    std::filesystem::create_directories(s_path);

    auto norm_dir = [](const std::filesystem::path& p) {
        std::u16string u = utf::ToUtf16(p.string());
        for (char16_t& c : u) {
            if (c == u'\\') c = u'/';
        }
        if (!u.ends_with(u'/')) u += u'/';
        return u;
    };

    g_drive_root_ = norm_dir(abs_pkg);
    d_drive_root_ = norm_dir(abs_data);
    t_drive_root_ = norm_dir(t_path);
    s_drive_root_ = norm_dir(s_path);

    std::fprintf(stdout,
        "[VFS] Mounted Virtual Volumes (Strict 2-Byte UTF-16 Guest ABI):\n"
        "      G:\\ -> %s\n"
        "      D:\\ -> %s\n"
        "      T:\\ -> %s\n"
        "      S:\\ -> %s\n",
        utf::ToUtf8(g_drive_root_.c_str()).c_str(),
        utf::ToUtf8(d_drive_root_.c_str()).c_str(),
        utf::ToUtf8(t_drive_root_.c_str()).c_str(),
        utf::ToUtf8(s_drive_root_.c_str()).c_str());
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
        if (drive == u'G') {
            target_root = &g_drive_root_;
        } else if (drive == u'D') {
            target_root = d_drive_root_.empty() ? &g_drive_root_ : &d_drive_root_;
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
        if (drive == 'G') {
            target_root = &g_drive_root_;
        } else if (drive == 'D') {
            target_root = d_drive_root_.empty() ? &g_drive_root_ : &d_drive_root_;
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

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_ReadFile(
    HANDLE hFile,
    LPVOID lpBuffer,
    DWORD nNumberOfBytesToRead,
    LPDWORD lpNumberOfBytesRead,
    OVERLAPPED* lpOverlapped) {
    return ::ReadFile(hFile, lpBuffer, nNumberOfBytesToRead, lpNumberOfBytesRead, lpOverlapped);
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_WriteFile(
    HANDLE hFile,
    LPCVOID lpBuffer,
    DWORD nNumberOfBytesToWrite,
    LPDWORD lpNumberOfBytesWritten,
    OVERLAPPED* lpOverlapped) {
    return ::WriteFile(hFile, lpBuffer, nNumberOfBytesToWrite, lpNumberOfBytesWritten, lpOverlapped);
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileSizeEx(
    HANDLE hFile,
    LARGE_INTEGER* lpFileSize) {
    if (!lpFileSize || !hFile || hFile == INVALID_HANDLE_VALUE) return FALSE;
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    if (fd < 0) return FALSE;
    struct stat st{};
    if (::fstat(fd, &st) != 0) return FALSE;
    lpFileSize->QuadPart = static_cast<int64_t>(st.st_size);
    return TRUE;
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_SetFilePointerEx(
    HANDLE hFile,
    LARGE_INTEGER liDistanceToMove,
    LARGE_INTEGER* lpNewFilePointer,
    DWORD dwMoveMethod) {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) return FALSE;
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    if (fd < 0) return FALSE;
    int whence = SEEK_SET;
    if (dwMoveMethod == FILE_CURRENT) whence = SEEK_CUR;
    else if (dwMoveMethod == FILE_END) whence = SEEK_END;
    else if (dwMoveMethod != FILE_BEGIN) return FALSE;

    const off_t pos = ::lseek(fd, static_cast<off_t>(liDistanceToMove.QuadPart), whence);
    if (pos == static_cast<off_t>(-1)) return FALSE;
    if (lpNewFilePointer) {
        lpNewFilePointer->QuadPart = static_cast<int64_t>(pos);
    }
    return TRUE;
}

HANDLE SCARLETT_MS_ABI VirtualVolumeRouter::HLE_FindFirstFileW(
    LPCWSTR lpFileName,
    WIN32_FIND_DATAW* lpFindFileData) {
    if (!lpFileName || !lpFindFileData) return INVALID_HANDLE_VALUE;
    const std::string host_pattern = TranslateGuestPathUtf8(utf::ToUtf8(lpFileName));
    if (host_pattern.empty()) return INVALID_HANDLE_VALUE;

    const std::filesystem::path p(host_pattern);
    const std::filesystem::path dir_path = p.has_parent_path() ? p.parent_path() : std::filesystem::path(".");
    std::string pattern = p.filename().string();
    if (pattern.empty() || pattern == "*.*") pattern = "*";

    std::error_code ec;
    if (!std::filesystem::exists(dir_path, ec) || !std::filesystem::is_directory(dir_path, ec)) {
        return INVALID_HANDLE_VALUE;
    }

    auto state = std::make_unique<FindState>();
    for (const auto& entry : std::filesystem::directory_iterator(dir_path, ec)) {
        if (ec) break;
        const std::string fname = entry.path().filename().string();
        if (!WildcardMatchCaseInsensitive(pattern, fname)) continue;

        FindEntry fe{};
        fe.name   = fname;
        fe.is_dir = entry.is_directory(ec);
        if (!fe.is_dir) {
            const uintmax_t fsz = entry.file_size(ec);
            fe.size = ec ? 0ULL : static_cast<uint64_t>(fsz);
        }
        state->entries.push_back(std::move(fe));
    }

    if (state->entries.empty()) return INVALID_HANDLE_VALUE;
    std::sort(state->entries.begin(), state->entries.end(), [](const FindEntry& a, const FindEntry& b) {
        return a.name < b.name;
    });

    FillFindData(state->entries[0], lpFindFileData);
    state->cursor = 1;

    HANDLE handle = state.get();
    std::scoped_lock lock(g_find_mtx);
    g_find_handles.emplace(handle, std::move(state));
    return handle;
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_FindNextFileW(
    HANDLE hFindFile,
    WIN32_FIND_DATAW* lpFindFileData) {
    if (!hFindFile || hFindFile == INVALID_HANDLE_VALUE || !lpFindFileData) return FALSE;
    std::scoped_lock lock(g_find_mtx);
    auto it = g_find_handles.find(hFindFile);
    if (it == g_find_handles.end()) return FALSE;
    auto& st = *it->second;
    if (st.cursor >= st.entries.size()) return FALSE;
    FillFindData(st.entries[st.cursor++], lpFindFileData);
    return TRUE;
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_FindClose(HANDLE hFindFile) {
    if (!hFindFile || hFindFile == INVALID_HANDLE_VALUE) return FALSE;
    std::scoped_lock lock(g_find_mtx);
    return g_find_handles.erase(hFindFile) > 0 ? TRUE : FALSE;
}

BOOL SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesExW(
    LPCWSTR lpFileName,
    GET_FILEEX_INFO_LEVELS fInfoLevelId,
    LPVOID lpFileInformation) {
    const char16_t* host_path = TranslateGuestPath(lpFileName);
    if (!::GetFileAttributesExW(host_path, fInfoLevelId, lpFileInformation)) {
        return FALSE;
    }
    if (lpFileInformation) {
        struct stat st{};
        if (::stat(utf::ToUtf8(host_path).c_str(), &st) == 0 && !S_ISDIR(st.st_mode)) {
            auto* info = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(lpFileInformation);
            const uint64_t fsz = static_cast<uint64_t>(st.st_size);
            info->nFileSizeHigh = static_cast<DWORD>(fsz >> 32);
            info->nFileSizeLow  = static_cast<DWORD>(fsz & 0xFFFFFFFFULL);
        }
    }
    return TRUE;
}

DWORD SCARLETT_MS_ABI VirtualVolumeRouter::HLE_GetFileAttributesW(LPCWSTR lpFileName) {
    const char16_t* host_path = TranslateGuestPath(lpFileName);
    return ::GetFileAttributesW(host_path);
}

}
