#include "scarlett/kernelx/sync_primitives.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace scarlett::kernelx {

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
                // Prevent hard lockups on highly oversubscribed host processors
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

}