#include "scarlett/diag/cache_sync.hpp"
#include "scarlett/win32_compat.hpp"
#include <x86intrin.h>

namespace scarlett::diag {

void InstructionCacheSync::SynchronizeRange(void* address, size_t size_bytes) noexcept {
    if (!address || size_bytes == 0) return;

    _mm_sfence();
    FlushInstructionCache(GetCurrentProcess(), address, size_bytes);
}

}