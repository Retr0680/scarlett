#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace scarlett::kernelx {

namespace {

enum class WaitableKind : uint8_t {
    Event     = 1,
    Thread    = 2,
    Semaphore = 3,
    Mutex     = 4
};

struct WaitableObject {
    WaitableKind           kind           = WaitableKind::Event;
    bool                   manual_reset   = false;
    bool                   signaled       = false;
    bool                   finished       = false;
    bool                   suspended      = false;
    DWORD                  exit_code      = STILL_ACTIVE;
    DWORD                  tid            = 0;
    uint32_t               suspend_cnt    = 0;
    int                    priority       = 0;
    GuestGroupAffinity     affinity{0xFFULL, 0U, {}};
    LONG                   sem_count      = 0;
    LONG                   sem_max        = 1;
    DWORD                  owner_tid      = 0;
    uint32_t               mutex_depth    = 0;
    std::function<DWORD()> thread_fn;
    std::thread            worker;
};

struct WaitableRegistry {
    std::mutex                                          mtx;
    std::condition_variable                             cv;
    uint64_t                                            next_handle = 0x00010000ULL;
    DWORD                                               next_tid    = 0x2000U;
    std::unordered_map<HANDLE, std::shared_ptr<WaitableObject>> handles;

    std::mutex                                                      cs_mtx;
    std::unordered_map<CRITICAL_SECTION*, std::shared_ptr<std::recursive_mutex>> cs_map;

    ~WaitableRegistry() {
        std::vector<std::shared_ptr<WaitableObject>> threads;
        {
            std::scoped_lock lock(mtx);
            for (auto& [h, obj] : handles) {
                if (obj->kind == WaitableKind::Thread) {
                    threads.push_back(obj);
                }
            }
            handles.clear();
        }
        for (auto& obj : threads) {
            if (obj->worker.joinable()) {
                obj->worker.join();
            }
        }
    }
};

WaitableRegistry& GetWaitableRegistry() {
    static WaitableRegistry reg;
    return reg;
}

bool IsSignaledLocked(const WaitableObject& obj) noexcept {
    if (obj.kind == WaitableKind::Event) {
        return obj.signaled;
    }
    if (obj.kind == WaitableKind::Semaphore) {
        return obj.sem_count > 0;
    }
    if (obj.kind == WaitableKind::Mutex) {
        const DWORD self_tid = GetCurrentThreadId();
        return obj.owner_tid == 0U || obj.owner_tid == self_tid;
    }
    return obj.finished;
}

void ConsumeSignalLocked(WaitableObject& obj) noexcept {
    if (obj.kind == WaitableKind::Event && !obj.manual_reset) {
        obj.signaled = false;
    } else if (obj.kind == WaitableKind::Semaphore && obj.sem_count > 0) {
        --obj.sem_count;
    } else if (obj.kind == WaitableKind::Mutex) {
        obj.owner_tid = GetCurrentThreadId();
        ++obj.mutex_depth;
    }
}

std::shared_ptr<std::recursive_mutex> GetOrCreateCriticalSectionMutex(
    LPCRITICAL_SECTION cs,
    bool create_if_missing) {
    if (!cs) return nullptr;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.cs_mtx);
    auto it = reg.cs_map.find(cs);
    if (it != reg.cs_map.end()) {
        return it->second;
    }
    if (!create_if_missing) return nullptr;
    auto m = std::make_shared<std::recursive_mutex>();
    reg.cs_map.emplace(cs, m);
    return m;
}

void SpawnThreadWorker(const std::shared_ptr<WaitableObject>& obj) {
    obj->worker = std::thread([obj]() {
        DWORD rc = 0;
        if (obj->thread_fn) {
            rc = obj->thread_fn();
        }
        auto& reg = GetWaitableRegistry();
        {
            std::scoped_lock lock(reg.mtx);
            obj->exit_code = rc;
            obj->finished  = true;
        }
        reg.cv.notify_all();
    });
}

} // namespace

