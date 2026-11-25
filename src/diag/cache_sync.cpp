#include "scarlett/diag/cache_sync.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

namespace scarlett::diag {

void InstructionCacheSync::SynchronizeRange(void* address, size_t size_bytes) noexcept {
    if (!address || size_bytes == 0) return;

    // 1. Enforce memory store fence so all writes to the JIT block are globally visible
    _mm_sfence();

    // 2. Instruct the host OS to invalidate the cached instruction pipelines for the address range
    FlushInstructionCache(GetCurrentProcess(), address, size_bytes);
}

}