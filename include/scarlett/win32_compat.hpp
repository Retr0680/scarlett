#pragma once

#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <string>
#include <string_view>
#include <filesystem>

#if defined(__linux__)
    #include <unistd.h>
    #include <sys/syscall.h>
    #include <sys/mman.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <sched.h>
#endif

// -----------------------------------------------------------------------------
// 1. Calling Convention & ABI Macros for Linux x86-64 (Clang / GCC)
// -----------------------------------------------------------------------------
#if defined(_MSC_VER)
    #define SCARLETT_MS_ABI __stdcall
#elif defined(__x86_64__) || defined(_M_AMD64)
    #define SCARLETT_MS_ABI __attribute__((ms_abi))
    #ifndef __stdcall
        #define __stdcall __attribute__((ms_abi))
    #endif
    #ifndef __fastcall
        #define __fastcall __attribute__((ms_abi))
    #endif
    #ifndef __cdecl
        #define __cdecl
    #endif
    #ifndef CALLBACK
        #define CALLBACK __attribute__((ms_abi))
    #endif
    #ifndef STDMETHODCALLTYPE
        #define STDMETHODCALLTYPE __attribute__((ms_abi))
    #endif
    #ifndef WINAPI
        #define WINAPI __attribute__((ms_abi))
    #endif
#else
    #define SCARLETT_MS_ABI
#endif

// -----------------------------------------------------------------------------
// 2. Fundamental Win32 / NT Primitive Types (Strict 2-Byte UTF-16 XWCHAR)
// -----------------------------------------------------------------------------
using BYTE      = uint8_t;
using WORD      = uint16_t;
using SHORT     = int16_t;
using DWORD     = uint32_t;
using ULONG     = uint32_t;
using LONG      = int32_t;
using UINT      = uint32_t;
using UINT8     = uint8_t;
using UINT16    = uint16_t;
using UINT32    = uint32_t;
using UINT64    = uint64_t;
using ULONGLONG = uint64_t;
using LONGLONG  = int64_t;
using BOOL      = int32_t;
using BOOLEAN   = uint8_t;
using HANDLE    = void*;
using HMODULE   = void*;
using HINSTANCE = void*;
using HWND      = void*;
using HCURSOR   = void*;
using HICON     = void*;
using HBRUSH    = void*;
using HMENU     = void*;
using HKEY      = void*;
using PHKEY     = HKEY*;
using HRESULT   = int32_t;
using NTSTATUS  = int32_t;
using LSTATUS   = int32_t;
using REGSAM    = uint32_t;

using SIZE_T    = size_t;
using ULONG_PTR = uintptr_t;
using DWORD_PTR = uintptr_t;
using LONG_PTR  = intptr_t;
using DWORD64   = uint64_t;
using ULONG64   = uint64_t;
using LONG64    = int64_t;
using WPARAM    = uintptr_t;
using LPARAM    = intptr_t;
using LRESULT   = intptr_t;

using LPBYTE    = uint8_t*;
using LPDWORD   = uint32_t*;
using LPVOID    = void*;
using LPCVOID   = const void*;
using LPCSTR    = const char*;
using LPSTR     = char*;

// CRITICAL ABI GUARANTEE: Xbox Series X|S PE64 binaries strictly use 2-byte UTF-16!
using XWCHAR    = char16_t;
using WCHAR     = char16_t;
using LPCWSTR   = const char16_t*;
using LPWSTR    = char16_t*;
static_assert(sizeof(XWCHAR) == 2, "Guest WCHAR must be strictly 2-byte UTF-16");

#ifndef TRUE
    #define TRUE 1
#endif
#ifndef FALSE
    #define FALSE 0
#endif
#ifndef MAX_PATH
    #define MAX_PATH 260
#endif

inline const HANDLE INVALID_HANDLE_VALUE = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1));

// -----------------------------------------------------------------------------
// 2b. Fast UTF-16 (char16_t) <-> UTF-8 Host Conversion & String Helpers
// -----------------------------------------------------------------------------
namespace scarlett::utf {

inline constexpr size_t Len16(const char16_t* s) noexcept {
    if (!s) return 0;
    size_t n = 0;
    while (s[n] != u'\0') ++n;
    return n;
}

inline int Cmp16(const char16_t* a, const char16_t* b) noexcept {
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    while (*a && (*a == *b)) { ++a; ++b; }
    return static_cast<int>(*a) - static_cast<int>(*b);
}

inline const char16_t* FindSubstr16(const char16_t* haystack, const char16_t* needle) noexcept {
    if (!haystack || !needle) return nullptr;
    if (*needle == u'\0') return haystack;
    const size_t nlen = Len16(needle);
    for (const char16_t* p = haystack; *p != u'\0'; ++p) {
        size_t i = 0;
        while (i < nlen && p[i] == needle[i]) ++i;
        if (i == nlen) return p;
    }
    return nullptr;
}

inline std::string ToUtf8(const char16_t* s) {
    if (!s) return {};
    std::string out;
    for (size_t i = 0; s[i] != u'\0'; ++i) {
        const uint16_t ch = static_cast<uint16_t>(s[i]);
        if (ch < 0x80) {
            out.push_back(static_cast<char>(ch));
        } else if (ch < 0x800) {
            out.push_back(static_cast<char>(0xC0 | (ch >> 6)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xE0 | (ch >> 12)));
            out.push_back(static_cast<char>(0x80 | ((ch >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (ch & 0x3F)));
        }
    }
    return out;
}

inline std::u16string ToUtf16(std::string_view s) {
    std::u16string out;
    out.reserve(s.size());
    for (unsigned char c : s) {
        out.push_back(static_cast<char16_t>(c));
    }
    return out;
}

} // namespace scarlett::utf

// -----------------------------------------------------------------------------
// 3. Standard HRESULT / NTSTATUS / Win32 Error Constants
// -----------------------------------------------------------------------------
inline constexpr HRESULT S_OK                      = 0x00000000;
inline constexpr HRESULT S_FALSE                   = 0x00000001;
inline constexpr HRESULT E_NOTIMPL                 = static_cast<HRESULT>(0x80004001);
inline constexpr HRESULT E_NOINTERFACE             = static_cast<HRESULT>(0x80004002);
inline constexpr HRESULT E_POINTER                 = static_cast<HRESULT>(0x80004003);
inline constexpr HRESULT E_ABORT                   = static_cast<HRESULT>(0x80004004);
inline constexpr HRESULT E_FAIL                    = static_cast<HRESULT>(0x80004005);
inline constexpr HRESULT E_UNEXPECTED              = static_cast<HRESULT>(0x8000FFFF);
inline constexpr HRESULT E_ACCESSDENIED            = static_cast<HRESULT>(0x80070005);
inline constexpr HRESULT E_HANDLE                  = static_cast<HRESULT>(0x80070006);
inline constexpr HRESULT E_OUTOFMEMORY             = static_cast<HRESULT>(0x8007000E);
inline constexpr HRESULT E_INVALIDARG              = static_cast<HRESULT>(0x80070057);
inline constexpr HRESULT E_PENDING                 = static_cast<HRESULT>(0x8000000A);
inline constexpr HRESULT E_NOT_SUFFICIENT_BUFFER   = static_cast<HRESULT>(0x8007007A);

inline constexpr LSTATUS ERROR_SUCCESS              = 0;
inline constexpr LSTATUS ERROR_FILE_NOT_FOUND       = 2;
inline constexpr LSTATUS ERROR_DEVICE_NOT_CONNECTED = 1167;
inline constexpr DWORD   REG_DWORD                  = 4;
inline constexpr UINT    CP_UTF8                    = 65001;
inline constexpr DWORD   HEAP_ZERO_MEMORY           = 0x00000008;
inline constexpr DWORD   INVALID_FILE_ATTRIBUTES    = 0xFFFFFFFF;
inline constexpr DWORD   FILE_ATTRIBUTE_NORMAL      = 0x00000080;
inline constexpr DWORD   FILE_ATTRIBUTE_DIRECTORY   = 0x00000010;
inline constexpr DWORD   GENERIC_READ               = 0x80000000;
inline constexpr DWORD   GENERIC_WRITE              = 0x40000000;
inline constexpr DWORD   CREATE_NEW                 = 1;
inline constexpr DWORD   CREATE_ALWAYS              = 2;
inline constexpr DWORD   OPEN_EXISTING              = 3;
inline constexpr DWORD   OPEN_ALWAYS                = 4;

inline constexpr DWORD   PAGE_NOACCESS              = 0x01;
inline constexpr DWORD   PAGE_READONLY              = 0x02;
inline constexpr DWORD   PAGE_READWRITE             = 0x04;
inline constexpr DWORD   PAGE_EXECUTE               = 0x10;
inline constexpr DWORD   PAGE_EXECUTE_READ          = 0x20;
inline constexpr DWORD   PAGE_EXECUTE_READWRITE     = 0x40;
inline constexpr DWORD   PAGE_GUARD                 = 0x100;

inline constexpr DWORD   MEM_COMMIT                 = 0x00001000;
inline constexpr DWORD   MEM_RESERVE                = 0x00002000;
inline constexpr DWORD   MEM_RELEASE                = 0x00008000;

inline constexpr DWORD   STATUS_GUARD_PAGE_VIOLATION   = 0x80000001;
inline constexpr DWORD   EXCEPTION_ACCESS_VIOLATION    = 0xC0000005;
inline constexpr DWORD   EXCEPTION_ILLEGAL_INSTRUCTION = 0xC000001D;
inline constexpr DWORD   DBG_PRINTEXCEPTION_C          = 0x40010006;
inline constexpr DWORD   DBG_PRINTEXCEPTION_WIDE_C     = 0x4001000A;

inline constexpr LONG    EXCEPTION_CONTINUE_EXECUTION  = -1;
inline constexpr LONG    EXCEPTION_CONTINUE_SEARCH     = 0;

constexpr bool SUCCEEDED(HRESULT hr) noexcept { return hr >= 0; }
constexpr bool FAILED(HRESULT hr) noexcept    { return hr < 0; }

// -----------------------------------------------------------------------------
// 4. Core Win32 / NT ABI Structures
// -----------------------------------------------------------------------------
struct GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];

