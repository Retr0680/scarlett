#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scarlett/gx12/mmio_virtualizer.hpp"
#include <cstdio>

namespace scarlett::diag {

// Reference to active MMIO helper
static gx12::MmioVirtualizer* g_mmio_virtualizer = nullptr;

void SetMmioVirtualizer(gx12::MmioVirtualizer* mmio) {
    g_mmio_virtualizer = mmio;
}

LONG WINAPI ProcessMmioRecovery(PEXCEPTION_POINTERS ep) noexcept {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;

    if (code == EXCEPTION_ACCESS_VIOLATION) {
        const bool is_write      = ep->ExceptionRecord->ExceptionInformation[0] != 0;
        const void* faulting_va  = reinterpret_cast<const void*>(ep->ExceptionRecord->ExceptionInformation[1]);
        
        if (g_mmio_virtualizer) {
            // Fetch write register context from RAX/RCX during a MOV instruction
            const uint32_t register_val = static_cast<uint32_t>(ep->ContextRecord->Rax);
            
            if (g_mmio_virtualizer->HandleAccessViolation(const_cast<void*>(faulting_va), is_write, register_val)) {
                
                // Advanced instruction pointer forward past the executing MOV instruction (typically 6 bytes)
                ep->ContextRecord->Rip += 6; 
                return EXCEPTION_CONTINUE_EXECUTION; // Safely restart without crashing!
            }
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

}