#pragma once
#include "scarlett/win32_compat.hpp"
#include <atomic>
#include <cstdint>
#include <functional>

namespace scarlett::kernelx {

struct alignas(8) XboxSpinLock {
    std::atomic<uint32_t> lock_value{0}; // 0 = Free, 1 = Locked
    uint32_t              owner_thread{0};
};
static_assert(sizeof(XboxSpinLock) == 8, "XboxSpinLock must be exactly 8 bytes (64-bit alignment)");

void SCARLETT_MS_ABI HLE_XAcquireSpinLock(XboxSpinLock* lock) noexcept;
void SCARLETT_MS_ABI HLE_XReleaseSpinLock(XboxSpinLock* lock) noexcept;

inline void CpuYield() noexcept {
#if defined(_M_AMD64) || defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#endif
}

struct GuestGroupAffinity {
    ULONG_PTR Mask;
    WORD      Group;
    WORD      Reserved[3];
};
static_assert(sizeof(GuestGroupAffinity) == 16);

// Win32 / KernelX Event, Wait, Thread, and CriticalSection HLE primitives
HANDLE SCARLETT_MS_ABI HLE_CreateEventW(
    LPSECURITY_ATTRIBUTES lpEventAttributes,
    BOOL bManualReset,
    BOOL bInitialState,
    LPCWSTR lpName) noexcept;

HANDLE SCARLETT_MS_ABI HLE_CreateEventA(
    LPSECURITY_ATTRIBUTES lpEventAttributes,
    BOOL bManualReset,
    BOOL bInitialState,
    LPCSTR lpName) noexcept;

BOOL SCARLETT_MS_ABI HLE_SetEvent(HANDLE hEvent) noexcept;
BOOL SCARLETT_MS_ABI HLE_ResetEvent(HANDLE hEvent) noexcept;

HANDLE SCARLETT_MS_ABI HLE_CreateSemaphoreW(
    LPSECURITY_ATTRIBUTES lpSemaphoreAttributes,
    LONG lInitialCount,
    LONG lMaximumCount,
    LPCWSTR lpName) noexcept;

HANDLE SCARLETT_MS_ABI HLE_CreateSemaphoreExW(
    LPSECURITY_ATTRIBUTES lpSemaphoreAttributes,
    LONG lInitialCount,
    LONG lMaximumCount,
    LPCWSTR lpName,
    DWORD dwFlags,
    DWORD dwDesiredAccess) noexcept;

BOOL SCARLETT_MS_ABI HLE_ReleaseSemaphore(
    HANDLE hSemaphore,
    LONG lReleaseCount,
    LONG* lpPreviousCount) noexcept;

HANDLE SCARLETT_MS_ABI HLE_CreateMutexA(
    LPSECURITY_ATTRIBUTES lpMutexAttributes,
    BOOL bInitialOwner,
    LPCSTR lpName) noexcept;

BOOL SCARLETT_MS_ABI HLE_ReleaseMutex(HANDLE hMutex) noexcept;

DWORD SCARLETT_MS_ABI HLE_WaitForSingleObject(
    HANDLE hHandle,
    DWORD dwMilliseconds) noexcept;

DWORD SCARLETT_MS_ABI HLE_WaitForSingleObjectEx(
    HANDLE hHandle,
    DWORD dwMilliseconds,
    BOOL bAlertable) noexcept;

DWORD SCARLETT_MS_ABI HLE_WaitForMultipleObjects(
    DWORD nCount,
    const HANDLE* lpHandles,
    BOOL bWaitAll,
    DWORD dwMilliseconds) noexcept;

BOOL SCARLETT_MS_ABI HLE_CloseHandle(HANDLE hObject) noexcept;

void SCARLETT_MS_ABI HLE_InitializeCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept;
BOOL SCARLETT_MS_ABI HLE_InitializeCriticalSectionAndSpinCount(
    LPCRITICAL_SECTION lpCriticalSection,
    DWORD dwSpinCount) noexcept;
void SCARLETT_MS_ABI HLE_EnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept;
BOOL SCARLETT_MS_ABI HLE_TryEnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept;
void SCARLETT_MS_ABI HLE_LeaveCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept;
void SCARLETT_MS_ABI HLE_DeleteCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept;

void SCARLETT_MS_ABI HLE_InitializeConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept;
void SCARLETT_MS_ABI HLE_WakeConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept;
void SCARLETT_MS_ABI HLE_WakeAllConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept;
BOOL SCARLETT_MS_ABI HLE_SleepConditionVariableCS(
    PCONDITION_VARIABLE ConditionVariable,
    LPCRITICAL_SECTION CriticalSection,
    DWORD dwMilliseconds) noexcept;
BOOL SCARLETT_MS_ABI HLE_SleepConditionVariableSRW(
    PCONDITION_VARIABLE ConditionVariable,
    SRWLOCK* SRWLock,
    DWORD dwMilliseconds,
    ULONG Flags) noexcept;

BOOL  SCARLETT_MS_ABI HLE_GetExitCodeThread(HANDLE hThread, LPDWORD lpExitCode) noexcept;
DWORD SCARLETT_MS_ABI HLE_ResumeThread(HANDLE hThread) noexcept;
DWORD SCARLETT_MS_ABI HLE_SuspendThread(HANDLE hThread) noexcept;
HANDLE SCARLETT_MS_ABI HLE_OpenThread(DWORD dwDesiredAccess, BOOL bInheritHandle, DWORD dwThreadId) noexcept;
int   SCARLETT_MS_ABI HLE_GetThreadPriority(HANDLE hThread) noexcept;
BOOL  SCARLETT_MS_ABI HLE_SetThreadPriority(HANDLE hThread, int nPriority) noexcept;
BOOL  SCARLETT_MS_ABI HLE_GetThreadGroupAffinity(HANDLE hThread, GuestGroupAffinity* GroupAffinity) noexcept;
BOOL  SCARLETT_MS_ABI HLE_SetThreadGroupAffinity(
    HANDLE hThread,
    const GuestGroupAffinity* GroupAffinity,
    GuestGroupAffinity* PreviousGroupAffinity) noexcept;

// Internal thread-handle registration used by GuestThreadContext / HLE_CreateThread
HANDLE CreateTrackedThreadHandle(
    bool suspended,
    std::function<DWORD()> thread_entry,
    DWORD* out_tid = nullptr);

}
