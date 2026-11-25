#pragma once
#include <cstdint>
#include <cstddef>

namespace scarlett::diag {

class InstructionCacheSync {
public:
    // Synchronizes the Instruction Cache (I-Cache) across SMT cores for a modified memory range
    static void SynchronizeRange(void* address, size_t size_bytes) noexcept;

    // Forces a full memory fence to prevent out-of-order execution across threads
    static inline void MemoryFence() noexcept {
#if defined(_M_AMD64) || defined(__x86_64__)
        __asm__ __volatile__("mfence" ::: "memory");
#endif
    }
};

}