#pragma once

#include <cstdint>
#include <cstddef>
#include <cstring>
#include <ctime>
#include <cwchar>

// -----------------------------------------------------------------------------
// 1. Calling Convention & ABI Macros for Linux x86-64 (Clang / GCC)
// -----------------------------------------------------------------------------
#if defined(_MSC_VER)
    #define SCARLETT_MS_ABI __stdcall
#elif defined(__x86_64__) || defined(_M_AMD64)
    #define SCARLETT_MS_ABI __attribute__((ms_abi))
    // Neutralize legacy Win32 calling convention tokens across existing headers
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
// 2. Fundamental Win32 / NT Primitive Types (x86-64 LP64 -> LLP64 Safe Widths)
// -----------------------------------------------------------------------------
using BYTE      = uint8_t;
using WORD      = uint16_t;
using DWORD     = uint32_t;
using ULONG     = uint32_t;
using LONG      = int32_t;
using UINT      = uint32_t;
using UINT16    = uint16_t;
using UINT64    = uint64_t;
using ULONGLONG = uint64_t;
using LONGLONG  = int64_t;
using BOOL      = int32_t;
using BOOLEAN   = uint8_t;
using HANDLE    = void*;
using HMODULE   = void*;
using HINSTANCE = void*;
using HWND      = void*;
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

inline constexpr HANDLE INVALID_HANDLE_VALUE = reinterpret_cast<HANDLE>(static_cast<intptr_t>(-1));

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
inline constexpr DWORD   REG_DWORD                 = 4;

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
// 4. Core Win32 / NT ABI Structures (GUID, LARGE_INTEGER, CONTEXT, EXCEPTION)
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
using IID    = GUID;
using REFGUID = const GUID&;
using REFIID  = const IID&;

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

// -----------------------------------------------------------------------------
// 5. POSIX-Backed Inline Shims for Host Timing, Heap, and Thread IDs
// -----------------------------------------------------------------------------
inline uint64_t GetTickCount64() noexcept {
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<uint64_t>(ts.tv_sec) * 1000ULL + static_cast<uint64_t>(ts.tv_nsec) / 1'000'000ULL;
}

inline BOOL QueryPerformanceFrequency(LARGE_INTEGER* freq) noexcept {
    if (!freq) return FALSE;
    freq->QuadPart = 1'000'000'000LL; // 1 GHz nanosecond resolution
    return TRUE;
}

inline BOOL QueryPerformanceCounter(LARGE_INTEGER* counter) noexcept {
    if (!counter) return FALSE;
    struct timespec ts{};
    clock_gettime(CLOCK_MONOTONIC, &ts);
    counter->QuadPart = static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
    return TRUE;
}