    constexpr bool operator==(const GUID& other) const noexcept {
        return Data1 == other.Data1 && Data2 == other.Data2 &&
               Data3 == other.Data3 &&
               std::memcmp(Data4, other.Data4, 8) == 0;
    }
};
using IID     = GUID;
using REFGUID = const GUID&;
using REFIID  = const IID&;

inline constexpr GUID IID_IUnknown = {
    0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};

struct RECT { LONG left, top, right, bottom; };

union LARGE_INTEGER {
    struct { uint32_t LowPart; int32_t HighPart; };
    int64_t QuadPart;
};

struct OVERLAPPED {
    ULONG_PTR Internal;
    ULONG_PTR InternalHigh;
    union {
        struct { DWORD Offset; DWORD OffsetHigh; };
        void* Pointer;
    };
    HANDLE hEvent;
};

struct SECURITY_ATTRIBUTES {
    DWORD  nLength;
    void*  lpSecurityDescriptor;
    BOOL   bInheritHandle;
};
using LPSECURITY_ATTRIBUTES = SECURITY_ATTRIBUTES*;

struct CREATEFILE2_EXTENDED_PARAMETERS {
    DWORD                 dwSize;
    DWORD                 dwFileAttributes;
    DWORD                 dwFileFlags;
    DWORD                 dwSecurityQosFlags;
    LPSECURITY_ATTRIBUTES lpSecurityAttributes;
    HANDLE                hTemplateFile;
};
using LPCREATEFILE2_EXTENDED_PARAMETERS = CREATEFILE2_EXTENDED_PARAMETERS*;

enum GET_FILEEX_INFO_LEVELS : uint32_t {
    GetFileExInfoStandard = 0,
    GetFileExMaxInfoLevel = 1
};

struct FILETIME { DWORD dwLowDateTime; DWORD dwHighDateTime; };

struct WIN32_FILE_ATTRIBUTE_DATA {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD    nFileSizeHigh;
    DWORD    nFileSizeLow;
};

struct SYSTEM_INFO {
    uint16_t  wProcessorArchitecture;
    uint16_t  wReserved;
    DWORD     dwPageSize;
    void*     lpMinimumApplicationAddress;
    void*     lpMaximumApplicationAddress;
    DWORD_PTR dwActiveProcessorMask;
    DWORD     dwNumberOfProcessors;
    DWORD     dwProcessorType;
    DWORD     dwAllocationGranularity;
    uint16_t  wProcessorLevel;
    uint16_t  wProcessorRevision;
};
using LPSYSTEM_INFO = SYSTEM_INFO*;

struct CRITICAL_SECTION {
    void*     DebugInfo;
    LONG      LockCount;
    LONG      RecursionCount;
    HANDLE    OwningThread;
    HANDLE    LockSemaphore;
    ULONG_PTR SpinCount;
};

struct SRWLOCK { void* Ptr; };

struct EXCEPTION_RECORD {
    DWORD             ExceptionCode;
    DWORD             ExceptionFlags;
    EXCEPTION_RECORD* ExceptionRecord;
    void*             ExceptionAddress;
    DWORD             NumberParameters;
    ULONG_PTR         ExceptionInformation[15];
};

struct alignas(16) CONTEXT {
    uint64_t P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
    DWORD    ContextFlags;
    DWORD    MxCsr;
    uint16_t SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    DWORD    EFlags;
    uint64_t Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    uint64_t Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi;
    uint64_t R8, R9, R10, R11, R12, R13, R14, R15;
    uint64_t Rip;
};
using PCONTEXT = CONTEXT*;

struct EXCEPTION_POINTERS {
    EXCEPTION_RECORD* ExceptionRecord;
    CONTEXT*          ContextRecord;
};
using PEXCEPTION_POINTERS = EXCEPTION_POINTERS*;
using PVECTORED_EXCEPTION_HANDLER = LONG (SCARLETT_MS_ABI *)(PEXCEPTION_POINTERS);

struct IUnknown {
    virtual HRESULT SCARLETT_MS_ABI QueryInterface(REFIID riid, void** ppvObject) = 0;
    virtual ULONG   SCARLETT_MS_ABI AddRef() = 0;
    virtual ULONG   SCARLETT_MS_ABI Release() = 0;
    virtual ~IUnknown() = default;
};

#define IID_PPV_ARGS(ppType) IID_IUnknown, reinterpret_cast<void**>(ppType)