void __stdcall HLE_XAcquireSpinLock(XboxSpinLock* lock) noexcept {
    if (!lock) return;

    const uint32_t current_thread_id = GetCurrentThreadId();

    // Fast path: attempt to acquire immediately using atomic exchange
    if (lock->lock_value.exchange(1, std::memory_order_acquire) == 0) {
        lock->owner_thread = current_thread_id;
        return;
    }

    // Slow path: Spin with progressive back-off and CPU yielding (pause instruction)
    uint32_t spin_count = 0;
    while (true) {
        while (lock->lock_value.load(std::memory_order_relaxed) != 0) {
            CpuYield();
            spin_count++;
            if (spin_count > 4000) {
                Sleep(0);
                spin_count = 0;
            }
        }

        if (lock->lock_value.exchange(1, std::memory_order_acquire) == 0) {
            lock->owner_thread = current_thread_id;
            return;
        }
    }
}

void __stdcall HLE_XReleaseSpinLock(XboxSpinLock* lock) noexcept {
    if (!lock) return;
    lock->owner_thread = 0;
    lock->lock_value.store(0, std::memory_order_release);
}

HANDLE SCARLETT_MS_ABI HLE_CreateEventW(
    LPSECURITY_ATTRIBUTES /*lpEventAttributes*/,
    BOOL bManualReset,
    BOOL bInitialState,
    LPCWSTR /*lpName*/) noexcept {
    auto obj = std::make_shared<WaitableObject>();
    obj->kind         = WaitableKind::Event;
    obj->manual_reset = (bManualReset != FALSE);
    obj->signaled     = (bInitialState != FALSE);

    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
    reg.next_handle += 8ULL;
    reg.handles.emplace(h, std::move(obj));
    return h;
}

HANDLE SCARLETT_MS_ABI HLE_CreateEventA(
    LPSECURITY_ATTRIBUTES lpEventAttributes,
    BOOL bManualReset,
    BOOL bInitialState,
    LPCSTR lpName) noexcept {
    if (!lpName) {
        return HLE_CreateEventW(lpEventAttributes, bManualReset, bInitialState, nullptr);
    }
    const std::u16string wname = scarlett::utf::ToUtf16(lpName);
    return HLE_CreateEventW(lpEventAttributes, bManualReset, bInitialState, wname.c_str());
}

BOOL SCARLETT_MS_ABI HLE_SetEvent(HANDLE hEvent) noexcept {
    if (!hEvent || hEvent == INVALID_HANDLE_VALUE) return FALSE;
    auto& reg = GetWaitableRegistry();
    {
        std::scoped_lock lock(reg.mtx);
        auto it = reg.handles.find(hEvent);
        if (it == reg.handles.end() || it->second->kind != WaitableKind::Event) {
            return FALSE;
        }
        it->second->signaled = true;
    }
    reg.cv.notify_all();
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_ResetEvent(HANDLE hEvent) noexcept {
    if (!hEvent || hEvent == INVALID_HANDLE_VALUE) return FALSE;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hEvent);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Event) {
        return FALSE;
    }
    it->second->signaled = false;
    return TRUE;
}

HANDLE SCARLETT_MS_ABI HLE_CreateSemaphoreW(
    LPSECURITY_ATTRIBUTES /*lpSemaphoreAttributes*/,
    LONG lInitialCount,
    LONG lMaximumCount,
    LPCWSTR /*lpName*/) noexcept {
    if (lMaximumCount <= 0 || lInitialCount < 0 || lInitialCount > lMaximumCount) {
        return nullptr;
    }
    auto obj = std::make_shared<WaitableObject>();
    obj->kind      = WaitableKind::Semaphore;
    obj->sem_count = lInitialCount;
    obj->sem_max   = lMaximumCount;

    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
    reg.next_handle += 8ULL;
    reg.handles.emplace(h, std::move(obj));
    return h;
}

