#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace scarlett::kernelx {

struct GuestOnexitTable {
    void** _first;
    void** _last;
    void** _end;
};
static_assert(sizeof(GuestOnexitTable) == 24);

struct GuestStartupInfoW {
    DWORD   cb;
    LPWSTR  lpReserved;
    LPWSTR  lpDesktop;
    LPWSTR  lpTitle;
    DWORD   dwX;
    DWORD   dwY;
    DWORD   dwXSize;
    DWORD   dwYSize;
    DWORD   dwXCountChars;
    DWORD   dwYCountChars;
    DWORD   dwFillAttribute;
    DWORD   dwFlags;
    WORD    wShowWindow;
    WORD    cbReserved2;
    LPBYTE  lpReserved2;
    HANDLE  hStdInput;
    HANDLE  hStdOutput;
    HANDLE  hStdError;
};

struct GuestMemoryStatusEx {
    DWORD     dwLength;
    DWORD     dwMemoryLoad;
    DWORD64   ullTotalPhys;
    DWORD64   ullAvailPhys;
    DWORD64   ullTotalPageFile;
    DWORD64   ullAvailPageFile;
    DWORD64   ullTotalVirtual;
    DWORD64   ullAvailVirtual;
    DWORD64   ullAvailExtendedVirtual;
};

struct GuestSystemLogicalProcessorInfo {
    ULONG_PTR ProcessorMask;
    uint32_t  Relationship;
    uint32_t  Reserved0;
    uint64_t  Reserved[2];
};

struct alignas(16) GuestSListHeader {
    uint64_t Alignment;
    uint64_t Region;
};

using GuestPvfvFn   = void (SCARLETT_MS_ABI *)();
using GuestPifvFn   = int  (SCARLETT_MS_ABI *)();
using GuestOnexitFn = int  (SCARLETT_MS_ABI *)();
using GuestQsortCmp = int  (SCARLETT_MS_ABI *)(const void*, const void*);

// --- MSVC UCRT Startup & Args (api-ms-win-crt-runtime-l1-1-0.dll) ---
void  SCARLETT_MS_ABI HLE__initterm(const GuestPvfvFn* pfbegin, const GuestPvfvFn* pfend);
int   SCARLETT_MS_ABI HLE__initterm_e(const GuestPifvFn* pfbegin, const GuestPifvFn* pfend);
int*  SCARLETT_MS_ABI HLE___p___argc() noexcept;
char*** SCARLETT_MS_ABI HLE___p___argv() noexcept;
char* SCARLETT_MS_ABI HLE__get_narrow_winmain_command_line() noexcept;
int   SCARLETT_MS_ABI HLE__initialize_narrow_environment() noexcept;
int   SCARLETT_MS_ABI HLE__configure_narrow_argv(int mode) noexcept;
int   SCARLETT_MS_ABI HLE__initialize_onexit_table(GuestOnexitTable* table) noexcept;
int   SCARLETT_MS_ABI HLE__register_onexit_function(GuestOnexitTable* table, GuestOnexitFn fn) noexcept;
int   SCARLETT_MS_ABI HLE__crt_atexit(GuestPvfvFn fn) noexcept;
void  SCARLETT_MS_ABI HLE__register_thread_local_exe_atexit_callback(void* cb) noexcept;
void  SCARLETT_MS_ABI HLE__set_app_type(int app_type) noexcept;
int   SCARLETT_MS_ABI HLE__seh_filter_exe(unsigned long xcptnum, PEXCEPTION_POINTERS pxcptinfoptrs) noexcept;
int*  SCARLETT_MS_ABI HLE__errno() noexcept;
int   SCARLETT_MS_ABI HLE__get_errno(int* pValue) noexcept;
int   SCARLETT_MS_ABI HLE__set_errno(int value) noexcept;
std::FILE* SCARLETT_MS_ABI HLE___acrt_iob_func(unsigned index) noexcept;
int*  SCARLETT_MS_ABI HLE___p__commode() noexcept;
int   SCARLETT_MS_ABI HLE__set_fmode(int mode) noexcept;
int   SCARLETT_MS_ABI HLE__set_new_mode(int newhandlermode) noexcept;
int   SCARLETT_MS_ABI HLE__configthreadlocale(int per_thread_locale_type) noexcept;
void  SCARLETT_MS_ABI HLE_exit(int status);
void  SCARLETT_MS_ABI HLE__exit(int status);
void  SCARLETT_MS_ABI HLE__cexit() noexcept;
void  SCARLETT_MS_ABI HLE__c_exit() noexcept;
void  SCARLETT_MS_ABI HLE_abort();
void  SCARLETT_MS_ABI HLE_terminate();