// --- XInput & Virtual Key Definitions ---
inline constexpr WORD XINPUT_GAMEPAD_DPAD_UP        = 0x0001;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_DOWN      = 0x0002;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_LEFT      = 0x0004;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_RIGHT     = 0x0008;
inline constexpr WORD XINPUT_GAMEPAD_START          = 0x0010;
inline constexpr WORD XINPUT_GAMEPAD_BACK           = 0x0020;
inline constexpr WORD XINPUT_GAMEPAD_LEFT_THUMB     = 0x0040;
inline constexpr WORD XINPUT_GAMEPAD_RIGHT_THUMB    = 0x0080;
inline constexpr WORD XINPUT_GAMEPAD_LEFT_SHOULDER  = 0x0100;
inline constexpr WORD XINPUT_GAMEPAD_RIGHT_SHOULDER = 0x0200;
inline constexpr WORD XINPUT_GAMEPAD_A              = 0x1000;
inline constexpr WORD XINPUT_GAMEPAD_B              = 0x2000;
inline constexpr WORD XINPUT_GAMEPAD_X              = 0x4000;
inline constexpr WORD XINPUT_GAMEPAD_Y              = 0x8000;

inline constexpr int  VK_RETURN = 0x0D;
inline constexpr int  VK_ESCAPE = 0x1B;
inline constexpr int  VK_SPACE  = 0x20;

struct XINPUT_GAMEPAD {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XINPUT_STATE {
    DWORD          dwPacketNumber;
    XINPUT_GAMEPAD Gamepad;
};

inline DWORD XInputGetState(DWORD, XINPUT_STATE* pState) noexcept {
    if (pState) std::memset(pState, 0, sizeof(XINPUT_STATE));
    return ERROR_SUCCESS;
}

inline SHORT GetAsyncKeyState(int) noexcept { return 0; }

// --- WAVEFORMATEX Definitions for Audio ---
inline constexpr uint16_t WAVE_FORMAT_PCM        = 0x0001;
inline constexpr uint16_t WAVE_FORMAT_IEEE_FLOAT = 0x0003;

#pragma pack(push, 1)
struct WAVEFORMATEX {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
    WORD  wBitsPerSample;
    WORD  cbSize;
};
#pragma pack(pop)

// -----------------------------------------------------------------------------
// 5. POSIX-Backed Inline Shims for Host Win32 Calls on Linux
// -----------------------------------------------------------------------------
inline uint64_t GetTickCount64() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1'000'000ULL;
}

inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* freq) noexcept {
    if (!freq) return FALSE;
    freq->QuadPart = 1'000'000'000LL;
    return TRUE;
}

inline BOOL QueryPerformanceCounter(LARGE_INTEGER* counter) noexcept {
    if (!counter) return FALSE;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    counter->QuadPart = static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
    return TRUE;
}

inline DWORD GetCurrentThreadId() noexcept {
#if defined(__linux__)
    return static_cast<DWORD>(syscall(SYS_gettid));
#else
    return 1;
#endif
}

inline void Sleep(DWORD dwMilliseconds) noexcept {
#if defined(__linux__)
    usleep(static_cast<useconds_t>(dwMilliseconds) * 1000U);
#endif
}

inline HANDLE GetCurrentProcess() noexcept { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
inline HANDLE GetCurrentThread() noexcept  { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-2)); }
inline HANDLE GetProcessHeap() noexcept    { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(0x1000)); }

inline void* HeapAlloc(HANDLE, DWORD dwFlags, SIZE_T dwBytes) noexcept {
    if (dwFlags & HEAP_ZERO_MEMORY) return std::calloc(1, dwBytes ? dwBytes : 1);
    return std::malloc(dwBytes ? dwBytes : 1);
}

inline BOOL HeapFree(HANDLE, DWORD, void* lpMem) noexcept {
    std::free(lpMem);
    return TRUE;
}

inline void* VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD, DWORD flProtect) noexcept {
#if defined(__linux__)
    int prot = PROT_READ | PROT_WRITE;
    if (flProtect == PAGE_EXECUTE_READWRITE) prot = PROT_READ | PROT_WRITE | PROT_EXEC;
    else if (flProtect == PAGE_EXECUTE_READ) prot = PROT_READ | PROT_EXEC;
    else if (flProtect == PAGE_READONLY)     prot = PROT_READ;
    else if (flProtect == PAGE_NOACCESS)     prot = PROT_NONE;

    const size_t aligned_sz = (dwSize + 0xFFFULL) & ~0xFFFULL;
    void* p = mmap(lpAddress, aligned_sz, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? nullptr : p;
#else
    return std::malloc(dwSize);
#endif
}

inline BOOL VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD) noexcept {
#if defined(__linux__)
    if (!lpAddress) return FALSE;
    munmap(lpAddress, dwSize ? dwSize : 65536);
#endif
    return TRUE;
}

inline BOOL FlushInstructionCache(HANDLE, const void* lpBaseAddress, SIZE_T dwSize) noexcept {
    if (lpBaseAddress && dwSize > 0) {
        const char* start = static_cast<const char*>(lpBaseAddress);
        __builtin___clear_cache(const_cast<char*>(start), const_cast<char*>(start + dwSize));
    }
    return TRUE;
}

inline void GetSystemInfo(LPSYSTEM_INFO lpSystemInfo) noexcept {
    if (!lpSystemInfo) return;
    std::memset(lpSystemInfo, 0, sizeof(SYSTEM_INFO));
    lpSystemInfo->dwPageSize = 4096;
    lpSystemInfo->dwAllocationGranularity = 65536;
#if defined(__linux__)
    long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
    lpSystemInfo->dwNumberOfProcessors = (nprocs > 0) ? static_cast<DWORD>(nprocs) : 16;
#else
    lpSystemInfo->dwNumberOfProcessors = 16;
#endif
    lpSystemInfo->dwActiveProcessorMask = (1ULL << lpSystemInfo->dwNumberOfProcessors) - 1;
}

inline BOOL GetProcessAffinityMask(HANDLE, DWORD_PTR* lpProcessAffinityMask, DWORD_PTR* lpSystemAffinityMask) noexcept {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    if (lpProcessAffinityMask) *lpProcessAffinityMask = si.dwActiveProcessorMask;
    if (lpSystemAffinityMask)  *lpSystemAffinityMask  = si.dwActiveProcessorMask;
    return TRUE;
}

inline DWORD_PTR SetThreadAffinityMask(HANDLE, DWORD_PTR dwThreadAffinityMask) noexcept {
    return dwThreadAffinityMask ? dwThreadAffinityMask : 1;
}

inline HMODULE GetModuleHandleW(LPCWSTR) noexcept { return nullptr; }
inline void*   GetProcAddress(HMODULE, LPCSTR) noexcept { return nullptr; }

inline HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) noexcept {
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(0xE001));
}
inline BOOL SetEvent(HANDLE) noexcept { return TRUE; }
inline DWORD WaitForSingleObjectEx(HANDLE, DWORD, BOOL) noexcept { return 0; }
inline BOOL SCARLETT_MS_ABI CloseHandle(HANDLE hObject) noexcept {
#if defined(__linux__)
    intptr_t fd = reinterpret_cast<intptr_t>(hObject);
    if (fd >= 3 && fd < 65536) close(static_cast<int>(fd));
#endif
    return TRUE;
}