HANDLE SCARLETT_MS_ABI HLE_CreateSemaphoreExW(
    LPSECURITY_ATTRIBUTES lpSemaphoreAttributes,
    LONG lInitialCount,
    LONG lMaximumCount,
    LPCWSTR lpName,
    DWORD /*dwFlags*/,
    DWORD /*dwDesiredAccess*/) noexcept {
    return HLE_CreateSemaphoreW(lpSemaphoreAttributes, lInitialCount, lMaximumCount, lpName);
}

BOOL SCARLETT_MS_ABI HLE_ReleaseSemaphore(
    HANDLE hSemaphore,
    LONG lReleaseCount,
    LONG* lpPreviousCount) noexcept {
    if (!hSemaphore || hSemaphore == INVALID_HANDLE_VALUE || lReleaseCount <= 0) {
        return FALSE;
    }
    auto& reg = GetWaitableRegistry();
    {
        std::scoped_lock lock(reg.mtx);
        auto it = reg.handles.find(hSemaphore);
        if (it == reg.handles.end() || it->second->kind != WaitableKind::Semaphore) {
            return FALSE;
        }
        auto& obj = *it->second;
        if (obj.sem_count + lReleaseCount > obj.sem_max) {
            return FALSE;
        }
        if (lpPreviousCount) *lpPreviousCount = obj.sem_count;
        obj.sem_count += lReleaseCount;
    }
    reg.cv.notify_all();
    return TRUE;
}

HANDLE SCARLETT_MS_ABI HLE_CreateMutexA(
    LPSECURITY_ATTRIBUTES /*lpMutexAttributes*/,
    BOOL bInitialOwner,
    LPCSTR /*lpName*/) noexcept {
    auto obj = std::make_shared<WaitableObject>();
    obj->kind        = WaitableKind::Mutex;
    obj->owner_tid   = (bInitialOwner != FALSE) ? GetCurrentThreadId() : 0U;
    obj->mutex_depth = (bInitialOwner != FALSE) ? 1U : 0U;

    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    HANDLE h = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
    reg.next_handle += 8ULL;
    reg.handles.emplace(h, std::move(obj));
    return h;
}

BOOL SCARLETT_MS_ABI HLE_ReleaseMutex(HANDLE hMutex) noexcept {
    if (!hMutex || hMutex == INVALID_HANDLE_VALUE) return FALSE;
    auto& reg = GetWaitableRegistry();
    bool notify = false;
    {
        std::scoped_lock lock(reg.mtx);
        auto it = reg.handles.find(hMutex);
        if (it == reg.handles.end() || it->second->kind != WaitableKind::Mutex) {
            return FALSE;
        }
        auto& obj = *it->second;
        const DWORD self_tid = GetCurrentThreadId();
        if (obj.owner_tid != self_tid || obj.mutex_depth == 0U) {
            return FALSE;
        }
        --obj.mutex_depth;
        if (obj.mutex_depth == 0U) {
            obj.owner_tid = 0U;
            notify = true;
        }
    }
    if (notify) reg.cv.notify_all();
    return TRUE;
}

DWORD SCARLETT_MS_ABI HLE_WaitForSingleObject(
    HANDLE hHandle,
    DWORD dwMilliseconds) noexcept {
    return HLE_WaitForSingleObjectEx(hHandle, dwMilliseconds, FALSE);
}

DWORD SCARLETT_MS_ABI HLE_WaitForSingleObjectEx(
    HANDLE hHandle,
    DWORD dwMilliseconds,
    BOOL /*bAlertable*/) noexcept {
    if (!hHandle || hHandle == INVALID_HANDLE_VALUE) return WAIT_FAILED;

    auto& reg = GetWaitableRegistry();
    std::unique_lock lock(reg.mtx);
    auto it = reg.handles.find(hHandle);
    if (it == reg.handles.end()) {
        return WAIT_FAILED;
    }
    std::shared_ptr<WaitableObject> obj = it->second;

    auto pred = [&] { return IsSignaledLocked(*obj); };
    if (dwMilliseconds == INFINITE) {
        reg.cv.wait(lock, pred);
    } else if (!pred()) {
        if (dwMilliseconds == 0U ||
            !reg.cv.wait_for(lock, std::chrono::milliseconds(dwMilliseconds), pred)) {
            return WAIT_TIMEOUT;
        }
    }

    ConsumeSignalLocked(*obj);
    return WAIT_OBJECT_0;
}

