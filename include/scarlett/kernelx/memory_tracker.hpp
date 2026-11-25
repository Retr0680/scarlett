#pragma once
#include <cstdint>

namespace scarlett::kernelx {

// Exact GDK Title Memory Information Block ABI Layout
struct XboxTitleMemoryInfo {
    uint64_t available_bytes;       // Total physical budget (typically 10 GB optimal pool on Series X)
    uint64_t used_bytes;            // Total currently committed in our UnifiedMemoryManager
    uint64_t peak_used_bytes;       // High-water mark tracking
    uint64_t limit_bytes;           // Absolute physical ceiling
};
static_assert(sizeof(XboxTitleMemoryInfo) == 32, "XboxTitleMemoryInfo ABI alignment mismatch");

// Simulates physical page metrics for Game Core
void __stdcall HLE_GetTitleMemoryInfo(XboxTitleMemoryInfo* pMemoryInfo) noexcept;

}