inline void* AddVectoredExceptionHandler(ULONG, PVECTORED_EXCEPTION_HANDLER) noexcept {
    return reinterpret_cast<void*>(0x1);
}

inline int MultiByteToWideChar(
    UINT, DWORD, LPCSTR lpMultiByteStr, int cbMultiByte,
    LPWSTR lpWideCharStr, int cchWideChar) noexcept {
    if (!lpMultiByteStr) return 0;
    const size_t src_len = (cbMultiByte < 0) ? (std::strlen(lpMultiByteStr) + 1) : static_cast<size_t>(cbMultiByte);
    if (cchWideChar == 0 || !lpWideCharStr) {
        return static_cast<int>(src_len);
    }
    const size_t copy_len = (src_len < static_cast<size_t>(cchWideChar)) ? src_len : static_cast<size_t>(cchWideChar);
    for (size_t i = 0; i < copy_len; ++i) {
        lpWideCharStr[i] = static_cast<char16_t>(static_cast<unsigned char>(lpMultiByteStr[i]));
    }
    return static_cast<int>(copy_len);
}#pragma once

#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwchar>
#include <filesystem>

#if defined(__linux__)
    #include <unistd.h>
    #include <sys/syscall.h>
    #include <sys/mman.h>
    #include <sys/stat.h>
    #include <fcntl.h>
    #include <sched.h>
#endif

// -----------------------------------------------------------------------------
// 1. Calling Convention & ABI Macros for Linux x86-64 (Clang / GCC)
// -----------------------------------------------------------------------------
#if defined(_MSC_VER)
    #define SCARLETT_MS_ABI __stdcall
#elif defined(__x86_64__) || defined(_M_AMD64)
    #define SCARLETT_MS_ABI __attribute__((ms_abi))
    #ifndef __stdcall
        #define __stdcall __attribute__((ms_abi))
    #endif
    #ifndef __fastcall
        #define __fastcall __attribute__((ms_abi))
    #endif
    #ifndef __cdecl
        #define __cdecl
    #endif
    #ifndef STDMETHODCALLTYPE
        #define STDMETHODCALLTYPE __attribute__((ms_abi))
    #endif
    #ifndef WINAPI
        #define WINAPI __attribute__((ms_abi))
    #endif
#else
    #define SCARLETT_MS_ABI
#endif

// -----------------------------------------------------------------------------
// 2. Fundamental Win32 / NT Primitive Types
// -----------------------------------------------------------------------------
using BYTE      = uint8_t;
using WORD      = uint16_t;
using SHORT     = int16_t;
using DWORD     = uint32_t;
using ULONG     = uint32_t;
using LONG      = int32_t;
using UINT      = uint32_t;
using UINT8     = uint8_t;
using UINT16    = uint16_t;
using UINT32    = uint32_t;
using UINT64    = uint64_t;
using ULONGLONG = uint64_t;
using LONGLONG  = int64_t;
using BOOL      = int32_t;
using BOOLEAN   = uint8_t;
using HANDLE    = void*;
using HMODULE   = void*;
using HINSTANCE = void*;
using HWND      = void*;
using HCURSOR   = void*;
using HICON     = void*;
using HBRUSH    = void*;
using HMENU     = void*;
using HKEY      = void*;
using PHKEY     = HKEY*;
using HRESULT   = int32_t;
using NTSTATUS  = int32_t;
using LSTATUS   = int32_t;
using REGSAM    = uint32_t;

using SIZE_T    = size_t;
using ULONG_PTR = uintptr_t;
using DWORD_PTR = uintptr_t;
using LONG_PTR  = intptr_t;
using DWORD64   = uint64_t;
using ULONG64   = uint64_t;
using LONG64    = int64_t;
using WPARAM    = uintptr_t;
using LPARAM    = intptr_t;
using LRESULT   = intptr_t;

using LPBYTE    = uint8_t*;
using LPDWORD   = uint32_t*;
using LPVOID    = void*;
using LPCVOID   = const void*;
using LPCSTR    = const char*;
using LPSTR     = char*;
using LPCWSTR   = const wchar_t*;
using LPWSTR    = wchar_t*;
using WCHAR     = wchar_t;

#ifndef TRUE
    #define TRUE 1
#endif
#ifndef FALSE
    #define FALSE 0
#endif
#ifndef MAX_PATH
    #define MAX_PATH 260
#endif

// C++23 compliant non-constexpr pointer constant
inline const HANDLE INVALID_HANDLE_VALUE = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1));

// -----------------------------------------------------------------------------
// 3. Standard HRESULT / NTSTATUS / Win32 Error Constants
// -----------------------------------------------------------------------------
inline constexpr HRESULT S_OK                      = 0x00000000;
inline constexpr HRESULT S_FALSE                   = 0x00000001;
inline constexpr HRESULT E_NOTIMPL                 = static_cast<HRESULT>(0x80004001);
inline constexpr HRESULT E_NOINTERFACE             = static_cast<HRESULT>(0x80004002);
inline constexpr HRESULT E_POINTER                 = static_cast<HRESULT>(0x80004003);
inline constexpr HRESULT E_ABORT                   = static_cast<HRESULT>(0x80004004);
inline constexpr HRESULT E_FAIL                    = static_cast<HRESULT>(0x80004005);
inline constexpr HRESULT E_UNEXPECTED              = static_cast<HRESULT>(0x8000FFFF);
inline constexpr HRESULT E_ACCESSDENIED            = static_cast<HRESULT>(0x80070005);
inline constexpr HRESULT E_HANDLE                  = static_cast<HRESULT>(0x80070006);
inline constexpr HRESULT E_OUTOFMEMORY             = static_cast<HRESULT>(0x8007000E);
inline constexpr HRESULT E_INVALIDARG              = static_cast<HRESULT>(0x80070057);
inline constexpr HRESULT E_PENDING                 = static_cast<HRESULT>(0x8000000A);
inline constexpr HRESULT E_NOT_SUFFICIENT_BUFFER   = static_cast<HRESULT>(0x8007007A);

inline constexpr LSTATUS ERROR_SUCCESS             = 0;
inline constexpr LSTATUS ERROR_FILE_NOT_FOUND      = 2;
inline constexpr LSTATUS ERROR_DEVICE_NOT_CONNECTED = 1167;
inline constexpr DWORD   REG_DWORD                 = 4;
inline constexpr UINT    CP_UTF8                   = 65001;
inline constexpr DWORD   HEAP_ZERO_MEMORY          = 0x00000008;
inline constexpr DWORD   INVALID_FILE_ATTRIBUTES   = 0xFFFFFFFF;
inline constexpr DWORD   FILE_ATTRIBUTE_NORMAL     = 0x00000080;
inline constexpr DWORD   FILE_ATTRIBUTE_DIRECTORY  = 0x00000010;
inline constexpr DWORD   GENERIC_READ              = 0x80000000;
inline constexpr DWORD   GENERIC_WRITE             = 0x40000000;
inline constexpr DWORD   OPEN_EXISTING             = 3;
inline constexpr DWORD   CREATE_ALWAYS             = 2;
inline constexpr DWORD   OPEN_ALWAYS               = 4;