DWORD SCARLETT_MS_ABI HLE_WaitForMultipleObjects(
    DWORD nCount,
    const HANDLE* lpHandles,
    BOOL bWaitAll,
    DWORD dwMilliseconds) noexcept {
    if (nCount == 0U || nCount > 64U || !lpHandles) return WAIT_FAILED;

    auto& reg = GetWaitableRegistry();
    std::unique_lock lock(reg.mtx);

    std::vector<std::shared_ptr<WaitableObject>> objs;
    objs.reserve(nCount);
    for (DWORD i = 0; i < nCount; ++i) {
        auto it = reg.handles.find(lpHandles[i]);
        if (it == reg.handles.end()) return WAIT_FAILED;
        objs.push_back(it->second);
    }

    if (bWaitAll != FALSE) {
        auto all_pred = [&] {
            for (const auto& o : objs) {
                if (!IsSignaledLocked(*o)) return false;
            }
            return true;
        };
        if (dwMilliseconds == INFINITE) {
            reg.cv.wait(lock, all_pred);
        } else if (!all_pred()) {
            if (dwMilliseconds == 0U ||
                !reg.cv.wait_for(lock, std::chrono::milliseconds(dwMilliseconds), all_pred)) {
                return WAIT_TIMEOUT;
            }
        }
        for (auto& o : objs) {
            ConsumeSignalLocked(*o);
        }
        return WAIT_OBJECT_0;
    }

    DWORD winner_idx = 0;
    auto any_pred = [&] {
        for (DWORD i = 0; i < nCount; ++i) {
            if (IsSignaledLocked(*objs[i])) {
                winner_idx = i;
                return true;
            }
        }
        return false;
    };

    if (dwMilliseconds == INFINITE) {
        reg.cv.wait(lock, any_pred);
    } else if (!any_pred()) {
        if (dwMilliseconds == 0U ||
            !reg.cv.wait_for(lock, std::chrono::milliseconds(dwMilliseconds), any_pred)) {
            return WAIT_TIMEOUT;
        }
    }

    ConsumeSignalLocked(*objs[winner_idx]);
    return WAIT_OBJECT_0 + winner_idx;
}

BOOL SCARLETT_MS_ABI HLE_CloseHandle(HANDLE hObject) noexcept {
    if (!hObject || hObject == INVALID_HANDLE_VALUE) return FALSE;

    std::shared_ptr<WaitableObject> removed;
    {
        auto& reg = GetWaitableRegistry();
        std::scoped_lock lock(reg.mtx);
        if (auto it = reg.handles.find(hObject); it != reg.handles.end()) {
            removed = std::move(it->second);
            reg.handles.erase(it);
        }
    }

    if (removed) {
        if (removed->kind == WaitableKind::Thread && removed->worker.joinable()) {
            if (removed->finished) {
                removed->worker.join();
            } else {
                removed->worker.detach();
            }
        }
        return TRUE;
    }

    return ::CloseHandle(hObject);
}

void SCARLETT_MS_ABI HLE_InitializeCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept {
    (void)HLE_InitializeCriticalSectionAndSpinCount(lpCriticalSection, 0U);
}

BOOL SCARLETT_MS_ABI HLE_InitializeCriticalSectionAndSpinCount(
    LPCRITICAL_SECTION lpCriticalSection,
    DWORD dwSpinCount) noexcept {
    if (!lpCriticalSection) return FALSE;
    lpCriticalSection->DebugInfo      = nullptr;
    lpCriticalSection->LockCount      = -1;
    lpCriticalSection->RecursionCount = 0;
    lpCriticalSection->OwningThread   = nullptr;
    lpCriticalSection->LockSemaphore  = nullptr;
    lpCriticalSection->SpinCount      = dwSpinCount;
    (void)GetOrCreateCriticalSectionMutex(lpCriticalSection, true);
    return TRUE;
}

