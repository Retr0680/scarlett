#include "scarlett/win32_compat.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/registry_spoof.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/security.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/spatial_audio.hpp"
#include "scarlett/xgr/acp_audio_hle.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include <cctype>
#include <string_view>

namespace scarlett::kernelx {

HRESULT SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient);

struct ExportEntry {
    std::string_view module_name;
    std::string_view function_name;
    void*            hle_func_ptr;
};

static const ExportEntry kMasterExports[] = {
    // --- kernelx.dll (Core OS, Unified Memory, VFS, Registry, File I/O) ---
    {"kernelx.dll", "GetConsoleType",            reinterpret_cast<void*>(&HLE_GetConsoleType)},
    {"kernelx.dll", "XSystemGetDeviceType",      reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
    {"kernelx.dll", "XMemAllocDefault",          reinterpret_cast<void*>(&HLE_XMemAllocDefault)},
    {"kernelx.dll", "XMemFreeDefault",           reinterpret_cast<void*>(&HLE_XMemFreeDefault)},
    {"kernelx.dll", "VirtualAlloc",              reinterpret_cast<void*>(&HLE_VirtualAlloc)},
    {"kernelx.dll", "VirtualFree",               reinterpret_cast<void*>(&HLE_VirtualFree)},
    {"kernelx.dll", "MapTitlePhysicalPages",     reinterpret_cast<void*>(&HLE_MapTitlePhysicalPages)},
    {"kernelx.dll", "QueryPerformanceCounter",   reinterpret_cast<void*>(&HLE_QueryPerformanceCounter)},
    {"kernelx.dll", "QueryPerformanceFrequency", reinterpret_cast<void*>(&HLE_QueryPerformanceFrequency)},
    {"kernelx.dll", "OutputDebugStringA",        reinterpret_cast<void*>(&HLE_OutputDebugStringA)},
    {"kernelx.dll", "RegOpenKeyExW",             reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
    {"kernelx.dll", "RegOpenKeyW",               reinterpret_cast<void*>(&HLE_RegOpenKeyW)},
    {"kernelx.dll", "RegQueryValueExW",          reinterpret_cast<void*>(&HLE_RegQueryValueExW)},
    {"kernelx.dll", "RegCloseKey",               reinterpret_cast<void*>(&HLE_RegCloseKey)},
    {"advapi32.dll","RegOpenKeyExW",             reinterpret_cast<void*>(&HLE_RegOpenKeyExW)},
    {"advapi32.dll","RegOpenKeyW",               reinterpret_cast<void*>(&HLE_RegOpenKeyW)},
    {"advapi32.dll","RegQueryValueExW",          reinterpret_cast<void*>(&HLE_RegQueryValueExW)},
    {"advapi32.dll","RegCloseKey",               reinterpret_cast<void*>(&HLE_RegCloseKey)},
    {"kernelx.dll", "CreateFileW",               reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW)},
    {"kernelx.dll", "CreateFile2",               reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFile2)},
    {"kernelx.dll", "GetFileAttributesExW",      reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileAttributesExW)},
    {"kernelx.dll", "GetFileAttributesW",        reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW)},
    {"kernelx.dll", "GetFileSizeEx",             reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileSizeEx)},
    {"kernelx.dll", "SetFilePointerEx",          reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_SetFilePointerEx)},
    {"kernelx.dll", "FindFirstFileW",            reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindFirstFileW)},
    {"kernelx.dll", "FindNextFileW",             reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindNextFileW)},
    {"kernelx.dll", "FindClose",                 reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_FindClose)},
    {"kernelx.dll", "CreateDirectoryW",          reinterpret_cast<void*>(&::CreateDirectoryW)},
    {"kernelx.dll", "WriteFile",                 reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_WriteFile)},
    {"kernelx.dll", "ReadFile",                  reinterpret_cast<void*>(&scarlett::xstorage::VirtualVolumeRouter::HLE_ReadFile)},
    {"kernelx.dll", "CloseHandle",               reinterpret_cast<void*>(&HLE_CloseHandle)},
    {"kernelx.dll", "CreateThread",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_CreateThread)},
    {"kernelx.dll", "GetExitCodeThread",         reinterpret_cast<void*>(&HLE_GetExitCodeThread)},
    {"kernelx.dll", "ResumeThread",              reinterpret_cast<void*>(&HLE_ResumeThread)},
    {"kernelx.dll", "SuspendThread",             reinterpret_cast<void*>(&HLE_SuspendThread)},
    {"kernelx.dll", "OpenThread",                reinterpret_cast<void*>(&HLE_OpenThread)},
    {"kernelx.dll", "GetThreadPriority",         reinterpret_cast<void*>(&HLE_GetThreadPriority)},
    {"kernelx.dll", "SetThreadPriority",         reinterpret_cast<void*>(&HLE_SetThreadPriority)},
    {"kernelx.dll", "GetThreadGroupAffinity",    reinterpret_cast<void*>(&HLE_GetThreadGroupAffinity)},
    {"kernelx.dll", "SetThreadGroupAffinity",    reinterpret_cast<void*>(&HLE_SetThreadGroupAffinity)},
    {"kernelx.dll", "CreateEventA",              reinterpret_cast<void*>(&HLE_CreateEventA)},
    {"kernel32.dll","CreateEventA",              reinterpret_cast<void*>(&HLE_CreateEventA)},
    {"api-ms-win-core-synch-l1-1-0.dll", "CreateEventA", reinterpret_cast<void*>(&HLE_CreateEventA)},
    {"api-ms-win-core-synch-l1-1-0.dll", "CreateEventW", reinterpret_cast<void*>(&HLE_CreateEventW)},
    {"kernelx.dll", "CreateEventW",              reinterpret_cast<void*>(&HLE_CreateEventW)},
    {"kernelx.dll", "SetEvent",                  reinterpret_cast<void*>(&HLE_SetEvent)},
    {"kernelx.dll", "ResetEvent",                reinterpret_cast<void*>(&HLE_ResetEvent)},
    {"kernelx.dll", "WaitForSingleObject",       reinterpret_cast<void*>(&HLE_WaitForSingleObject)},
    {"kernelx.dll", "WaitForSingleObjectEx",     reinterpret_cast<void*>(&HLE_WaitForSingleObjectEx)},
    {"kernelx.dll", "WaitForMultipleObjects",    reinterpret_cast<void*>(&HLE_WaitForMultipleObjects)},
    {"kernelx.dll", "InitializeCriticalSection", reinterpret_cast<void*>(&HLE_InitializeCriticalSection)},
    {"kernelx.dll", "InitializeCriticalSectionAndSpinCount", reinterpret_cast<void*>(&HLE_InitializeCriticalSectionAndSpinCount)},
    {"kernelx.dll", "EnterCriticalSection",      reinterpret_cast<void*>(&HLE_EnterCriticalSection)},
    {"kernelx.dll", "TryEnterCriticalSection",   reinterpret_cast<void*>(&HLE_TryEnterCriticalSection)},
    {"kernelx.dll", "LeaveCriticalSection",      reinterpret_cast<void*>(&HLE_LeaveCriticalSection)},
    {"kernelx.dll", "DeleteCriticalSection",     reinterpret_cast<void*>(&HLE_DeleteCriticalSection)},
    {"kernelx.dll", "GetModuleHandleA",          reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetModuleHandleA)},
    {"kernelx.dll", "GetModuleHandleW",          reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetModuleHandleW)},
    {"kernelx.dll", "LoadLibraryA",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_LoadLibraryA)},
    {"kernelx.dll", "LoadLibraryW",              reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_LoadLibraryW)},
    {"kernelx.dll", "GetProcAddress",            reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_GetProcAddress)},
    {"kernelx.dll", "RtlAddVectoredExceptionHandler",    reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RtlAddVectoredExceptionHandler)},
    {"kernelx.dll", "RtlRemoveVectoredExceptionHandler", reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RtlRemoveVectoredExceptionHandler)},
    {"kernelx.dll", "SetUnhandledExceptionFilter",       reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_SetUnhandledExceptionFilter)},
    {"kernelx.dll", "RaiseException",                    reinterpret_cast<void*>(&scarlett::cpu::HleMsAbi_RaiseException)},
    {"kernelx.dll", "GetCurrentProcess",                 reinterpret_cast<void*>(&HLE_GetCurrentProcess)},
    {"kernelx.dll", "GetCurrentProcessId",               reinterpret_cast<void*>(&HLE_GetCurrentProcessId)},
    {"kernelx.dll", "GetCurrentThreadId",                reinterpret_cast<void*>(&HLE_GetCurrentThreadId)},
    {"kernelx.dll", "GetStartupInfoW",                   reinterpret_cast<void*>(&HLE_GetStartupInfoW)},
    {"kernelx.dll", "GetCommandLineA",                   reinterpret_cast<void*>(&HLE_GetCommandLineA)},
    {"kernelx.dll", "GetModuleFileNameA",                reinterpret_cast<void*>(&HLE_GetModuleFileNameA)},
    {"kernelx.dll", "GetModuleFileNameW",                reinterpret_cast<void*>(&HLE_GetModuleFileNameW)},
    {"kernelx.dll", "LoadLibraryExA",                    reinterpret_cast<void*>(&HLE_LoadLibraryExA)},
    {"kernelx.dll", "LoadLibraryExW",                    reinterpret_cast<void*>(&HLE_LoadLibraryExW)},
    {"kernel32.dll","LoadLibraryExA",                    reinterpret_cast<void*>(&HLE_LoadLibraryExA)},
    {"kernel32.dll","LoadLibraryExW",                    reinterpret_cast<void*>(&HLE_LoadLibraryExW)},
    {"api-ms-win-core-libraryloader-l1-2-0.dll", "LoadLibraryExA", reinterpret_cast<void*>(&HLE_LoadLibraryExA)},
    {"api-ms-win-core-libraryloader-l1-2-0.dll", "LoadLibraryExW", reinterpret_cast<void*>(&HLE_LoadLibraryExW)},
    {"api-ms-win-core-libraryloader-l1-1-0.dll", "LoadLibraryExA", reinterpret_cast<void*>(&HLE_LoadLibraryExA)},
    {"api-ms-win-core-libraryloader-l1-1-0.dll", "LoadLibraryExW", reinterpret_cast<void*>(&HLE_LoadLibraryExW)},
    {"kernelx.dll", "GetSystemTimeAsFileTime",           reinterpret_cast<void*>(&HLE_GetSystemTimeAsFileTime)},
    {"kernelx.dll", "GetSystemTimePreciseAsFileTime",    reinterpret_cast<void*>(&HLE_GetSystemTimePreciseAsFileTime)},
    {"kernelx.dll", "GetTickCount64",                    reinterpret_cast<void*>(&HLE_GetTickCount64)},
    {"kernelx.dll", "GlobalMemoryStatusEx",              reinterpret_cast<void*>(&HLE_GlobalMemoryStatusEx)},
    {"kernelx.dll", "GetLogicalProcessorInformation",    reinterpret_cast<void*>(&HLE_GetLogicalProcessorInformation)},
    {"kernelx.dll", "IsProcessorFeaturePresent",         reinterpret_cast<void*>(&HLE_IsProcessorFeaturePresent)},
    {"kernelx.dll", "GetLastError",                      reinterpret_cast<void*>(&HLE_GetLastError)},
    {"kernelx.dll", "SetLastError",                      reinterpret_cast<void*>(&HLE_SetLastError)},
    {"kernelx.dll", "InitializeSListHead",               reinterpret_cast<void*>(&HLE_InitializeSListHead)},
    {"kernelx.dll", "AcquireSRWLockExclusive",           reinterpret_cast<void*>(&HLE_AcquireSRWLockExclusive)},
    {"kernelx.dll", "ReleaseSRWLockExclusive",           reinterpret_cast<void*>(&HLE_ReleaseSRWLockExclusive)},
    {"kernelx.dll", "CreateSemaphoreW",                  reinterpret_cast<void*>(&HLE_CreateSemaphoreW)},
    {"kernelx.dll", "CreateSemaphoreExW",                reinterpret_cast<void*>(&HLE_CreateSemaphoreExW)},
    {"kernelx.dll", "ReleaseSemaphore",                  reinterpret_cast<void*>(&HLE_ReleaseSemaphore)},
    {"kernelx.dll", "CreateMutexA",                      reinterpret_cast<void*>(&HLE_CreateMutexA)},
    {"kernelx.dll", "ReleaseMutex",                      reinterpret_cast<void*>(&HLE_ReleaseMutex)},
    {"kernelx.dll", "MultiByteToWideChar",               reinterpret_cast<void*>(&HLE_MultiByteToWideChar)},
    {"kernelx.dll", "WideCharToMultiByte",               reinterpret_cast<void*>(&HLE_WideCharToMultiByte)},
    {"kernelx.dll", "Sleep",                             reinterpret_cast<void*>(&HLE_Sleep)},
    {"kernelx.dll", "GetCurrentThreadStackLimits",       reinterpret_cast<void*>(&HLE_GetCurrentThreadStackLimits)},
    {"kernelx.dll", "GetSystemTime",                     reinterpret_cast<void*>(&HLE_GetSystemTime)},
    {"kernelx.dll", "GetLocalTime",                      reinterpret_cast<void*>(&HLE_GetLocalTime)},
    {"kernelx.dll", "GetProcessId",                      reinterpret_cast<void*>(&HLE_GetProcessId)},
    {"kernelx.dll", "FreeLibrary",                       reinterpret_cast<void*>(&HLE_FreeLibrary)},

    // --- bcrypt.dll ---
    {"bcrypt.dll", "BCryptOpenAlgorithmProvider",  reinterpret_cast<void*>(&HLE_BCryptOpenAlgorithmProvider)},
    {"bcrypt.dll", "BCryptGenRandom",              reinterpret_cast<void*>(&HLE_BCryptGenRandom)},
    {"bcrypt.dll", "BCryptCloseAlgorithmProvider", reinterpret_cast<void*>(&HLE_BCryptCloseAlgorithmProvider)},

    // --- xmem.dll ---
    {"xmem.dll", "XMemAlloc",                    reinterpret_cast<void*>(&HLE_XMemAlloc)},
    {"xmem.dll", "XMemFree",                     reinterpret_cast<void*>(&HLE_XMemFree)},
    {"xmem.dll", "XMemVirtualAlloc",             reinterpret_cast<void*>(&HLE_XMemVirtualAlloc)},
    {"xmem.dll", "XMemAllocatePhysicalPages",    reinterpret_cast<void*>(&HLE_XMemAllocatePhysicalPages)},
    {"xmem.dll", "XMemMapPhysicalPages",         reinterpret_cast<void*>(&HLE_XMemMapPhysicalPages)},
    {"xmem.dll", "XMemMapPhysicalPagesScatter",  reinterpret_cast<void*>(&HLE_XMemMapPhysicalPagesScatter)},
    {"xmem.dll", "XMemFreePhysicalPages",        reinterpret_cast<void*>(&HLE_XMemFreePhysicalPages)},
    {"xmem.dll", "XMemGetWorkingSetStatistics",  reinterpret_cast<void*>(&HLE_XMemGetWorkingSetStatistics)},
    {"xmem.dll", "XMemIsToolsMemAvailable",      reinterpret_cast<void*>(&HLE_XMemIsToolsMemAvailable)},
    {"xmem.dll", "XMemTransferMemory",           reinterpret_cast<void*>(&HLE_XMemTransferMemory)},

    // --- api-ms-win-crt-runtime-l1-1-0.dll (UCRT Startup & Args) ---
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initterm",                              reinterpret_cast<void*>(&HLE__initterm)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initterm_e",                            reinterpret_cast<void*>(&HLE__initterm_e)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__p___argc",                             reinterpret_cast<void*>(&HLE___p___argc)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__p___argv",                             reinterpret_cast<void*>(&HLE___p___argv)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_get_narrow_winmain_command_line",       reinterpret_cast<void*>(&HLE__get_narrow_winmain_command_line)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initialize_narrow_environment",         reinterpret_cast<void*>(&HLE__initialize_narrow_environment)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_configure_narrow_argv",                 reinterpret_cast<void*>(&HLE__configure_narrow_argv)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_initialize_onexit_table",               reinterpret_cast<void*>(&HLE__initialize_onexit_table)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_register_onexit_function",              reinterpret_cast<void*>(&HLE__register_onexit_function)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_crt_atexit",                            reinterpret_cast<void*>(&HLE__crt_atexit)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_register_thread_local_exe_atexit_callback", reinterpret_cast<void*>(&HLE__register_thread_local_exe_atexit_callback)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_set_app_type",                          reinterpret_cast<void*>(&HLE__set_app_type)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_seh_filter_exe",                        reinterpret_cast<void*>(&HLE__seh_filter_exe)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_errno",                                 reinterpret_cast<void*>(&HLE__errno)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_get_errno",                             reinterpret_cast<void*>(&HLE__get_errno)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_set_errno",                             reinterpret_cast<void*>(&HLE__set_errno)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__acrt_iob_func",                        reinterpret_cast<void*>(&HLE___acrt_iob_func)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "__p__commode",                           reinterpret_cast<void*>(&HLE___p__commode)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_set_fmode",                             reinterpret_cast<void*>(&HLE__set_fmode)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_set_new_mode",                          reinterpret_cast<void*>(&HLE__set_new_mode)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_configthreadlocale",                    reinterpret_cast<void*>(&HLE__configthreadlocale)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "exit",                                   reinterpret_cast<void*>(&HLE_exit)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_exit",                                  reinterpret_cast<void*>(&HLE__exit)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_cexit",                                 reinterpret_cast<void*>(&HLE__cexit)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "_c_exit",                                reinterpret_cast<void*>(&HLE__c_exit)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "abort",                                  reinterpret_cast<void*>(&HLE_abort)},
    {"api-ms-win-crt-runtime-l1-1-0.dll", "terminate",                              reinterpret_cast<void*>(&HLE_terminate)},

    // --- api-ms-win-crt-heap-l1-1-0.dll / VCRUNTIME140.dll / api-ms-win-crt-string-l1-1-0.dll ---
    {"api-ms-win-crt-heap-l1-1-0.dll",   "malloc",   reinterpret_cast<void*>(&HLE_malloc)},
    {"api-ms-win-crt-heap-l1-1-0.dll",   "calloc",   reinterpret_cast<void*>(&HLE_calloc)},
    {"api-ms-win-crt-heap-l1-1-0.dll",   "realloc",  reinterpret_cast<void*>(&HLE_realloc)},
    {"api-ms-win-crt-heap-l1-1-0.dll",   "free",     reinterpret_cast<void*>(&HLE_free)},
    {"vcruntime140.dll",                 "memcpy",   reinterpret_cast<void*>(&HLE_memcpy)},
    {"vcruntime140.dll",                 "memmove",  reinterpret_cast<void*>(&HLE_memmove)},
    {"vcruntime140.dll",                 "memset",   reinterpret_cast<void*>(&HLE_memset)},
    {"vcruntime140.dll",                 "memcmp",   reinterpret_cast<void*>(&HLE_memcmp)},
    {"vcruntime140.dll",                 "memchr",   reinterpret_cast<void*>(&HLE_memchr)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strlen",   reinterpret_cast<void*>(&HLE_strlen)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcmp",   reinterpret_cast<void*>(&HLE_strcmp)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncmp",  reinterpret_cast<void*>(&HLE_strncmp)},
    {"api-ms-win-crt-string-l1-1-0.dll", "_stricmp", reinterpret_cast<void*>(&HLE__stricmp)},
    {"api-ms-win-crt-string-l1-1-0.dll", "_strnicmp",reinterpret_cast<void*>(&HLE__strnicmp)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcpy",   reinterpret_cast<void*>(&HLE_strcpy)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcpy_s", reinterpret_cast<void*>(&HLE_strcpy_s)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncpy",  reinterpret_cast<void*>(&HLE_strncpy)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strncpy_s",reinterpret_cast<void*>(&HLE_strncpy_s)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcat",   reinterpret_cast<void*>(&HLE_strcat)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strcat_s", reinterpret_cast<void*>(&HLE_strcat_s)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strchr",   reinterpret_cast<void*>(&HLE_strchr)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strrchr",  reinterpret_cast<void*>(&HLE_strrchr)},
    {"api-ms-win-crt-string-l1-1-0.dll", "strstr",   reinterpret_cast<void*>(&HLE_strstr)},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcslen",   reinterpret_cast<void*>(&HLE_wcslen)},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcscmp",   reinterpret_cast<void*>(&HLE_wcscmp)},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcsncpy",  reinterpret_cast<void*>(&HLE_wcsncpy)},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcscat_s", reinterpret_cast<void*>(&HLE_wcscat_s)},
    {"api-ms-win-crt-string-l1-1-0.dll", "wcsrchr",  reinterpret_cast<void*>(&HLE_wcsrchr)},
    {"api-ms-win-crt-utility-l1-1-0.dll","qsort",    reinterpret_cast<void*>(&HLE_qsort)},
    {"api-ms-win-crt-utility-l1-1-0.dll","bsearch",  reinterpret_cast<void*>(&HLE_bsearch)},
    {"api-ms-win-crt-utility-l1-1-0.dll","rand",     reinterpret_cast<void*>(&HLE_rand)},
    {"api-ms-win-crt-utility-l1-1-0.dll","srand",    reinterpret_cast<void*>(&HLE_srand)},

    // --- api-ms-win-crt-stdio-l1-1-0.dll ---
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsprintf",    reinterpret_cast<void*>(&HLE___stdio_common_vsprintf)},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsprintf_s",  reinterpret_cast<void*>(&HLE___stdio_common_vsprintf_s)},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsnwprintf_s",reinterpret_cast<void*>(&HLE___stdio_common_vsnwprintf_s)},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswprintf",   reinterpret_cast<void*>(&HLE___stdio_common_vswprintf)},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vswprintf_s", reinterpret_cast<void*>(&HLE___stdio_common_vswprintf_s)},
    {"api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vfprintf",    reinterpret_cast<void*>(&HLE___stdio_common_vfprintf)},

    // --- api-ms-win-crt-math-l1-1-0.dll ---
    {"api-ms-win-crt-math-l1-1-0.dll", "sin",     reinterpret_cast<void*>(&HLE_sin)},
    {"api-ms-win-crt-math-l1-1-0.dll", "sinf",    reinterpret_cast<void*>(&HLE_sinf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "cos",     reinterpret_cast<void*>(&HLE_cos)},
    {"api-ms-win-crt-math-l1-1-0.dll", "cosf",    reinterpret_cast<void*>(&HLE_cosf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "tan",     reinterpret_cast<void*>(&HLE_tan)},
    {"api-ms-win-crt-math-l1-1-0.dll", "tanf",    reinterpret_cast<void*>(&HLE_tanf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "asin",    reinterpret_cast<void*>(&HLE_asin)},
    {"api-ms-win-crt-math-l1-1-0.dll", "asinf",   reinterpret_cast<void*>(&HLE_asinf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "acos",    reinterpret_cast<void*>(&HLE_acos)},
    {"api-ms-win-crt-math-l1-1-0.dll", "acosf",   reinterpret_cast<void*>(&HLE_acosf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "atan",    reinterpret_cast<void*>(&HLE_atan)},
    {"api-ms-win-crt-math-l1-1-0.dll", "atanf",   reinterpret_cast<void*>(&HLE_atanf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "atan2",   reinterpret_cast<void*>(&HLE_atan2)},
    {"api-ms-win-crt-math-l1-1-0.dll", "atan2f",  reinterpret_cast<void*>(&HLE_atan2f)},
    {"api-ms-win-crt-math-l1-1-0.dll", "exp",     reinterpret_cast<void*>(&HLE_exp)},
    {"api-ms-win-crt-math-l1-1-0.dll", "expf",    reinterpret_cast<void*>(&HLE_expf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "exp2",    reinterpret_cast<void*>(&HLE_exp2)},
    {"api-ms-win-crt-math-l1-1-0.dll", "exp2f",   reinterpret_cast<void*>(&HLE_exp2f)},
    {"api-ms-win-crt-math-l1-1-0.dll", "log",     reinterpret_cast<void*>(&HLE_log)},
    {"api-ms-win-crt-math-l1-1-0.dll", "logf",    reinterpret_cast<void*>(&HLE_logf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "log2",    reinterpret_cast<void*>(&HLE_log2)},
    {"api-ms-win-crt-math-l1-1-0.dll", "log2f",   reinterpret_cast<void*>(&HLE_log2f)},
    {"api-ms-win-crt-math-l1-1-0.dll", "log10f",  reinterpret_cast<void*>(&HLE_log10f)},
    {"api-ms-win-crt-math-l1-1-0.dll", "pow",     reinterpret_cast<void*>(&HLE_pow)},
    {"api-ms-win-crt-math-l1-1-0.dll", "powf",    reinterpret_cast<void*>(&HLE_powf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "fmod",    reinterpret_cast<void*>(&HLE_fmod)},
    {"api-ms-win-crt-math-l1-1-0.dll", "fmodf",   reinterpret_cast<void*>(&HLE_fmodf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "ceilf",   reinterpret_cast<void*>(&HLE_ceilf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "cbrtf",   reinterpret_cast<void*>(&HLE_cbrtf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "erff",    reinterpret_cast<void*>(&HLE_erff)},
    {"api-ms-win-crt-math-l1-1-0.dll", "lroundf", reinterpret_cast<void*>(&HLE_lroundf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "modf",    reinterpret_cast<void*>(&HLE_modf)},
    {"api-ms-win-crt-math-l1-1-0.dll", "modff",   reinterpret_cast<void*>(&HLE_modff)},

    // --- api-ms-win-crt-time-l1-1-0.dll ---
    {"api-ms-win-crt-time-l1-1-0.dll", "_time64",        reinterpret_cast<void*>(&HLE__time64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_ftime64",       reinterpret_cast<void*>(&HLE__ftime64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_gmtime64",      reinterpret_cast<void*>(&HLE__gmtime64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_gmtime64_s",    reinterpret_cast<void*>(&HLE__gmtime64_s)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_localtime64_s", reinterpret_cast<void*>(&HLE__localtime64_s)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_mktime64",      reinterpret_cast<void*>(&HLE__mktime64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_mkgmtime64",    reinterpret_cast<void*>(&HLE__mkgmtime64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "_difftime64",    reinterpret_cast<void*>(&HLE__difftime64)},
    {"api-ms-win-crt-time-l1-1-0.dll", "strftime",       reinterpret_cast<void*>(&HLE_strftime)},

    // --- MSVCP140.dll ---
    {"msvcp140.dll", "_Mtx_init_in_situ",    reinterpret_cast<void*>(&HLE__Mtx_init_in_situ)},
    {"msvcp140.dll", "_Mtx_lock",            reinterpret_cast<void*>(&HLE__Mtx_lock)},
    {"msvcp140.dll", "_Mtx_unlock",          reinterpret_cast<void*>(&HLE__Mtx_unlock)},
    {"msvcp140.dll", "_Mtx_destroy_in_situ", reinterpret_cast<void*>(&HLE__Mtx_destroy_in_situ)},
    {"msvcp140.dll", "_Query_perf_counter",  reinterpret_cast<void*>(&HLE__Query_perf_counter)},
    {"msvcp140.dll", "_Query_perf_frequency",reinterpret_cast<void*>(&HLE__Query_perf_frequency)},
    {"msvcp140.dll", "_Xtime_get_ticks",     reinterpret_cast<void*>(&HLE__Xtime_get_ticks)},

    // --- xgameruntime.dll (XGameRuntime, XTaskQueue, XAsync, XUser, XStore, XGameSave) ---
    {"xgameruntime.dll", "XGameRuntimeInitialize",               reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeInitialize)},
    {"xgameruntime.dll", "XGameRuntimeInitializeWithOptions",    reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeInitializeWithOptions)},
    {"xgameruntime.dll", "XGameRuntimeUninitialize",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeUninitialize)},
    {"kernelx.dll",      "XGameRuntimeInitialize",               reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeInitialize)},
    {"kernelx.dll",      "XGameRuntimeInitializeWithOptions",    reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeInitializeWithOptions)},
    {"kernelx.dll",      "XGameRuntimeUninitialize",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameRuntimeUninitialize)},
    {"xgameruntime.dll", "XTaskQueueCreate",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueCreate)},
    {"xgameruntime.dll", "XTaskQueueCloseHandle",                reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueCloseHandle)},
    {"xgameruntime.dll", "XTaskQueueSubmitCallback",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueSubmitCallback)},
    {"xgameruntime.dll", "XTaskQueueDispatch",                   reinterpret_cast<void*>(&scarlett::xgr::HLE_XTaskQueueDispatch)},
    {"xgameruntime.dll", "XAsyncGetStatus",                      reinterpret_cast<void*>(&scarlett::xgr::HLE_XAsyncGetStatus)},
    {"xgameruntime.dll", "XAsyncGetResult",                      reinterpret_cast<void*>(&scarlett::xgr::HLE_XAsyncGetResult)},
    {"xgameruntime.dll", "XUserAddAsync",                        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserAddAsync)},
    {"xgameruntime.dll", "XUserAddResult",                       reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserAddResult)},
    {"xgameruntime.dll", "XUserCloseHandle",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserCloseHandle)},
    {"xgameruntime.dll", "XUserDuplicateHandle",                 reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserDuplicateHandle)},
    {"xgameruntime.dll", "XUserGetId",                           reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetId)},
    {"xgameruntime.dll", "XUserGetState",                        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetState)},
    {"xgameruntime.dll", "XUserGetGamertag",                     reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetGamertag)},
    {"xgameruntime.dll", "XUserCheckPrivilege",                  reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserCheckPrivilege)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Async",         reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Async)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16GetResultSize", reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16GetResultSize)},
    {"xgameruntime.dll", "XUserGetTokenAndSignatureUtf16Result",        reinterpret_cast<void*>(&scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Result)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseAsync",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XStoreQueryGameLicenseAsync)},
    {"xgameruntime.dll", "XStoreQueryGameLicenseResult",         reinterpret_cast<void*>(&scarlett::xgr::HLE_XStoreQueryGameLicenseResult)},
    {"xgameruntime.dll", "XGameSaveInitializeProvider",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProvider)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderAsync",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProviderAsync)},
    {"xgameruntime.dll", "XGameSaveInitializeProviderResult",    reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveInitializeProviderResult)},
    {"xgameruntime.dll", "XGameSaveCloseProvider",               reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseProvider)},
    {"xgameruntime.dll", "XGameSaveGetRemainingQuotaAsync",      reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveGetRemainingQuotaAsync)},
    {"xgameruntime.dll", "XGameSaveGetRemainingQuotaResult",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveGetRemainingQuotaResult)},
    {"xgameruntime.dll", "XGameSaveCreateContainer",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCreateContainer)},
    {"xgameruntime.dll", "XGameSaveCloseContainer",              reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseContainer)},
    {"xgameruntime.dll", "XGameSaveDeleteContainerAsync",        reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveDeleteContainerAsync)},
    {"xgameruntime.dll", "XGameSaveDeleteContainerResult",       reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveDeleteContainerResult)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataAsync",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataAsync)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataGetResultSize",   reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataGetResultSize)},
    {"xgameruntime.dll", "XGameSaveReadBlobDataResult",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveReadBlobDataResult)},
    {"xgameruntime.dll", "XGameSaveEnumerateContainerInfo",      reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateContainerInfo)},
    {"xgameruntime.dll", "XGameSaveEnumerateContainerInfoByName",reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateContainerInfoByName)},
    {"xgameruntime.dll", "XGameSaveEnumerateBlobInfo",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateBlobInfo)},
    {"xgameruntime.dll", "XGameSaveEnumerateBlobInfoByName",     reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveEnumerateBlobInfoByName)},
    {"xgameruntime.dll", "XGameSaveCreateUpdate",                reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCreateUpdate)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobWrite",             reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitBlobWrite)},
    {"xgameruntime.dll", "XGameSaveSubmitBlobDelete",            reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitBlobDelete)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateAsync",           reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitUpdateAsync)},
    {"xgameruntime.dll", "XGameSaveSubmitUpdateResult",          reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveSubmitUpdateResult)},
    {"xgameruntime.dll", "XGameSaveCloseUpdate",                 reinterpret_cast<void*>(&scarlett::xgr::HLE_XGameSaveCloseUpdate)},

    // --- gameinput.dll / xaudio2_9.dll / mmdevapi.dll / d3d12_x.dll ---
    {"gameinput.dll", "GameInputCreate",            reinterpret_cast<void*>(&scarlett::xgr::HLE_GameInputCreate)},
    {"xaudio2_9.dll", "XAudio2Create",              reinterpret_cast<void*>(&scarlett::xgr::HLE_XAudio2Create)},
    {"mmdevapi.dll",  "ActivateSpatialAudioClient", reinterpret_cast<void*>(&HLE_XSpatialAudioCreateClient)},
    {"d3d12_x.dll",   "D3D12XboxCreateDevice",      reinterpret_cast<void*>(&scarlett::gx12::HLE_D3D12XboxCreateDevice)},
    {"d3d12_xs.dll",  "D3D12ConfigureVirtualMemoryX", reinterpret_cast<void*>(&scarlett::gx12::HLE_D3D12ConfigureVirtualMemoryX)},
    {"d3d12_xs.dll",  "D3D12XboxCreateDevice",      reinterpret_cast<void*>(&scarlett::gx12::HLE_D3D12XboxCreateDevice)},

    // --- Stage 20 Win32 File, Time, Error, Debug, Locale & VM Query Exports ---
    {"kernelx.dll", "IsDebuggerPresent",         reinterpret_cast<void*>(&HLE_IsDebuggerPresent)},
    {"kernel32.dll","IsDebuggerPresent",         reinterpret_cast<void*>(&HLE_IsDebuggerPresent)},
    {"kernelx.dll", "UnhandledExceptionFilter",  reinterpret_cast<void*>(&HLE_UnhandledExceptionFilter)},
    {"kernel32.dll","UnhandledExceptionFilter",  reinterpret_cast<void*>(&HLE_UnhandledExceptionFilter)},
    {"kernelx.dll", "TerminateProcess",          reinterpret_cast<void*>(&HLE_TerminateProcess)},
    {"kernel32.dll","TerminateProcess",          reinterpret_cast<void*>(&HLE_TerminateProcess)},
    {"kernelx.dll", "DeleteFileW",               reinterpret_cast<void*>(&HLE_DeleteFileW)},
    {"kernelx.dll", "FlushFileBuffers",          reinterpret_cast<void*>(&HLE_FlushFileBuffers)},
    {"kernelx.dll", "GetDiskFreeSpaceExW",       reinterpret_cast<void*>(&HLE_GetDiskFreeSpaceExW)},
    {"kernelx.dll", "GetFileAttributesA",        reinterpret_cast<void*>(&HLE_GetFileAttributesA)},
    {"kernelx.dll", "GetFileTime",               reinterpret_cast<void*>(&HLE_GetFileTime)},
    {"kernelx.dll", "SetEndOfFile",              reinterpret_cast<void*>(&HLE_SetEndOfFile)},
    {"kernelx.dll", "SetFileAttributesW",        reinterpret_cast<void*>(&HLE_SetFileAttributesW)},
    {"kernelx.dll", "SetFileTime",               reinterpret_cast<void*>(&HLE_SetFileTime)},
    {"kernelx.dll", "MoveFileExW",               reinterpret_cast<void*>(&HLE_MoveFileExW)},
    {"kernelx.dll", "FileTimeToLocalFileTime",   reinterpret_cast<void*>(&HLE_FileTimeToLocalFileTime)},
    {"kernelx.dll", "LocalFileTimeToFileTime",   reinterpret_cast<void*>(&HLE_LocalFileTimeToFileTime)},
    {"kernelx.dll", "FileTimeToSystemTime",      reinterpret_cast<void*>(&HLE_FileTimeToSystemTime)},
    {"kernelx.dll", "SystemTimeToFileTime",      reinterpret_cast<void*>(&HLE_SystemTimeToFileTime)},
    {"kernelx.dll", "GetUserDefaultLocaleName",  reinterpret_cast<void*>(&HLE_GetUserDefaultLocaleName)},
    {"kernelx.dll", "LocaleNameToLCID",          reinterpret_cast<void*>(&HLE_LocaleNameToLCID)},
    {"kernelx.dll", "FormatMessageA",            reinterpret_cast<void*>(&HLE_FormatMessageA)},
    {"kernelx.dll", "LocalFree",                 reinterpret_cast<void*>(&HLE_LocalFree)},
    {"kernelx.dll", "VirtualQueryEx",            reinterpret_cast<void*>(&HLE_VirtualQueryEx)},

    // --- Stage 20 MSVCP140.dll & VCRUNTIME140.dll Utilities / Throwers ---
    {"msvcp140.dll", "?_Random_device@std@@YAIXZ",        reinterpret_cast<void*>(&HLE_MSVCP_Random_device)},
    {"msvcp140.dll", "?_Syserror_map@std@@YAPEBDH@Z",     reinterpret_cast<void*>(&HLE_MSVCP_Syserror_map)},
    {"msvcp140.dll", "?_Winerror_map@std@@YAHH@Z",        reinterpret_cast<void*>(&HLE_MSVCP_Winerror_map)},
    {"msvcp140.dll", "?_Xbad_alloc@std@@YAXXZ",           reinterpret_cast<void*>(&HLE_MSVCP_Xbad_alloc)},
    {"msvcp140.dll", "?_Xlength_error@std@@YAXPEBD@Z",    reinterpret_cast<void*>(&HLE_MSVCP_Xlength_error)},
    {"msvcp140.dll", "?_Xout_of_range@std@@YAXPEBD@Z",    reinterpret_cast<void*>(&HLE_MSVCP_Xout_of_range)},
    {"msvcp140.dll", "?_Xruntime_error@std@@YAXPEBD@Z",   reinterpret_cast<void*>(&HLE_MSVCP_Xruntime_error)},
    {"msvcp140.dll", "?_Xinvalid_argument@std@@YAXPEBD@Z",reinterpret_cast<void*>(&HLE_MSVCP_Xinvalid_argument)},
    {"msvcp140.dll", "?_Throw_C_error@std@@YAXH@Z",       reinterpret_cast<void*>(&HLE_MSVCP_Throw_C_error)},
    {"vcruntime140.dll", "_purecall",                     reinterpret_cast<void*>(&HLE__purecall)},
    {"vcruntime140.dll", "_set_purecall_handler",         reinterpret_cast<void*>(&HLE__set_purecall_handler)},

    // --- Stage 20 UCRT Conversion, Ctype, String, Locale & Math ---
    {"ucrtbase.dll", "atoi",        reinterpret_cast<void*>(&HLE_atoi)},
    {"ucrtbase.dll", "atoll",       reinterpret_cast<void*>(&HLE_atoll)},
    {"ucrtbase.dll", "atof",        reinterpret_cast<void*>(&HLE_atof)},
    {"ucrtbase.dll", "_itoa",       reinterpret_cast<void*>(&HLE__itoa)},
    {"ucrtbase.dll", "strtol",      reinterpret_cast<void*>(&HLE_strtol)},
    {"ucrtbase.dll", "strtoll",     reinterpret_cast<void*>(&HLE_strtoll)},
    {"ucrtbase.dll", "strtoul",     reinterpret_cast<void*>(&HLE_strtoul)},
    {"ucrtbase.dll", "strtoull",    reinterpret_cast<void*>(&HLE_strtoull)},
    {"ucrtbase.dll", "_strtoi64",   reinterpret_cast<void*>(&HLE__strtoi64)},
    {"ucrtbase.dll", "_strtoui64",  reinterpret_cast<void*>(&HLE__strtoui64)},
    {"ucrtbase.dll", "strtof",      reinterpret_cast<void*>(&HLE_strtof)},
    {"ucrtbase.dll", "strtod",      reinterpret_cast<void*>(&HLE_strtod)},
    {"ucrtbase.dll", "isalnum",     reinterpret_cast<void*>(&HLE_isalnum)},
    {"ucrtbase.dll", "isalpha",     reinterpret_cast<void*>(&HLE_isalpha)},
    {"ucrtbase.dll", "isdigit",     reinterpret_cast<void*>(&HLE_isdigit)},
    {"ucrtbase.dll", "islower",     reinterpret_cast<void*>(&HLE_islower)},
    {"ucrtbase.dll", "isspace",     reinterpret_cast<void*>(&HLE_isspace)},
    {"ucrtbase.dll", "isxdigit",    reinterpret_cast<void*>(&HLE_isxdigit)},
    {"ucrtbase.dll", "tolower",     reinterpret_cast<void*>(&HLE_tolower)},
    {"ucrtbase.dll", "toupper",     reinterpret_cast<void*>(&HLE_toupper)},
    {"ucrtbase.dll", "strcspn",     reinterpret_cast<void*>(&HLE_strcspn)},
    {"ucrtbase.dll", "strpbrk",     reinterpret_cast<void*>(&HLE_strpbrk)},
    {"ucrtbase.dll", "strtok",      reinterpret_cast<void*>(&HLE_strtok)},
    {"ucrtbase.dll", "strtok_s",    reinterpret_cast<void*>(&HLE_strtok_s)},
    {"ucrtbase.dll", "strncat",     reinterpret_cast<void*>(&HLE_strncat)},
    {"ucrtbase.dll", "_wcsnicmp",   reinterpret_cast<void*>(&HLE__wcsnicmp)},
    {"ucrtbase.dll", "_wcsicoll",   reinterpret_cast<void*>(&HLE__wcsicoll)},
    {"ucrtbase.dll", "localeconv",  reinterpret_cast<void*>(&HLE_localeconv)},
    {"ucrtbase.dll", "nextafterf",  reinterpret_cast<void*>(&HLE_nextafterf)},
    {"ucrtbase.dll", "remainderf",  reinterpret_cast<void*>(&HLE_remainderf)},
    {"ucrtbase.dll", "sinhf",       reinterpret_cast<void*>(&HLE_sinhf)},
    {"ucrtbase.dll", "_dtest",      reinterpret_cast<void*>(&HLE__dtest)},
    {"ucrtbase.dll", "_fdtest",     reinterpret_cast<void*>(&HLE__fdtest)},
    {"ucrtbase.dll", "_fdsign",     reinterpret_cast<void*>(&HLE__fdsign)},

    {"api-ms-win-crt-convert-l1-1-0.dll", "atoi",      reinterpret_cast<void*>(&HLE_atoi)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "atoll",     reinterpret_cast<void*>(&HLE_atoll)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "atof",      reinterpret_cast<void*>(&HLE_atof)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_itoa",     reinterpret_cast<void*>(&HLE__itoa)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtol",    reinterpret_cast<void*>(&HLE_strtol)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtoll",   reinterpret_cast<void*>(&HLE_strtoll)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtoul",   reinterpret_cast<void*>(&HLE_strtoul)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtoull",  reinterpret_cast<void*>(&HLE_strtoull)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_strtoi64", reinterpret_cast<void*>(&HLE__strtoi64)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "_strtoui64",reinterpret_cast<void*>(&HLE__strtoui64)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtof",    reinterpret_cast<void*>(&HLE_strtof)},
    {"api-ms-win-crt-convert-l1-1-0.dll", "strtod",    reinterpret_cast<void*>(&HLE_strtod)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "isalnum",   reinterpret_cast<void*>(&HLE_isalnum)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "isalpha",   reinterpret_cast<void*>(&HLE_isalpha)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "isdigit",   reinterpret_cast<void*>(&HLE_isdigit)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "islower",   reinterpret_cast<void*>(&HLE_islower)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "isspace",   reinterpret_cast<void*>(&HLE_isspace)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "isxdigit",  reinterpret_cast<void*>(&HLE_isxdigit)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "tolower",   reinterpret_cast<void*>(&HLE_tolower)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "toupper",   reinterpret_cast<void*>(&HLE_toupper)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "strcspn",   reinterpret_cast<void*>(&HLE_strcspn)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "strpbrk",   reinterpret_cast<void*>(&HLE_strpbrk)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "strtok",    reinterpret_cast<void*>(&HLE_strtok)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "strtok_s",  reinterpret_cast<void*>(&HLE_strtok_s)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "strncat",   reinterpret_cast<void*>(&HLE_strncat)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "_wcsnicmp", reinterpret_cast<void*>(&HLE__wcsnicmp)},
    {"api-ms-win-crt-string-l1-1-0.dll",  "_wcsicoll", reinterpret_cast<void*>(&HLE__wcsicoll)},
    {"api-ms-win-crt-locale-l1-1-0.dll",  "localeconv",reinterpret_cast<void*>(&HLE_localeconv)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "nextafterf",reinterpret_cast<void*>(&HLE_nextafterf)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "remainderf",reinterpret_cast<void*>(&HLE_remainderf)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "sinhf",     reinterpret_cast<void*>(&HLE_sinhf)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "_dtest",    reinterpret_cast<void*>(&HLE__dtest)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "_fdtest",   reinterpret_cast<void*>(&HLE__fdtest)},
    {"api-ms-win-crt-math-l1-1-0.dll",    "_fdsign",   reinterpret_cast<void*>(&HLE__fdsign)}
};

static bool CaseInsensitiveEquals(std::string_view a, std::string_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i) {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i]))) {
            return false;
        }
    }
    return true;
}

void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name) noexcept {
    for (const auto& entry : kMasterExports) {
        if (CaseInsensitiveEquals(entry.module_name, dll_name) &&
            entry.function_name == func_name) {
            return entry.hle_func_ptr;
        }
    }
    for (const auto& entry : kMasterExports) {
        if (entry.function_name == func_name) {
            return entry.hle_func_ptr;
        }
    }
    return nullptr;
}

void ForEachMasterScarlettExport(
    void (*callback)(std::string_view module_name, std::string_view func_name, void* func_ptr, void* user_ctx),
    void* user_ctx) noexcept {
    if (!callback) return;
    for (const auto& entry : kMasterExports) {
        callback(entry.module_name, entry.function_name, entry.hle_func_ptr, user_ctx);
    }
}

}