inline constexpr DWORD   PAGE_NOACCESS             = 0x01;
inline constexpr DWORD   PAGE_READONLY             = 0x02;
inline constexpr DWORD   PAGE_READWRITE            = 0x04;
inline constexpr DWORD   PAGE_EXECUTE              = 0x10;
inline constexpr DWORD   PAGE_EXECUTE_READ         = 0x20;
inline constexpr DWORD   PAGE_EXECUTE_READWRITE    = 0x40;
inline constexpr DWORD   PAGE_GUARD                = 0x100;

inline constexpr DWORD   MEM_COMMIT                = 0x00001000;
inline constexpr DWORD   MEM_RESERVE               = 0x00002000;
inline constexpr DWORD   MEM_RELEASE               = 0x00008000;

inline constexpr DWORD   STATUS_GUARD_PAGE_VIOLATION   = 0x80000001;
inline constexpr DWORD   EXCEPTION_ACCESS_VIOLATION    = 0xC0000005;
inline constexpr DWORD   EXCEPTION_ILLEGAL_INSTRUCTION = 0xC000001D;
inline constexpr DWORD   DBG_PRINTEXCEPTION_C          = 0x40010006;
inline constexpr DWORD   DBG_PRINTEXCEPTION_WIDE_C     = 0x4001000A;

inline constexpr LONG    EXCEPTION_CONTINUE_EXECUTION  = -1;
inline constexpr LONG    EXCEPTION_CONTINUE_SEARCH     = 0;

constexpr bool SUCCEEDED(HRESULT hr) noexcept { return hr >= 0; }
constexpr bool FAILED(HRESULT hr) noexcept    { return hr < 0; }

// -----------------------------------------------------------------------------
// 4. Core Win32 / NT ABI Structures (GUID, LARGE_INTEGER, CONTEXT, XINPUT, AUDIO)
// -----------------------------------------------------------------------------
struct GUID {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];

    constexpr bool operator==(const GUID& other) const noexcept {
        return Data1 == other.Data1 && Data2 == other.Data2 &&
               Data3 == other.Data3 &&
               std::memcmp(Data4, other.Data4, 8) == 0;
    }
};
using IID     = GUID;
using REFGUID = const GUID&;
using REFIID  = const IID&;

inline constexpr GUID IID_IUnknown = {
    0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}
};

struct RECT {
    LONG left;
    LONG top;
    LONG right;
    LONG bottom;
};

union LARGE_INTEGER {
    struct {
        uint32_t LowPart;
        int32_t  HighPart;
    };
    int64_t QuadPart;
};

struct OVERLAPPED {
    ULONG_PTR Internal;
    ULONG_PTR InternalHigh;
    union {
        struct {
            DWORD Offset;
            DWORD OffsetHigh;
        };
        void* Pointer;
    };
    HANDLE hEvent;
};

struct SECURITY_ATTRIBUTES {
    DWORD  nLength;
    void*  lpSecurityDescriptor;
    BOOL   bInheritHandle;
};
using LPSECURITY_ATTRIBUTES = SECURITY_ATTRIBUTES*;

struct CREATEFILE2_EXTENDED_PARAMETERS {
    DWORD                 dwSize;
    DWORD                 dwFileAttributes;
    DWORD                 dwFileFlags;
    DWORD                 dwSecurityQosFlags;
    LPSECURITY_ATTRIBUTES lpSecurityAttributes;
    HANDLE                hTemplateFile;
};
using LPCREATEFILE2_EXTENDED_PARAMETERS = CREATEFILE2_EXTENDED_PARAMETERS*;

enum GET_FILEEX_INFO_LEVELS : uint32_t {
    GetFileExInfoStandard = 0,
    GetFileExMaxInfoLevel = 1
};

struct FILETIME {
    DWORD dwLowDateTime;
    DWORD dwHighDateTime;
};

struct WIN32_FILE_ATTRIBUTE_DATA {
    DWORD    dwFileAttributes;
    FILETIME ftCreationTime;
    FILETIME ftLastAccessTime;
    FILETIME ftLastWriteTime;
    DWORD    nFileSizeHigh;
    DWORD    nFileSizeLow;
};

struct SYSTEM_INFO {
    uint16_t  wProcessorArchitecture;
    uint16_t  wReserved;
    DWORD     dwPageSize;
    void*     lpMinimumApplicationAddress;
    void*     lpMaximumApplicationAddress;
    DWORD_PTR dwActiveProcessorMask;
    DWORD     dwNumberOfProcessors;
    DWORD     dwProcessorType;
    DWORD     dwAllocationGranularity;
    uint16_t  wProcessorLevel;
    uint16_t  wProcessorRevision;
};
using LPSYSTEM_INFO = SYSTEM_INFO*;

struct CRITICAL_SECTION {
    void*     DebugInfo;
    LONG      LockCount;
    LONG      RecursionCount;
    HANDLE    OwningThread;
    HANDLE    LockSemaphore;
    ULONG_PTR SpinCount;
};

struct SRWLOCK {
    void* Ptr;
};

struct EXCEPTION_RECORD {
    DWORD             ExceptionCode;
    DWORD             ExceptionFlags;
    EXCEPTION_RECORD* ExceptionRecord;
    void*             ExceptionAddress;
    DWORD             NumberParameters;
    ULONG_PTR         ExceptionInformation[15];
};

struct alignas(16) CONTEXT {
    uint64_t P1Home, P2Home, P3Home, P4Home, P5Home, P6Home;
    DWORD    ContextFlags;
    DWORD    MxCsr;
    uint16_t SegCs, SegDs, SegEs, SegFs, SegGs, SegSs;
    DWORD    EFlags;
    uint64_t Dr0, Dr1, Dr2, Dr3, Dr6, Dr7;
    uint64_t Rax, Rcx, Rdx, Rbx, Rsp, Rbp, Rsi, Rdi;
    uint64_t R8, R9, R10, R11, R12, R13, R14, R15;
    uint64_t Rip;
};
using PCONTEXT = CONTEXT*;

struct EXCEPTION_POINTERS {
    EXCEPTION_RECORD* ExceptionRecord;
    CONTEXT*          ContextRecord;
};
using PEXCEPTION_POINTERS = EXCEPTION_POINTERS*;
using PVECTORED_EXCEPTION_HANDLER = LONG (SCARLETT_MS_ABI *)(PEXCEPTION_POINTERS);

struct IUnknown {
    virtual HRESULT SCARLETT_MS_ABI QueryInterface(REFIID riid, void** ppvObject) = 0;
    virtual ULONG   SCARLETT_MS_ABI AddRef() = 0;
    virtual ULONG   SCARLETT_MS_ABI Release() = 0;
    virtual ~IUnknown() = default;
};

#define IID_PPV_ARGS(ppType) IID_IUnknown, reinterpret_cast<void**>(ppType)

