#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>

namespace scarlett::kernelx {

struct XboxProcessorTopology {
    uint32_t logical_core_count   = 16;
    uint32_t title_affinity_mask  = 0x3FFF;
    uint32_t system_affinity_mask = 0xC000;
};

uint64_t SCARLETT_MS_ABI HLE_XSystemGetActiveProcessorMask() noexcept;
uint32_t SCARLETT_MS_ABI HLE_XSystemGetProcessorCount() noexcept;
uint32_t SCARLETT_MS_ABI HLE_XSystemGetProcessorIdForLogicalCore(uint32_t guest_logical_core) noexcept;

}