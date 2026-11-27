#include "scarlett/diag/cache_sync.hpp"
#include "scarlett/win32_compat.hpp"

namespace scarlett::diag {

void InstructionCacheSync::SynchronizeRange(void* address, size_t size_bytes) noexcept {
    if (!address || size_bytes == 0) return;

#if defined(__x86_64__) || defined(_M_AMD64)
    __asm__ __volatile__("sfence" ::: "memory");
#endif

    FlushInstructionCache(GetCurrentProcess(), address, size_bytes);
}

}