#include "scarlett/kernelx/topology.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <algorithm>

namespace scarlett::kernelx {

uint64_t __stdcall HLE_XSystemGetActiveProcessorMask() noexcept {
    // Force the guest engine to believe it has exactly 14 Title CPU threads available,
    // protecting its internal worker pools from initializing out-of-bounds on high-core host setups.
    return 0x3FFF; 
}

uint32_t __stdcall HLE_XSystemGetProcessorCount() noexcept {
    return 14; 
}

uint32_t __stdcall HLE_XSystemGetProcessorIdForLogicalCore(uint32_t guest_logical_core) noexcept {
    SYSTEM_INFO sys_info{};
    GetSystemInfo(&sys_info);
    
    // Gracefully map the guest SMT request (0..13) modulo the actual host thread limit
    if (sys_info.dwNumberOfProcessors > 0) {
        return guest_logical_core % sys_info.dwNumberOfProcessors;
    }
    return guest_logical_core;
}

}