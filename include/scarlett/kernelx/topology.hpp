#pragma once
#include <cstdint>

namespace scarlett::kernelx {

// Exact GDK/Xbox Series X SMT Topology Mask (Zen 2, 8 Cores / 16 Threads)
// Cores 0..6 (Threads 0..13) are allocated for Title execution
// Core 7 (Threads 14..15) is reserved for System OS background operations
struct XboxProcessorTopology {
    uint32_t logical_core_count  = 16;
    uint32_t title_affinity_mask = 0x3FFF; // Binary: 0011 1111 1111 1111 (First 14 threads)
    uint32_t system_affinity_mask = 0xC000; // Binary: 1100 0000 0000 0000 (Last 2 threads)
};

// Implements HLE mapping of Xbox logical core masks to host CPU configurations safely
uint64_t __stdcall HLE_XSystemGetActiveProcessorMask() noexcept;
uint32_t __stdcall HLE_XSystemGetProcessorCount() noexcept;

// Maps guest title core-pinning requests to safe host SMT pairings
uint32_t __stdcall HLE_XSystemGetProcessorIdForLogicalCore(uint32_t guest_logical_core) noexcept;

}