// --- Heap, Memory & String (api-ms-win-crt-heap/string, VCRUNTIME140.dll) ---
void*  SCARLETT_MS_ABI HLE_malloc(size_t size) noexcept;
void*  SCARLETT_MS_ABI HLE_calloc(size_t num, size_t size) noexcept;
void*  SCARLETT_MS_ABI HLE_realloc(void* ptr, size_t new_size) noexcept;
void   SCARLETT_MS_ABI HLE_free(void* ptr) noexcept;

void*  SCARLETT_MS_ABI HLE_memcpy(void* dst, const void* src, size_t n) noexcept;
void*  SCARLETT_MS_ABI HLE_memmove(void* dst, const void* src, size_t n) noexcept;
void*  SCARLETT_MS_ABI HLE_memset(void* dst, int ch, size_t n) noexcept;
int    SCARLETT_MS_ABI HLE_memcmp(const void* a, const void* b, size_t n) noexcept;
const void* SCARLETT_MS_ABI HLE_memchr(const void* ptr, int ch, size_t n) noexcept;

size_t SCARLETT_MS_ABI HLE_strlen(const char* s) noexcept;
int    SCARLETT_MS_ABI HLE_strcmp(const char* a, const char* b) noexcept;
int    SCARLETT_MS_ABI HLE_strncmp(const char* a, const char* b, size_t n) noexcept;
int    SCARLETT_MS_ABI HLE__stricmp(const char* a, const char* b) noexcept;
int    SCARLETT_MS_ABI HLE__strnicmp(const char* a, const char* b, size_t n) noexcept;
char*  SCARLETT_MS_ABI HLE_strcpy(char* dst, const char* src) noexcept;
int    SCARLETT_MS_ABI HLE_strcpy_s(char* dst, size_t dst_sz, const char* src) noexcept;
char*  SCARLETT_MS_ABI HLE_strncpy(char* dst, const char* src, size_t n) noexcept;
int    SCARLETT_MS_ABI HLE_strncpy_s(char* dst, size_t dst_sz, const char* src, size_t count) noexcept;
char*  SCARLETT_MS_ABI HLE_strcat(char* dst, const char* src) noexcept;
int    SCARLETT_MS_ABI HLE_strcat_s(char* dst, size_t dst_sz, const char* src) noexcept;
const char* SCARLETT_MS_ABI HLE_strchr(const char* s, int ch) noexcept;
const char* SCARLETT_MS_ABI HLE_strrchr(const char* s, int ch) noexcept;
const char* SCARLETT_MS_ABI HLE_strstr(const char* haystack, const char* needle) noexcept;

size_t          SCARLETT_MS_ABI HLE_wcslen(const char16_t* s) noexcept;
int             SCARLETT_MS_ABI HLE_wcscmp(const char16_t* a, const char16_t* b) noexcept;
char16_t*       SCARLETT_MS_ABI HLE_wcsncpy(char16_t* dst, const char16_t* src, size_t n) noexcept;
int             SCARLETT_MS_ABI HLE_wcscat_s(char16_t* dst, size_t dst_elems, const char16_t* src) noexcept;
const char16_t* SCARLETT_MS_ABI HLE_wcsrchr(const char16_t* s, char16_t ch) noexcept;

void   SCARLETT_MS_ABI HLE_qsort(void* base, size_t num, size_t size, GuestQsortCmp compar);
void*  SCARLETT_MS_ABI HLE_bsearch(const void* key, const void* base, size_t num, size_t size, GuestQsortCmp compar);
int    SCARLETT_MS_ABI HLE_rand() noexcept;
void   SCARLETT_MS_ABI HLE_srand(unsigned int seed) noexcept;

// --- Formatted I/O (api-ms-win-crt-stdio-l1-1-0.dll) ---
int SCARLETT_MS_ABI HLE___stdio_common_vsprintf(
    uint64_t options, char* buffer, size_t bufferCount, const char* format, void* locale, const uint64_t* arglist) noexcept;
int SCARLETT_MS_ABI HLE___stdio_common_vsprintf_s(
    uint64_t options, char* buffer, size_t bufferCount, const char* format, void* locale, const uint64_t* arglist) noexcept;