void SCARLETT_MS_ABI HLE_EnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept {
    if (!lpCriticalSection) return;
    auto mtx = GetOrCreateCriticalSectionMutex(lpCriticalSection, true);
    if (!mtx) return;
    mtx->lock();
    ++lpCriticalSection->RecursionCount;
    lpCriticalSection->OwningThread = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentThreadId()));
}

BOOL SCARLETT_MS_ABI HLE_TryEnterCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept {
    if (!lpCriticalSection) return FALSE;
    auto mtx = GetOrCreateCriticalSectionMutex(lpCriticalSection, true);
    if (!mtx || !mtx->try_lock()) return FALSE;
    ++lpCriticalSection->RecursionCount;
    lpCriticalSection->OwningThread = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(GetCurrentThreadId()));
    return TRUE;
}

void SCARLETT_MS_ABI HLE_LeaveCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept {
    if (!lpCriticalSection) return;
    auto mtx = GetOrCreateCriticalSectionMutex(lpCriticalSection, false);
    if (!mtx) return;
    if (lpCriticalSection->RecursionCount > 0) {
        --lpCriticalSection->RecursionCount;
    }
    if (lpCriticalSection->RecursionCount == 0) {
        lpCriticalSection->OwningThread = nullptr;
    }
    mtx->unlock();
}

void SCARLETT_MS_ABI HLE_DeleteCriticalSection(LPCRITICAL_SECTION lpCriticalSection) noexcept {
    if (!lpCriticalSection) return;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.cs_mtx);
    reg.cs_map.erase(lpCriticalSection);
}

BOOL SCARLETT_MS_ABI HLE_GetExitCodeThread(HANDLE hThread, LPDWORD lpExitCode) noexcept {
    if (!hThread || !lpExitCode) return FALSE;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return FALSE;
    }
    *lpExitCode = it->second->finished ? it->second->exit_code : STILL_ACTIVE;
    return TRUE;
}

DWORD SCARLETT_MS_ABI HLE_ResumeThread(HANDLE hThread) noexcept {
    if (!hThread) return static_cast<DWORD>(-1);
    std::shared_ptr<WaitableObject> obj;
    {
        auto& reg = GetWaitableRegistry();
        std::scoped_lock lock(reg.mtx);
        auto it = reg.handles.find(hThread);
        if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
            return static_cast<DWORD>(-1);
        }
        obj = it->second;
        const DWORD prev = obj->suspend_cnt;
        if (obj->suspend_cnt > 0U) {
            --obj->suspend_cnt;
        }
        if (obj->suspend_cnt == 0U && obj->suspended) {
            obj->suspended = false;
            SpawnThreadWorker(obj);
        }
        return prev;
    }
}

HANDLE CreateTrackedThreadHandle(
    bool suspended,
    std::function<DWORD()> thread_entry,
    DWORD* out_tid) {
    auto obj = std::make_shared<WaitableObject>();
    obj->kind        = WaitableKind::Thread;
    obj->suspended   = suspended;
    obj->suspend_cnt = suspended ? 1U : 0U;
    obj->thread_fn   = std::move(thread_entry);

    HANDLE handle = nullptr;
    {
        auto& reg = GetWaitableRegistry();
        std::scoped_lock lock(reg.mtx);
        obj->tid = reg.next_tid++;
        handle = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
        reg.next_handle += 8ULL;
        reg.handles.emplace(handle, obj);
        if (!suspended) {
            SpawnThreadWorker(obj);
        }
    }
    if (out_tid) *out_tid = obj->tid;
    return handle;
}

DWORD SCARLETT_MS_ABI HLE_SuspendThread(HANDLE hThread) noexcept {
    if (!hThread) return static_cast<DWORD>(-1);
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    if (hThread == GetCurrentThread()) {
        return 0U;
    }
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return static_cast<DWORD>(-1);
    }
    const DWORD prev = it->second->suspend_cnt;
    ++it->second->suspend_cnt;
    return prev;
}

