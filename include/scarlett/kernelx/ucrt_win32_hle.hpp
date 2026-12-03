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

struct GuestSystemTime {
    WORD wYear;
    WORD wMonth;
    WORD wDayOfWeek;
    WORD wDay;
    WORD wHour;
    WORD wMinute;
    WORD wSecond;
    WORD wMilliseconds;
};

struct GuestTm {
    int tm_sec;
    int tm_min;
    int tm_hour;
    int tm_mday;
    int tm_mon;
    int tm_year;
    int tm_wday;
    int tm_yday;
    int tm_isdst;
};

struct GuestTimeb64 {
    int64_t  time;
    uint16_t millitm;
    int16_t  timezone;
    int16_t  dstflag;
    int16_t  pad;
};

struct GuestXMemWorkingSetStats {
    uint64_t TotalPhysicalMemoryBytes;
    uint64_t AvailablePhysicalMemoryBytes;
    uint64_t TitleWorkingSetBytes;
    uint64_t TitleCommittedBytes;
    uint64_t ToolsMemoryBytes;
    uint64_t SystemWorkingSetBytes;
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

// --- Gen9 xmem.dll Physical Page Management ---
HRESULT SCARLETT_MS_ABI HLE_XMemAllocatePhysicalPages(
    SIZE_T pageSize,
    SIZE_T numberOfPages,
    ULONG_PTR* pPageArray,
    UINT64 dwAllocAttributes = 0ULL) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XMemMapPhysicalPages(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    ULONG pageSize,
    const ULONG_PTR* pPageArray) noexcept;
void* SCARLETT_MS_ABI HLE_XMemMapPhysicalPagesXbox(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    const ULONG_PTR* pPageArray) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XMemMapPhysicalPagesScatter(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    ULONG pageSize,
    const ULONG_PTR* pPageArray) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XMemFreePhysicalPages(
    ULONG pageSize,
    SIZE_T numberOfPages,
    const ULONG_PTR* pPageArray) noexcept;
HRESULT SCARLETT_MS_ABI HLE_XMemGetWorkingSetStatistics(GuestXMemWorkingSetStats* pStats) noexcept;
BOOL    SCARLETT_MS_ABI HLE_XMemIsToolsMemAvailable() noexcept;
HRESULT SCARLETT_MS_ABI HLE_XMemTransferMemory(void* pDst, const void* pSrc, SIZE_T sizeBytes) noexcept;

// --- Win32 Stack, Time, Process, FreeLibrary & bcrypt.dll ---
void  SCARLETT_MS_ABI HLE_GetCurrentThreadStackLimits(ULONG_PTR* LowLimit, ULONG_PTR* HighLimit) noexcept;
void  SCARLETT_MS_ABI HLE_GetSystemTime(GuestSystemTime* lpSystemTime) noexcept;
void  SCARLETT_MS_ABI HLE_GetLocalTime(GuestSystemTime* lpSystemTime) noexcept;
DWORD SCARLETT_MS_ABI HLE_GetProcessId(HANDLE hProcess) noexcept;
BOOL  SCARLETT_MS_ABI HLE_FreeLibrary(HMODULE hLibModule) noexcept;
NTSTATUS SCARLETT_MS_ABI HLE_BCryptOpenAlgorithmProvider(void** phAlgorithm, LPCWSTR pszAlgId, LPCWSTR pszImplementation, DWORD dwFlags) noexcept;
NTSTATUS SCARLETT_MS_ABI HLE_BCryptGenRandom(void* hAlgorithm, uint8_t* pbBuffer, ULONG cbBuffer, ULONG dwFlags) noexcept;
NTSTATUS SCARLETT_MS_ABI HLE_BCryptCloseAlgorithmProvider(void* hAlgorithm, ULONG dwFlags) noexcept;

// --- UCRT Math (api-ms-win-crt-math-l1-1-0.dll) ---
double SCARLETT_MS_ABI HLE_sin(double x) noexcept;
float  SCARLETT_MS_ABI HLE_sinf(float x) noexcept;
double SCARLETT_MS_ABI HLE_cos(double x) noexcept;
float  SCARLETT_MS_ABI HLE_cosf(float x) noexcept;
double SCARLETT_MS_ABI HLE_tan(double x) noexcept;
float  SCARLETT_MS_ABI HLE_tanf(float x) noexcept;
double SCARLETT_MS_ABI HLE_asin(double x) noexcept;
float  SCARLETT_MS_ABI HLE_asinf(float x) noexcept;
double SCARLETT_MS_ABI HLE_acos(double x) noexcept;
float  SCARLETT_MS_ABI HLE_acosf(float x) noexcept;
double SCARLETT_MS_ABI HLE_atan(double x) noexcept;
float  SCARLETT_MS_ABI HLE_atanf(float x) noexcept;
double SCARLETT_MS_ABI HLE_atan2(double y, double x) noexcept;
float  SCARLETT_MS_ABI HLE_atan2f(float y, float x) noexcept;
double SCARLETT_MS_ABI HLE_exp(double x) noexcept;
float  SCARLETT_MS_ABI HLE_expf(float x) noexcept;
double SCARLETT_MS_ABI HLE_exp2(double x) noexcept;
float  SCARLETT_MS_ABI HLE_exp2f(float x) noexcept;
double SCARLETT_MS_ABI HLE_log(double x) noexcept;
float  SCARLETT_MS_ABI HLE_logf(float x) noexcept;
double SCARLETT_MS_ABI HLE_log2(double x) noexcept;
float  SCARLETT_MS_ABI HLE_log2f(float x) noexcept;
float  SCARLETT_MS_ABI HLE_log10f(float x) noexcept;
double SCARLETT_MS_ABI HLE_pow(double b, double e) noexcept;
float  SCARLETT_MS_ABI HLE_powf(float b, float e) noexcept;
double SCARLETT_MS_ABI HLE_fmod(double x, double y) noexcept;
float  SCARLETT_MS_ABI HLE_fmodf(float x, float y) noexcept;
float  SCARLETT_MS_ABI HLE_ceilf(float x) noexcept;
float  SCARLETT_MS_ABI HLE_cbrtf(float x) noexcept;
float  SCARLETT_MS_ABI HLE_erff(float x) noexcept;
LONG   SCARLETT_MS_ABI HLE_lroundf(float x) noexcept;
double SCARLETT_MS_ABI HLE_modf(double x, double* iptr) noexcept;
float  SCARLETT_MS_ABI HLE_modff(float x, float* iptr) noexcept;

// --- UCRT Time (api-ms-win-crt-time-l1-1-0.dll) ---
int64_t  SCARLETT_MS_ABI HLE__time64(int64_t* timer) noexcept;
void     SCARLETT_MS_ABI HLE__ftime64(GuestTimeb64* tp) noexcept;
GuestTm* SCARLETT_MS_ABI HLE__gmtime64(const int64_t* timer) noexcept;
int      SCARLETT_MS_ABI HLE__gmtime64_s(GuestTm* buf, const int64_t* timer) noexcept;
int      SCARLETT_MS_ABI HLE__localtime64_s(GuestTm* buf, const int64_t* timer) noexcept;
int64_t  SCARLETT_MS_ABI HLE__mktime64(GuestTm* timeptr) noexcept;
int64_t  SCARLETT_MS_ABI HLE__mkgmtime64(GuestTm* timeptr) noexcept;
double   SCARLETT_MS_ABI HLE__difftime64(int64_t time1, int64_t time0) noexcept;
size_t   SCARLETT_MS_ABI HLE_strftime(char* str, size_t count, const char* format, const GuestTm* tp) noexcept;

// --- MSVCP140.dll Concurrency & Perf ---
void    SCARLETT_MS_ABI HLE__Mtx_init_in_situ(void* mtx, int type) noexcept;
int     SCARLETT_MS_ABI HLE__Mtx_lock(void* mtx) noexcept;
int     SCARLETT_MS_ABI HLE__Mtx_unlock(void* mtx) noexcept;
void    SCARLETT_MS_ABI HLE__Mtx_destroy_in_situ(void* mtx) noexcept;
int64_t SCARLETT_MS_ABI HLE__Query_perf_counter() noexcept;
int64_t SCARLETT_MS_ABI HLE__Query_perf_frequency() noexcept;
int64_t SCARLETT_MS_ABI HLE__Xtime_get_ticks() noexcept;

// --- MSVCP140.dll & VCRUNTIME140.dll Utilities / Throwers ---
uint32_t    SCARLETT_MS_ABI HLE_MSVCP_Random_device() noexcept;
const char* SCARLETT_MS_ABI HLE_MSVCP_Syserror_map(int err) noexcept;
int         SCARLETT_MS_ABI HLE_MSVCP_Winerror_map(int err) noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Xbad_alloc() noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Xlength_error(const char* msg) noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Xout_of_range(const char* msg) noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Xruntime_error(const char* msg) noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Xinvalid_argument(const char* msg) noexcept;
void        SCARLETT_MS_ABI HLE_MSVCP_Throw_C_error(int err) noexcept;
int         SCARLETT_MS_ABI HLE__purecall() noexcept;
using PurecallHandlerFn = void(SCARLETT_MS_ABI*)();
PurecallHandlerFn SCARLETT_MS_ABI HLE__set_purecall_handler(PurecallHandlerFn handler) noexcept;

// --- Win32 Debug, Error, File, Time, Locale, FormatMessage & VM Queries ---
struct alignas(8) GuestMemoryBasicInfo {
    void*     BaseAddress;
    void*     AllocationBase;
    uint32_t  AllocationProtect;
    uint16_t  PartitionId;
    uint16_t  ReservedPad;
    uint64_t  RegionSize;
    uint32_t  State;
    uint32_t  Protect;
    uint32_t  Type;
};
static_assert(sizeof(GuestMemoryBasicInfo) == 48);

BOOL     SCARLETT_MS_ABI HLE_IsDebuggerPresent() noexcept;
LONG     SCARLETT_MS_ABI HLE_UnhandledExceptionFilter(PEXCEPTION_POINTERS ExceptionInfo) noexcept;
BOOL     SCARLETT_MS_ABI HLE_TerminateProcess(HANDLE hProcess, uint32_t uExitCode) noexcept;
BOOL     SCARLETT_MS_ABI HLE_DeleteFileW(LPCWSTR lpFileName) noexcept;
BOOL     SCARLETT_MS_ABI HLE_FlushFileBuffers(HANDLE hFile) noexcept;
BOOL     SCARLETT_MS_ABI HLE_GetDiskFreeSpaceExW(LPCWSTR lpDirectoryName,
                                                   uint64_t* lpFreeBytesAvailableToCaller,
                                                   uint64_t* lpTotalNumberOfBytes,
                                                   uint64_t* lpTotalNumberOfFreeBytes) noexcept;
uint32_t SCARLETT_MS_ABI HLE_GetFileAttributesA(LPCSTR lpFileName) noexcept;
BOOL     SCARLETT_MS_ABI HLE_GetFileTime(HANDLE hFile, FILETIME* lpCreationTime,
                                           FILETIME* lpLastAccessTime, FILETIME* lpLastWriteTime) noexcept;
BOOL     SCARLETT_MS_ABI HLE_SetEndOfFile(HANDLE hFile) noexcept;
BOOL     SCARLETT_MS_ABI HLE_SetFileAttributesW(LPCWSTR lpFileName, uint32_t dwFileAttributes) noexcept;
BOOL     SCARLETT_MS_ABI HLE_SetFileTime(HANDLE hFile, const FILETIME* lpCreationTime,
                                           const FILETIME* lpLastAccessTime, const FILETIME* lpLastWriteTime) noexcept;
BOOL     SCARLETT_MS_ABI HLE_MoveFileExW(LPCWSTR lpExistingFileName, LPCWSTR lpNewFileName, uint32_t dwFlags) noexcept;
BOOL     SCARLETT_MS_ABI HLE_FileTimeToLocalFileTime(const FILETIME* lpFileTime, FILETIME* lpLocalFileTime) noexcept;
BOOL     SCARLETT_MS_ABI HLE_LocalFileTimeToFileTime(const FILETIME* lpLocalFileTime, FILETIME* lpFileTime) noexcept;
BOOL     SCARLETT_MS_ABI HLE_FileTimeToSystemTime(const FILETIME* lpFileTime, GuestSystemTime* lpSystemTime) noexcept;
BOOL     SCARLETT_MS_ABI HLE_SystemTimeToFileTime(const GuestSystemTime* lpSystemTime, FILETIME* lpFileTime) noexcept;
int      SCARLETT_MS_ABI HLE_GetUserDefaultLocaleName(LPWSTR lpLocaleName, int cchLocaleName) noexcept;
uint32_t SCARLETT_MS_ABI HLE_LocaleNameToLCID(LPCWSTR lpName, uint32_t dwFlags) noexcept;
uint32_t SCARLETT_MS_ABI HLE_FormatMessageA(uint32_t dwFlags, const void* lpSource, uint32_t dwMessageId,
                                              uint32_t dwLanguageId, char* lpBuffer, uint32_t nSize, void* Arguments) noexcept;
void*    SCARLETT_MS_ABI HLE_LocalFree(void* hMem) noexcept;
uint64_t SCARLETT_MS_ABI HLE_VirtualQueryEx(HANDLE hProcess, const void* lpAddress,
                                            GuestMemoryBasicInfo* lpBuffer, uint64_t dwLength) noexcept;

// --- UCRT Conversion, Ctype, String, Locale & Math Extensions ---
struct GuestLconv {
    char* decimal_point;
    char* thousands_sep;
    char* grouping;
    char* int_curr_symbol;
    char* currency_symbol;
    char* mon_decimal_point;
    char* mon_thousands_sep;
    char* mon_grouping;
    char* positive_sign;
    char* negative_sign;
    char  int_frac_digits;
    char  frac_digits;
    char  p_cs_precedes;
    char  p_sep_by_space;
    char  n_cs_precedes;
    char  n_sep_by_space;
    char  p_sign_posn;
    char  n_sign_posn;
};

int32_t     SCARLETT_MS_ABI HLE_atoi(const char* str) noexcept;
int64_t     SCARLETT_MS_ABI HLE_atoll(const char* str) noexcept;
double      SCARLETT_MS_ABI HLE_atof(const char* str) noexcept;
char*       SCARLETT_MS_ABI HLE__itoa(int32_t value, char* buffer, int radix) noexcept;
int32_t     SCARLETT_MS_ABI HLE_strtol(const char* str, char** endptr, int base) noexcept;
int64_t     SCARLETT_MS_ABI HLE_strtoll(const char* str, char** endptr, int base) noexcept;
uint32_t    SCARLETT_MS_ABI HLE_strtoul(const char* str, char** endptr, int base) noexcept;
uint64_t    SCARLETT_MS_ABI HLE_strtoull(const char* str, char** endptr, int base) noexcept;
int64_t     SCARLETT_MS_ABI HLE__strtoi64(const char* str, char** endptr, int base) noexcept;
uint64_t    SCARLETT_MS_ABI HLE__strtoui64(const char* str, char** endptr, int base) noexcept;
float       SCARLETT_MS_ABI HLE_strtof(const char* str, char** endptr) noexcept;
double      SCARLETT_MS_ABI HLE_strtod(const char* str, char** endptr) noexcept;
int         SCARLETT_MS_ABI HLE_isalnum(int c) noexcept;
int         SCARLETT_MS_ABI HLE_isalpha(int c) noexcept;
int         SCARLETT_MS_ABI HLE_isdigit(int c) noexcept;
int         SCARLETT_MS_ABI HLE_islower(int c) noexcept;
int         SCARLETT_MS_ABI HLE_isspace(int c) noexcept;
int         SCARLETT_MS_ABI HLE_isxdigit(int c) noexcept;
int         SCARLETT_MS_ABI HLE_tolower(int c) noexcept;
int         SCARLETT_MS_ABI HLE_toupper(int c) noexcept;
size_t      SCARLETT_MS_ABI HLE_strcspn(const char* str1, const char* str2) noexcept;
const char* SCARLETT_MS_ABI HLE_strpbrk(const char* str1, const char* str2) noexcept;
char*       SCARLETT_MS_ABI HLE_strtok(char* str, const char* delim) noexcept;
char*       SCARLETT_MS_ABI HLE_strtok_s(char* str, const char* delim, char** context) noexcept;
char*       SCARLETT_MS_ABI HLE_strncat(char* dst, const char* src, size_t count) noexcept;
int         SCARLETT_MS_ABI HLE__wcsnicmp(const char16_t* s1, const char16_t* s2, size_t count) noexcept;
int         SCARLETT_MS_ABI HLE__wcsicoll(const char16_t* s1, const char16_t* s2) noexcept;
GuestLconv* SCARLETT_MS_ABI HLE_localeconv() noexcept;
float       SCARLETT_MS_ABI HLE_nextafterf(float x, float y) noexcept;
float       SCARLETT_MS_ABI HLE_remainderf(float x, float y) noexcept;
float       SCARLETT_MS_ABI HLE_sinhf(float x) noexcept;
int16_t     SCARLETT_MS_ABI HLE__dtest(double* px) noexcept;
int16_t     SCARLETT_MS_ABI HLE__fdtest(float* px) noexcept;
int32_t     SCARLETT_MS_ABI HLE__fdsign(float x) noexcept;

// --- Stage 22 Win32 RTL, PSM, String, Loc, WER, ProcessThreads & Directory ---
void    SCARLETT_MS_ABI HLE_RtlCaptureContext(void* ContextRecord) noexcept;
void*   SCARLETT_MS_ABI HLE_RtlLookupFunctionEntry(uint64_t ControlPc, uint64_t* ImageBase, void* HistoryTable) noexcept;
void*   SCARLETT_MS_ABI HLE_RtlVirtualUnwind(DWORD HandlerType, uint64_t ImageBase, uint64_t ControlPc,
                                             void* FunctionEntry, void* ContextRecord, void** HandlerData,
                                             uint64_t* EstablisherFrame, void* ContextPointers) noexcept;
DWORD   SCARLETT_MS_ABI HLE_RegisterAppStateChangeNotification(void* Routine, void* Context, void** Registration) noexcept;
void    SCARLETT_MS_ABI HLE_UnregisterAppStateChangeNotification(void* Registration) noexcept;
DWORD   SCARLETT_MS_ABI HLE_RegisterAppConstrainedChangeNotification(void* Routine, void* Context, void** Registration) noexcept;
void    SCARLETT_MS_ABI HLE_UnregisterAppConstrainedChangeNotification(void* Registration) noexcept;
int     SCARLETT_MS_ABI HLE_lstrcmpW(LPCWSTR lpString1, LPCWSTR lpString2) noexcept;
int     SCARLETT_MS_ABI HLE_GetUserDefaultGeoName(LPWSTR geoName, int geoNameCount) noexcept;
HRESULT SCARLETT_MS_ABI HLE_WerRegisterFile(LPCWSTR pwzFile, int regFileType, DWORD dwFlags) noexcept;
BOOL    SCARLETT_MS_ABI HLE_SetProcessPriorityBoost(HANDLE hProcess, BOOL bDisablePriorityBoost) noexcept;
BOOL    SCARLETT_MS_ABI HLE_RemoveDirectoryW(LPCWSTR lpPathName) noexcept;

// --- Stage 22 VCRUNTIME140 / VCRUNTIME140_1 ---
int32_t SCARLETT_MS_ABI HLE___C_specific_handler(void*, void*, void*, void*) noexcept;
int32_t SCARLETT_MS_ABI HLE___CxxFrameHandler3(void*, uint64_t, void*, void*) noexcept;
int32_t SCARLETT_MS_ABI HLE___CxxFrameHandler4(void*, uint64_t, void*, void*) noexcept;
void    SCARLETT_MS_ABI HLE___std_exception_copy(const void* from, void* to) noexcept;
void    SCARLETT_MS_ABI HLE___std_exception_destroy(void* data) noexcept;
int     SCARLETT_MS_ABI HLE___std_type_info_compare(const void* lhs, const void* rhs) noexcept;
[[noreturn]] void SCARLETT_MS_ABI HLE___std_terminate() noexcept;
void**  SCARLETT_MS_ABI HLE___current_exception() noexcept;
void**  SCARLETT_MS_ABI HLE___current_exception_context() noexcept;
void    SCARLETT_MS_ABI HLE__CxxThrowException(void* pExceptionObject, void* pThrowInfo) noexcept;
void*   SCARLETT_MS_ABI HLE___RTDynamicCast(void* inptr, int32_t VfDelta, void* SrcType, void* TargetType, int32_t isReference) noexcept;
int     SCARLETT_MS_ABI HLE___intrinsic_setjmp(void* buf) noexcept;
[[noreturn]] void SCARLETT_MS_ABI HLE_longjmp(void* buf, int value) noexcept;

// --- Stage 22 UCRT File / Stdio / Stat ---
struct GuestStat64 {
    uint32_t st_dev;
    uint16_t st_ino;
    uint16_t st_mode;
    int16_t  st_nlink;
    int16_t  st_uid;
    int16_t  st_gid;
    uint16_t pad0;
    uint32_t st_rdev;
    uint32_t pad1;
    int64_t  st_size;
    int64_t  st_atime_sec;
    int64_t  st_mtime_sec;
    int64_t  st_ctime_sec;
};
static_assert(sizeof(GuestStat64) == 56);

std::FILE* SCARLETT_MS_ABI HLE_fopen(const char* filename, const char* mode) noexcept;
std::FILE* SCARLETT_MS_ABI HLE__wfopen(const char16_t* filename, const char16_t* mode) noexcept;
size_t     SCARLETT_MS_ABI HLE_fread(void* buffer, size_t size, size_t count, std::FILE* stream) noexcept;
size_t     SCARLETT_MS_ABI HLE_fwrite(const void* buffer, size_t size, size_t count, std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_fseek(std::FILE* stream, int32_t offset, int origin) noexcept;
int        SCARLETT_MS_ABI HLE__fseeki64(std::FILE* stream, int64_t offset, int origin) noexcept;
int32_t    SCARLETT_MS_ABI HLE_ftell(std::FILE* stream) noexcept;
int64_t    SCARLETT_MS_ABI HLE__ftelli64(std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_fgetpos(std::FILE* stream, int64_t* pos) noexcept;
int        SCARLETT_MS_ABI HLE_fsetpos(std::FILE* stream, const int64_t* pos) noexcept;
int        SCARLETT_MS_ABI HLE_fflush(std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_fclose(std::FILE* stream) noexcept;
void       SCARLETT_MS_ABI HLE_rewind(std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_setvbuf(std::FILE* stream, char* buffer, int mode, size_t size) noexcept;
int        SCARLETT_MS_ABI HLE_fgetc(std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_fputc(int ch, std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE_ungetc(int ch, std::FILE* stream) noexcept;
void       SCARLETT_MS_ABI HLE__lock_file(std::FILE* stream) noexcept;
void       SCARLETT_MS_ABI HLE__unlock_file(std::FILE* stream) noexcept;
int        SCARLETT_MS_ABI HLE__wstat64(const char16_t* path, GuestStat64* buffer) noexcept;
int        SCARLETT_MS_ABI HLE_remove(const char* pathname) noexcept;
int        SCARLETT_MS_ABI HLE___stdio_common_vsscanf(uint64_t options, const char* buffer, size_t bufferCount,
                                                      const char* format, void* locale, const uint64_t* arglist) noexcept;
int        SCARLETT_MS_ABI HLE___stdio_common_vswscanf(uint64_t options, const char16_t* buffer, size_t bufferCount,
                                                       const char16_t* format, void* locale, const uint64_t* arglist) noexcept;
int        SCARLETT_MS_ABI HLE___stdio_common_vfwprintf(uint64_t options, std::FILE* stream, const char16_t* format,
                                                        void* locale, const uint64_t* arglist) noexcept;

// --- Stage 22 MSVCP140.dll Locale / Facet / Iostream ---
void*   SCARLETT_MS_ABI HLE_MSVCP_Locale_Init(bool doInit) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_Locale_Getgloballocale() noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_Locimp_Makeloc(const void* lobj, int cat, void* ptrimp, const void* ploc) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_Locimp_New_Locimp(bool transparent) noexcept;
const void* SCARLETT_MS_ABI HLE_MSVCP_Locale_classic() noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_Locinfo_Ctor(void* self, const char* locname) noexcept;
void    SCARLETT_MS_ABI HLE_MSVCP_Locinfo_Dtor(void* self) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_Lockit_Ctor(void* self, int kind) noexcept;
void    SCARLETT_MS_ABI HLE_MSVCP_Lockit_Dtor(void* self) noexcept;
size_t  SCARLETT_MS_ABI HLE_MSVCP_CtypeW_Getcat(const void** pf, const void* ploc) noexcept;
size_t  SCARLETT_MS_ABI HLE_MSVCP_Codecvt_Getcat(const void** pf, const void* ploc) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_ObjCtor(void* self) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_ObjCtorArg1(void* self, void* arg1) noexcept;
void*   SCARLETT_MS_ABI HLE_MSVCP_ObjCtorArg2(void* self, void* arg1, int arg2) noexcept;
void    SCARLETT_MS_ABI HLE_MSVCP_ObjDtor(void* self) noexcept;
void    SCARLETT_MS_ABI HLE_MSVCP_VoidOp(void* self) noexcept;
void    SCARLETT_MS_ABI HLE_MSVCP_IosClear(void* self, int state, bool reraise) noexcept;
int32_t SCARLETT_MS_ABI HLE_MSVCP_StreambufSputc(void* self, char ch) noexcept;
int64_t SCARLETT_MS_ABI HLE_MSVCP_StreambufSputn(void* self, const char* ptr, int64_t count) noexcept;
int64_t SCARLETT_MS_ABI HLE_MSVCP_StreambufShowmanyc(void* self) noexcept;

// --- Stage 24 Lazy Demand-Paged VMEM & Commit Budget Guard ---
uint64_t GetMaxCommitBudgetBytes() noexcept;
uint64_t QueryHostCommittedBytes() noexcept;
bool     TryReserveCommitBudget(size_t bytes) noexcept;
void     ReleaseCommitBudget(size_t bytes) noexcept;
void*    GuestVirtualAllocLazy(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) noexcept;
BOOL     GuestVirtualFreeLazy(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType) noexcept;

} // namespace scarlett::kernelx