// --- XInput & Virtual Key Definitions ---
inline constexpr WORD XINPUT_GAMEPAD_DPAD_UP        = 0x0001;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_DOWN      = 0x0002;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_LEFT      = 0x0004;
inline constexpr WORD XINPUT_GAMEPAD_DPAD_RIGHT     = 0x0008;
inline constexpr WORD XINPUT_GAMEPAD_START          = 0x0010;
inline constexpr WORD XINPUT_GAMEPAD_BACK           = 0x0020;
inline constexpr WORD XINPUT_GAMEPAD_LEFT_THUMB     = 0x0040;
inline constexpr WORD XINPUT_GAMEPAD_RIGHT_THUMB    = 0x0080;
inline constexpr WORD XINPUT_GAMEPAD_LEFT_SHOULDER  = 0x0100;
inline constexpr WORD XINPUT_GAMEPAD_RIGHT_SHOULDER = 0x0200;
inline constexpr WORD XINPUT_GAMEPAD_A              = 0x1000;
inline constexpr WORD XINPUT_GAMEPAD_B              = 0x2000;
inline constexpr WORD XINPUT_GAMEPAD_X              = 0x4000;
inline constexpr WORD XINPUT_GAMEPAD_Y              = 0x8000;

inline constexpr int  VK_RETURN = 0x0D;
inline constexpr int  VK_ESCAPE = 0x1B;
inline constexpr int  VK_SPACE  = 0x20;

struct XINPUT_GAMEPAD {
    WORD  wButtons;
    BYTE  bLeftTrigger;
    BYTE  bRightTrigger;
    SHORT sThumbLX;
    SHORT sThumbLY;
    SHORT sThumbRX;
    SHORT sThumbRY;
};

struct XINPUT_STATE {
    DWORD          dwPacketNumber;
    XINPUT_GAMEPAD Gamepad;
};

inline DWORD XInputGetState(DWORD /*dwUserIndex*/, XINPUT_STATE* pState) noexcept {
    if (pState) std::memset(pState, 0, sizeof(XINPUT_STATE));
    return ERROR_SUCCESS;
}

inline SHORT GetAsyncKeyState(int /*vKey*/) noexcept { return 0; }

// --- WAVEFORMATEX Definitions for Audio ---
inline constexpr uint16_t WAVE_FORMAT_PCM        = 0x0001;
inline constexpr uint16_t WAVE_FORMAT_IEEE_FLOAT = 0x0003;

#pragma pack(push, 1)
struct WAVEFORMATEX {
    WORD  wFormatTag;
    WORD  nChannels;
    DWORD nSamplesPerSec;
    DWORD nAvgBytesPerSec;
    WORD  nBlockAlign;
    WORD  wBitsPerSample;
    WORD  cbSize;
};
#pragma pack(pop)

// -----------------------------------------------------------------------------
// 5. POSIX-Backed Inline Shims for Host Win32 Calls on Linux
// -----------------------------------------------------------------------------
inline uint64_t GetTickCount64() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1'000'000ULL;
}

inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* freq) noexcept {
    if (!freq) return FALSE;
    freq->QuadPart = 1'000'000'000LL;
    return TRUE;
}

inline BOOL QueryPerformanceCounter(LARGE_INTEGER* counter) noexcept {
    if (!counter) return FALSE;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    counter->QuadPart = static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
    return TRUE;
}

inline DWORD GetCurrentThreadId() noexcept {
#if defined(__linux__)
    return static_cast<DWORD>(syscall(SYS_gettid));
#else
    return 1;
#endif
}

inline void Sleep(DWORD dwMilliseconds) noexcept {
#if defined(__linux__)
    usleep(static_cast<useconds_t>(dwMilliseconds) * 1000U);
#endif
}

inline HANDLE GetCurrentProcess() noexcept { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1)); }
inline HANDLE GetCurrentThread() noexcept  { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(-2)); }
inline HANDLE GetProcessHeap() noexcept    { return reinterpret_cast<HANDLE>(static_cast<intptr_t>(0x1000)); }

inline void* HeapAlloc(HANDLE /*hHeap*/, DWORD dwFlags, SIZE_T dwBytes) noexcept {
    if (dwFlags & HEAP_ZERO_MEMORY) return std::calloc(1, dwBytes ? dwBytes : 1);
    return std::malloc(dwBytes ? dwBytes : 1);
}

inline BOOL HeapFree(HANDLE /*hHeap*/, DWORD /*dwFlags*/, void* lpMem) noexcept {
    std::free(lpMem);
    return TRUE;
}

inline void* VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD /*flAllocationType*/, DWORD flProtect) noexcept {
#if defined(__linux__)
    int prot = PROT_READ | PROT_WRITE;
    if (flProtect == PAGE_EXECUTE_READWRITE) prot = PROT_READ | PROT_WRITE | PROT_EXEC;
    else if (flProtect == PAGE_EXECUTE_READ) prot = PROT_READ | PROT_EXEC;
    else if (flProtect == PAGE_READONLY)     prot = PROT_READ;
    else if (flProtect == PAGE_NOACCESS)     prot = PROT_NONE;

    const size_t aligned_sz = (dwSize + 0xFFFULL) & ~0xFFFULL;
    void* p = mmap(lpAddress, aligned_sz, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return (p == MAP_FAILED) ? nullptr : p;
#else
    return std::malloc(dwSize);
#endif
}

inline BOOL VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD /*dwFreeType*/) noexcept {
#if defined(__linux__)
    if (!lpAddress) return FALSE;
    munmap(lpAddress, dwSize ? dwSize : 65536);
#endif
    return TRUE;
}

inline BOOL FlushInstructionCache(HANDLE /*hProcess*/, const void* lpBaseAddress, SIZE_T dwSize) noexcept {
    if (lpBaseAddress && dwSize > 0) {
        const char* start = static_cast<const char*>(lpBaseAddress);
        __builtin___clear_cache(const_cast<char*>(start), const_cast<char*>(start + dwSize));
    }
    return TRUE;
}

inline void GetSystemInfo(LPSYSTEM_INFO lpSystemInfo) noexcept {
    if (!lpSystemInfo) return;
    std::memset(lpSystemInfo, 0, sizeof(SYSTEM_INFO));
    lpSystemInfo->dwPageSize = 4096;
    lpSystemInfo->dwAllocationGranularity = 65536;
#if defined(__linux__)
    long nprocs = sysconf(_SC_NPROCESSORS_ONLN);
    lpSystemInfo->dwNumberOfProcessors = (nprocs > 0) ? static_cast<DWORD>(nprocs) : 16;
#else
    lpSystemInfo->dwNumberOfProcessors = 16;
#endif
    lpSystemInfo->dwActiveProcessorMask = (1ULL << lpSystemInfo->dwNumberOfProcessors) - 1;
}

inline BOOL GetProcessAffinityMask(HANDLE /*hProcess*/, DWORD_PTR* lpProcessAffinityMask, DWORD_PTR* lpSystemAffinityMask) noexcept {
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    if (lpProcessAffinityMask) *lpProcessAffinityMask = si.dwActiveProcessorMask;
    if (lpSystemAffinityMask)  *lpSystemAffinityMask  = si.dwActiveProcessorMask;
    return TRUE;
}

inline DWORD_PTR SetThreadAffinityMask(HANDLE /*hThread*/, DWORD_PTR dwThreadAffinityMask) noexcept {
    return dwThreadAffinityMask ? dwThreadAffinityMask : 1;
}

inline HMODULE GetModuleHandleW(LPCWSTR /*lpModuleName*/) noexcept { return nullptr; }
inline void*   GetProcAddress(HMODULE /*hModule*/, LPCSTR /*lpProcName*/) noexcept { return nullptr; }