HANDLE SCARLETT_MS_ABI HLE_OpenThread(
    DWORD /*dwDesiredAccess*/,
    BOOL /*bInheritHandle*/,
    DWORD dwThreadId) noexcept {
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    for (const auto& [h, obj] : reg.handles) {
        if (obj->kind == WaitableKind::Thread && obj->tid == dwThreadId) {
            auto clone = std::make_shared<WaitableObject>();
            clone->kind     = WaitableKind::Thread;
            clone->tid      = obj->tid;
            clone->finished = obj->finished;
            clone->exit_code= obj->exit_code;
            clone->priority = obj->priority;
            clone->affinity = obj->affinity;
            HANDLE out = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
            reg.next_handle += 8ULL;
            reg.handles.emplace(out, std::move(clone));
            return out;
        }
    }
    auto self_obj = std::make_shared<WaitableObject>();
    self_obj->kind = WaitableKind::Thread;
    self_obj->tid  = dwThreadId ? dwThreadId : GetCurrentThreadId();
    HANDLE out = reinterpret_cast<HANDLE>(static_cast<uintptr_t>(reg.next_handle));
    reg.next_handle += 8ULL;
    reg.handles.emplace(out, std::move(self_obj));
    return out;
}

int SCARLETT_MS_ABI HLE_GetThreadPriority(HANDLE hThread) noexcept {
    if (!hThread) return 0x7FFFFFFF; // THREAD_PRIORITY_ERROR_RETURN
    if (hThread == GetCurrentThread()) return 0;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return 0x7FFFFFFF;
    }
    return it->second->priority;
}

BOOL SCARLETT_MS_ABI HLE_SetThreadPriority(HANDLE hThread, int nPriority) noexcept {
    if (!hThread) return FALSE;
    if (hThread == GetCurrentThread()) return TRUE;
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return FALSE;
    }
    it->second->priority = nPriority;
    return TRUE;
}

namespace {
std::mutex g_cur_thread_aff_mtx;
GuestGroupAffinity g_cur_thread_aff{0xFFULL, 0U, {}};
} // namespace

BOOL SCARLETT_MS_ABI HLE_GetThreadGroupAffinity(
    HANDLE hThread,
    GuestGroupAffinity* GroupAffinity) noexcept {
    if (!hThread || !GroupAffinity) return FALSE;
    if (hThread == GetCurrentThread()) {
        std::scoped_lock lock(g_cur_thread_aff_mtx);
        *GroupAffinity = g_cur_thread_aff;
        return TRUE;
    }
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return FALSE;
    }
    *GroupAffinity = it->second->affinity;
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_SetThreadGroupAffinity(
    HANDLE hThread,
    const GuestGroupAffinity* GroupAffinity,
    GuestGroupAffinity* PreviousGroupAffinity) noexcept {
    if (!hThread || !GroupAffinity || GroupAffinity->Mask == 0ULL) return FALSE;
    if (hThread == GetCurrentThread()) {
        std::scoped_lock lock(g_cur_thread_aff_mtx);
        if (PreviousGroupAffinity) *PreviousGroupAffinity = g_cur_thread_aff;
        g_cur_thread_aff = *GroupAffinity;
        return TRUE;
    }
    auto& reg = GetWaitableRegistry();
    std::scoped_lock lock(reg.mtx);
    auto it = reg.handles.find(hThread);
    if (it == reg.handles.end() || it->second->kind != WaitableKind::Thread) {
        return FALSE;
    }
    if (PreviousGroupAffinity) *PreviousGroupAffinity = it->second->affinity;
    it->second->affinity = *GroupAffinity;
    return TRUE;
}

