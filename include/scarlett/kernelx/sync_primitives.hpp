#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>
#include <atomic>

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

}