inline HANDLE CreateEventW(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR) noexcept {
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(0xE001));
}
inline BOOL SetEvent(HANDLE) noexcept { return TRUE; }
inline DWORD WaitForSingleObjectEx(HANDLE, DWORD, BOOL) noexcept { return 0; }
inline BOOL CloseHandle(HANDLE hObject) noexcept {
#if defined(__linux__)
    intptr_t fd = reinterpret_cast<intptr_t>(hObject);
    if (fd >= 3 && fd < 65536) close(static_cast<int>(fd));
#endif
    return TRUE;
}

inline void* AddVectoredExceptionHandler(ULONG, PVECTORED_EXCEPTION_HANDLER) noexcept {
    return reinterpret_cast<void*>(0x1);
}

inline int MultiByteToWideChar(
    UINT /*CodePage*/, DWORD /*dwFlags*/, LPCSTR lpMultiByteStr, int cbMultiByte,
    LPWSTR lpWideCharStr, int cchWideChar) noexcept {
    if (!lpMultiByteStr) return 0;
    const size_t src_len = (cbMultiByte < 0) ? (std::strlen(lpMultiByteStr) + 1) : static_cast<size_t>(cbMultiByte);
    if (cchWideChar == 0 || !lpWideCharStr) {
        return static_cast<int>(src_len);
    }
    const size_t copy_len = (src_len < static_cast<size_t>(cchWideChar)) ? src_len : static_cast<size_t>(cchWideChar);
    for (size_t i = 0; i < copy_len; ++i) {
        lpWideCharStr[i] = static_cast<wchar_t>(static_cast<unsigned char>(lpMultiByteStr[i]));
    }
    return static_cast<int>(copy_len);
}

inline BOOL CreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES) noexcept {
    if (!lpPathName) return FALSE;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(lpPathName), ec);
    return !ec ? TRUE : FALSE;
}

inline HANDLE CreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD /*dwShareMode*/,
    LPSECURITY_ATTRIBUTES, DWORD dwCreationDisposition, DWORD /*dwFlagsAndAttributes*/, HANDLE) noexcept {
    if (!lpFileName) return INVALID_HANDLE_VALUE;
#if defined(__linux__)
    std::filesystem::path p(lpFileName);
    int flags = O_RDONLY;
    if ((dwDesiredAccess & GENERIC_WRITE) && (dwDesiredAccess & GENERIC_READ)) flags = O_RDWR;
    else if (dwDesiredAccess & GENERIC_WRITE) flags = O_WRONLY;

    if (dwCreationDisposition == CREATE_ALWAYS) flags |= O_CREAT | O_TRUNC;
    else if (dwCreationDisposition == OPEN_ALWAYS) flags |= O_CREAT;

    int fd = open(p.string().c_str(), flags, 0644);
    if (fd < 0) return INVALID_HANDLE_VALUE;
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd));
#else
    return INVALID_HANDLE_VALUE;
#endif
}

inline HANDLE CreateFile2(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    DWORD dwCreationDisposition, LPCREATEFILE2_EXTENDED_PARAMETERS) noexcept {
    return CreateFileW(lpFileName, dwDesiredAccess, dwShareMode, nullptr, dwCreationDisposition, 0, nullptr);
}

inline BOOL ReadFile(
    HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
    LPDWORD lpNumberOfBytesRead, OVERLAPPED* lpOverlapped) noexcept {
#if defined(__linux__)
    intptr_t fd = reinterpret_cast<intptr_t>(hFile);
    if (fd < 0 || !lpBuffer) return FALSE;
    ssize_t n = 0;
    if (lpOverlapped) {
        off_t off = static_cast<off_t>(lpOverlapped->Offset) |
                    (static_cast<off_t>(lpOverlapped->OffsetHigh) << 32);
        n = pread(static_cast<int>(fd), lpBuffer, nNumberOfBytesToRead, off);
    } else {
        n = read(static_cast<int>(fd), lpBuffer, nNumberOfBytesToRead);
    }
    if (n < 0) return FALSE;
    if (lpNumberOfBytesRead) *lpNumberOfBytesRead = static_cast<DWORD>(n);
    return TRUE;
#else
    return FALSE;
#endif
}

inline DWORD GetFileAttributesW(LPCWSTR lpFileName) noexcept {
    if (!lpFileName) return INVALID_FILE_ATTRIBUTES;
    std::error_code ec;
    auto st = std::filesystem::status(std::filesystem::path(lpFileName), ec);
    if (ec || !std::filesystem::exists(st)) return INVALID_FILE_ATTRIBUTES;
    return std::filesystem::is_directory(st) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

inline BOOL GetFileAttributesExW(
    LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS, LPVOID lpFileInformation) noexcept {
    DWORD attr = GetFileAttributesW(lpFileName);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;
    if (lpFileInformation) {
        auto* info = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(lpFileInformation);
        std::memset(info, 0, sizeof(WIN32_FILE_ATTRIBUTE_DATA));
        info->dwFileAttributes = attr;
    }
    return TRUE;
}

// -----------------------------------------------------------------------------
// 6. PE32+ Directory, TLS, Rtl Unwind, and DbgHelp Shims for Linux
// -----------------------------------------------------------------------------
inline constexpr DWORD DLL_PROCESS_ATTACH       = 1;
inline constexpr DWORD IMAGE_FILE_MACHINE_AMD64 = 0x8664;
inline constexpr DWORD MAX_SYM_NAME             = 2000;

#pragma pack(push, 1)
struct IMAGE_DATA_DIRECTORY {
    DWORD VirtualAddress;
    DWORD Size;
};

struct IMAGE_TLS_DIRECTORY64 {
    ULONGLONG StartAddressOfRawData;
    ULONGLONG EndAddressOfRawData;
    ULONGLONG AddressOfIndex;
    ULONGLONG AddressOfCallBacks;
    DWORD     SizeOfZeroFill;
    DWORD     Characteristics;
};

struct RUNTIME_FUNCTION {
    DWORD BeginAddress;
    DWORD EndAddress;
    DWORD UnwindInfoAddress;
};
#pragma pack(pop)

using PRUNTIME_FUNCTION   = RUNTIME_FUNCTION*;
using PIMAGE_TLS_CALLBACK = void (SCARLETT_MS_ABI *)(void* DllHandle, DWORD Reason, void* Reserved);

inline BOOLEAN RtlAddFunctionTable(PRUNTIME_FUNCTION /*FunctionTable*/, DWORD /*EntryCount*/, DWORD64 /*BaseAddress*/) noexcept {
    return TRUE;
}

inline BOOLEAN RtlDeleteFunctionTable(PRUNTIME_FUNCTION /*FunctionTable*/) noexcept {
    return TRUE;
}

inline PRUNTIME_FUNCTION RtlLookupFunctionEntry(DWORD64 /*ControlPc*/, DWORD64* ImageBase, void* /*HistoryTable*/) noexcept {
    if (ImageBase) *ImageBase = 0;
    return nullptr;
}

// --- DbgHelp StackWalk64 & Symbol Shims ---
enum ADDRESS_MODE : uint32_t {
    AddrMode1616 = 0,
    AddrMode1632 = 1,
    AddrModeReal = 2,
    AddrModeFlat = 3
};

struct ADDRESS64 {
    DWORD64      Offset;
    WORD         Segment;
    ADDRESS_MODE Mode;
};

struct STACKFRAME64 {
    ADDRESS64 AddrPC;
    ADDRESS64 AddrReturn;
    ADDRESS64 AddrFrame;
    ADDRESS64 AddrStack;
    ADDRESS64 AddrBStore;
    void*     FuncTableEntry;
    DWORD64   Params[4];
    BOOL      Far;
    BOOL      Virtual;
    DWORD64   Reserved[3];
};

struct SYMBOL_INFO {
    ULONG   SizeOfStruct;
    ULONG   TypeIndex;
    ULONG64 Reserved[2];
    ULONG   Index;
    ULONG   Size;
    ULONG64 ModBase;
    ULONG   Flags;
    ULONG64 Value;
    ULONG64 Address;
    ULONG   Register;
    ULONG   Scope;
    ULONG   Tag;
    ULONG   NameLen;
    ULONG   MaxNameLen;
    char    Name[1];
};

inline BOOL SymInitialize(HANDLE /*hProcess*/, LPCSTR /*UserSearchPath*/, BOOL /*fInvadeProcess*/) noexcept { return TRUE; }
inline BOOL SymCleanup(HANDLE /*hProcess*/) noexcept { return TRUE; }
inline void* SymFunctionTableAccess64(HANDLE, DWORD64) noexcept { return nullptr; }
inline DWORD64 SymGetModuleBase64(HANDLE, DWORD64) noexcept { return 0; }

inline BOOL StackWalk64(
    DWORD /*MachineType*/, HANDLE /*hProcess*/, HANDLE /*hThread*/,
    STACKFRAME64* /*StackFrame*/, void* /*ContextRecord*/, void* /*ReadMemoryRoutine*/,
    void* /*FunctionTableAccessRoutine*/, void* /*GetModuleBaseRoutine*/, void* /*TranslateAddress*/) noexcept {
    return FALSE;
}

inline BOOL SymFromAddr(HANDLE /*hProcess*/, DWORD64 /*Address*/, DWORD64* /*Displacement*/, SYMBOL_INFO* /*Symbol*/) noexcept {
    return FALSE;
}

inline BOOL CreateDirectoryW(LPCWSTR lpPathName, LPSECURITY_ATTRIBUTES) noexcept {
    if (!lpPathName) return FALSE;
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::path(scarlett::utf::ToUtf8(lpPathName)), ec);
    return !ec ? TRUE : FALSE;
}