int SCARLETT_MS_ABI HLE___stdio_common_vsnwprintf_s(
    uint64_t options, char16_t* buffer, size_t bufferCount, size_t maxCount, const char16_t* format, void* locale, const uint64_t* arglist) noexcept;
int SCARLETT_MS_ABI HLE___stdio_common_vswprintf(
    uint64_t options, char16_t* buffer, size_t bufferCount, const char16_t* format, void* locale, const uint64_t* arglist) noexcept;
int SCARLETT_MS_ABI HLE___stdio_common_vswprintf_s(
    uint64_t options, char16_t* buffer, size_t bufferCount, const char16_t* format, void* locale, const uint64_t* arglist) noexcept;
int SCARLETT_MS_ABI HLE___stdio_common_vfprintf(
    uint64_t options, std::FILE* stream, const char* format, void* locale, const uint64_t* arglist) noexcept;

// --- Core Win32 Startup, Sync & xmem.dll ---
HANDLE SCARLETT_MS_ABI HLE_GetCurrentProcess() noexcept;
DWORD  SCARLETT_MS_ABI HLE_GetCurrentProcessId() noexcept;
DWORD  SCARLETT_MS_ABI HLE_GetCurrentThreadId() noexcept;
void   SCARLETT_MS_ABI HLE_GetStartupInfoW(GuestStartupInfoW* lpStartupInfo) noexcept;
LPCSTR SCARLETT_MS_ABI HLE_GetCommandLineA() noexcept;
DWORD  SCARLETT_MS_ABI HLE_GetModuleFileNameA(HMODULE hModule, LPSTR lpFilename, DWORD nSize) noexcept;
DWORD  SCARLETT_MS_ABI HLE_GetModuleFileNameW(HMODULE hModule, LPWSTR lpFilename, DWORD nSize) noexcept;
HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExA(LPCSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags);
void   SCARLETT_MS_ABI HLE_GetSystemTimeAsFileTime(FILETIME* lpSystemTimeAsFileTime) noexcept;
void   SCARLETT_MS_ABI HLE_GetSystemTimePreciseAsFileTime(FILETIME* lpSystemTimeAsFileTime) noexcept;
ULONGLONG SCARLETT_MS_ABI HLE_GetTickCount64() noexcept;
BOOL   SCARLETT_MS_ABI HLE_GlobalMemoryStatusEx(GuestMemoryStatusEx* lpBuffer) noexcept;
BOOL   SCARLETT_MS_ABI HLE_GetLogicalProcessorInformation(GuestSystemLogicalProcessorInfo* Buffer, DWORD* ReturnedLength) noexcept;
BOOL   SCARLETT_MS_ABI HLE_IsProcessorFeaturePresent(DWORD ProcessorFeature) noexcept;
DWORD  SCARLETT_MS_ABI HLE_GetLastError() noexcept;
void   SCARLETT_MS_ABI HLE_SetLastError(DWORD dwErrCode) noexcept;
void   SCARLETT_MS_ABI HLE_InitializeSListHead(GuestSListHeader* ListHead) noexcept;
void   SCARLETT_MS_ABI HLE_AcquireSRWLockExclusive(SRWLOCK* SRWLock) noexcept;
void   SCARLETT_MS_ABI HLE_ReleaseSRWLockExclusive(SRWLOCK* SRWLock) noexcept;
int    SCARLETT_MS_ABI HLE_MultiByteToWideChar(
    UINT CodePage, DWORD dwFlags, LPCSTR lpMultiByteStr, int cbMultiByte, LPWSTR lpWideCharStr, int cchWideChar) noexcept;
int    SCARLETT_MS_ABI HLE_WideCharToMultiByte(
    UINT CodePage, DWORD dwFlags, LPCWSTR lpWideCharStr, int cchWideChar, LPSTR lpMultiByteStr, int cbMultiByte, LPCSTR lpDefaultChar, BOOL* lpUsedDefaultChar) noexcept;
void   SCARLETT_MS_ABI HLE_Sleep(DWORD dwMilliseconds) noexcept;

void*  SCARLETT_MS_ABI HLE_XMemAlloc(SIZE_T dwSize, UINT64 dwAllocAttributes) noexcept;
void   SCARLETT_MS_ABI HLE_XMemFree(void* pAddress, UINT64 dwAllocAttributes) noexcept;
void*  SCARLETT_MS_ABI HLE_XMemVirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) noexcept;

} // namespace scarlett::kernelx
