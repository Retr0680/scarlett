#pragma once
#include <cstdint>
#include <atomic>

namespace scarlett::kernelx {

// 64-bit aligned, ABI-compliant Game Core spinlock representation
struct alignas(8) XboxSpinLock {
    std::atomic<uint32_t> lock_value{0}; // 0 = Free, 1 = Locked
    uint32_t              owner_thread{0};
};
static_assert(sizeof(XboxSpinLock) == 8, "XboxSpinLock must be exactly 8 bytes (64-bit alignment)");

// Acquires an lightweight Xbox-style spinlock using a yielding atomic exchange
void __stdcall HLE_XAcquireSpinLock(XboxSpinLock* lock) noexcept;

// Releases the spinlock cleanly with release memory ordering
void __stdcall HLE_XReleaseSpinLock(XboxSpinLock* lock) noexcept;

// High-performance thread yield wrapper optimizing spin loops on Zen/Intel hosts
inline void CpuYield() noexcept {
#if defined(_M_AMD64) || defined(__x86_64__)
    __asm__ __volatile__("pause" ::: "memory");
#endif
}

}