inline HANDLE CreateFileW(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD,
    LPSECURITY_ATTRIBUTES, DWORD dwCreationDisposition, DWORD, HANDLE) noexcept {
    if (!lpFileName) return INVALID_HANDLE_VALUE;
#if defined(__linux__)
    const std::string utf8_path = scarlett::utf::ToUtf8(lpFileName);
    int flags = O_RDONLY;
    if ((dwDesiredAccess & GENERIC_WRITE) && (dwDesiredAccess & GENERIC_READ)) flags = O_RDWR;
    else if (dwDesiredAccess & GENERIC_WRITE) flags = O_WRONLY;

    if (dwCreationDisposition == CREATE_ALWAYS || dwCreationDisposition == CREATE_NEW) {
        flags |= O_CREAT | O_TRUNC;
    } else if (dwCreationDisposition == OPEN_ALWAYS) {
        flags |= O_CREAT;
    }

    int fd = open(utf8_path.c_str(), flags, 0644);
    if (fd < 0) return INVALID_HANDLE_VALUE;
    return reinterpret_cast<HANDLE>(static_cast<intptr_t>(fd));
#else
    return INVALID_HANDLE_VALUE;
#endif
}

inline HANDLE CreateFile2(
    LPCWSTR lpFileName, DWORD dwDesiredAccess, DWORD dwShareMode,
    DWORD dwCreationDisposition, LPCREATEFILE2_EXTENDED_PARAMETERS) noexcept {
    return CreateFileW(lpFileName, dwDesiredAccess, dwShareMode, nullptr, dwCreationDisposition, 0, nullptr);
}

inline BOOL SCARLETT_MS_ABI ReadFile(
    HANDLE hFile, LPVOID lpBuffer, DWORD nNumberOfBytesToRead,
    LPDWORD lpNumberOfBytesRead, OVERLAPPED* lpOverlapped) noexcept {
#if defined(__linux__)
    intptr_t fd = reinterpret_cast<intptr_t>(hFile);
    if (fd < 0 || !lpBuffer) return FALSE;
    ssize_t n = 0;
    if (lpOverlapped) {
        off_t off = static_cast<off_t>(lpOverlapped->Offset) |
                    (static_cast<off_t>(lpOverlapped->OffsetHigh) << 32);
        n = pread(static_cast<int>(fd), lpBuffer, nNumberOfBytesToRead, off);
    } else {
        n = read(static_cast<int>(fd), lpBuffer, nNumberOfBytesToRead);
    }
    if (n < 0) return FALSE;
    if (lpNumberOfBytesRead) *lpNumberOfBytesRead = static_cast<DWORD>(n);
    return TRUE;
#else
    return FALSE;
#endif
}

inline BOOL SCARLETT_MS_ABI WriteFile(
    HANDLE hFile, LPCVOID lpBuffer, DWORD nNumberOfBytesToWrite,
    LPDWORD lpNumberOfBytesWritten, OVERLAPPED* lpOverlapped) noexcept {
#if defined(__linux__)
    intptr_t fd = reinterpret_cast<intptr_t>(hFile);
    if (fd < 0 || !lpBuffer) return FALSE;
    ssize_t n = 0;
    if (lpOverlapped) {
        off_t off = static_cast<off_t>(lpOverlapped->Offset) |
                    (static_cast<off_t>(lpOverlapped->OffsetHigh) << 32);
        n = pwrite(static_cast<int>(fd), lpBuffer, nNumberOfBytesToWrite, off);
    } else {
        n = write(static_cast<int>(fd), lpBuffer, nNumberOfBytesToWrite);
    }
    if (n < 0) return FALSE;
    if (lpNumberOfBytesWritten) *lpNumberOfBytesWritten = static_cast<DWORD>(n);
    return TRUE;
#else
    return FALSE;
#endif
}

inline DWORD GetFileAttributesW(LPCWSTR lpFileName) noexcept {
    if (!lpFileName) return INVALID_FILE_ATTRIBUTES;
    std::error_code ec;
    auto st = std::filesystem::status(std::filesystem::path(scarlett::utf::ToUtf8(lpFileName)), ec);
    if (ec || !std::filesystem::exists(st)) return INVALID_FILE_ATTRIBUTES;
    return std::filesystem::is_directory(st) ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
}

inline BOOL GetFileAttributesExW(
    LPCWSTR lpFileName, GET_FILEEX_INFO_LEVELS, LPVOID lpFileInformation) noexcept {
    DWORD attr = GetFileAttributesW(lpFileName);
    if (attr == INVALID_FILE_ATTRIBUTES) return FALSE;
    if (lpFileInformation) {
        auto* info = static_cast<WIN32_FILE_ATTRIBUTE_DATA*>(lpFileInformation);
        std::memset(info, 0, sizeof(WIN32_FILE_ATTRIBUTE_DATA));
        info->dwFileAttributes = attr;
    }
    return TRUE;
}