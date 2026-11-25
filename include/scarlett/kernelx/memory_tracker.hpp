#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>

namespace scarlett::kernelx {

struct XboxTitleMemoryInfo {
    uint64_t available_bytes;
    uint64_t used_bytes;
    uint64_t peak_used_bytes;
    uint64_t limit_bytes;
};
static_assert(sizeof(XboxTitleMemoryInfo) == 32, "XboxTitleMemoryInfo ABI alignment mismatch");

void SCARLETT_MS_ABI HLE_GetTitleMemoryInfo(XboxTitleMemoryInfo* pMemoryInfo) noexcept;

}