namespace {

struct CondVarState {
    std::mutex              mtx;
    std::condition_variable cv;
    uint64_t                epoch = 0ULL;
    uint64_t                single_wake_credits = 0ULL;
};

std::mutex g_cv_map_mtx;
std::unordered_map<PCONDITION_VARIABLE, std::shared_ptr<CondVarState>> g_cv_map;

std::shared_ptr<CondVarState> GetOrCreateCondVarState(PCONDITION_VARIABLE cv_key) {
    if (!cv_key) return nullptr;
    std::scoped_lock lock(g_cv_map_mtx);
    auto& slot = g_cv_map[cv_key];
    if (!slot) {
        slot = std::make_shared<CondVarState>();
    }
    return slot;
}

template <typename UnlockFn, typename LockFn>
BOOL WaitCondVarImpl(
    PCONDITION_VARIABLE ConditionVariable,
    DWORD dwMilliseconds,
    UnlockFn&& unlock_fn,
    LockFn&& lock_fn) noexcept {
    auto state = GetOrCreateCondVarState(ConditionVariable);
    if (!state) {
        HLE_SetLastError(87U);
        return FALSE;
    }

    std::unique_lock cv_lock(state->mtx);
    const uint64_t my_epoch = state->epoch;
    unlock_fn();

    auto wakeup_ready = [&]() noexcept {
        if (state->epoch != my_epoch) return true;
        if (state->single_wake_credits > 0ULL) {
            --state->single_wake_credits;
            return true;
        }
        return false;
    };

    bool signaled = false;
    if (dwMilliseconds == INFINITE) {
        state->cv.wait(cv_lock, wakeup_ready);
        signaled = true;
    } else {
        signaled = state->cv.wait_for(
            cv_lock, std::chrono::milliseconds(dwMilliseconds), wakeup_ready);
    }
    cv_lock.unlock();
    lock_fn();

    if (!signaled) {
        HLE_SetLastError(ERROR_TIMEOUT);
        return FALSE;
    }
    return TRUE;
}

} // namespace

void SCARLETT_MS_ABI HLE_InitializeConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept {
    if (!ConditionVariable) return;
    ConditionVariable->Ptr = nullptr;
    (void)GetOrCreateCondVarState(ConditionVariable);
}

void SCARLETT_MS_ABI HLE_WakeConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept {
    auto state = GetOrCreateCondVarState(ConditionVariable);
    if (!state) return;
    {
        std::scoped_lock lock(state->mtx);
        ++state->single_wake_credits;
    }
    state->cv.notify_one();
}

void SCARLETT_MS_ABI HLE_WakeAllConditionVariable(PCONDITION_VARIABLE ConditionVariable) noexcept {
    auto state = GetOrCreateCondVarState(ConditionVariable);
    if (!state) return;
    {
        std::scoped_lock lock(state->mtx);
        ++state->epoch;
    }
    state->cv.notify_all();
}

BOOL SCARLETT_MS_ABI HLE_SleepConditionVariableCS(
    PCONDITION_VARIABLE ConditionVariable,
    LPCRITICAL_SECTION CriticalSection,
    DWORD dwMilliseconds) noexcept {
    if (!ConditionVariable || !CriticalSection) {
        HLE_SetLastError(87U);
        return FALSE;
    }
    auto cs_mtx = GetOrCreateCriticalSectionMutex(CriticalSection, true);
    if (!cs_mtx) {
        HLE_SetLastError(87U);
        return FALSE;
    }
    return WaitCondVarImpl(
        ConditionVariable,
        dwMilliseconds,
        [&]() noexcept { cs_mtx->unlock(); },
        [&]() noexcept { cs_mtx->lock(); });
}

BOOL SCARLETT_MS_ABI HLE_SleepConditionVariableSRW(
    PCONDITION_VARIABLE ConditionVariable,
    SRWLOCK* SRWLock,
    DWORD dwMilliseconds,
    ULONG /*Flags*/) noexcept {
    if (!ConditionVariable || !SRWLock) {
        HLE_SetLastError(87U);
        return FALSE;
    }
    return WaitCondVarImpl(
        ConditionVariable,
        dwMilliseconds,
        [&]() noexcept { HLE_ReleaseSRWLockExclusive(SRWLock); },
        [&]() noexcept { HLE_AcquireSRWLockExclusive(SRWLock); });
}

}
