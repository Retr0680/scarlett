#include "scarlett/kernelx/memory_tracker.hpp"
#include <atomic>

namespace scarlett::kernelx {

// Track a simulated 10 GB optimal GPU/CPU heap pool out of Series X's 16 GB unified RAM
static constexpr uint64_t kSimulatedTitleMemoryLimit = 10ULL * 1024 * 1024 * 1024;
static std::atomic<uint64_t> g_SimulatedAllocationCount{128ULL * 1024 * 1024}; // Start with 128 MB baseline

void __stdcall HLE_GetTitleMemoryInfo(XboxTitleMemoryInfo* pMemoryInfo) noexcept {
    if (!pMemoryInfo) return;

    const uint64_t currently_allocated = g_SimulatedAllocationCount.load(std::memory_order_relaxed);

    pMemoryInfo->available_bytes = kSimulatedTitleMemoryLimit - currently_allocated;
    pMemoryInfo->used_bytes      = currently_allocated;
    pMemoryInfo->peak_used_bytes = currently_allocated;
    pMemoryInfo->limit_bytes     = kSimulatedTitleMemoryLimit;
}

}