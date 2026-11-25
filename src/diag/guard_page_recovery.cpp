#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/loader/seh_translator.hpp"
#include <cstdio>

namespace scarlett::diag {

// Reference to global physical-virtual memory manager from Phase 1
extern vmem::UnifiedMemoryManager* g_vmem;

LONG WINAPI ProcessGuardPageRecovery(PEXCEPTION_POINTERS ep) noexcept {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;

    if (code == STATUS_GUARD_PAGE_VIOLATION || code == EXCEPTION_ACCESS_VIOLATION) {
        const ULONG_PTR fault_va = ep->ExceptionRecord->ExceptionInformation[1];
        
        // Check if the fault occurred in our 64 GB MEM_GRAPHICS unified memory space
        if (g_vmem && fault_va >= reinterpret_cast<uintptr_t>(g_vmem->GetArenaBase()) &&
            fault_va < reinterpret_cast<uintptr_t>(g_vmem->GetArenaBase()) + vmem::UnifiedMemoryManager::kVirtualArenaSize) {

            // Align fault address to 64 KB physical allocation granularity
            void* aligned_guest_va = reinterpret_cast<void*>(fault_va & ~(vmem::UnifiedMemoryManager::kGranularity64K - 1));

            std::fprintf(stdout, "[VEH_RECOVERY] Intercepted page fault at 0x%016llX. Allocating physical backing on-demand...\n",
                         static_cast<unsigned long long>(fault_va));

            // Dynamically allocate and map the physical page target in-flight
            auto phys_res = g_vmem->AllocatePhysicalPages(
                vmem::UnifiedMemoryManager::kGranularity64K,
                vmem::UnifiedMemoryManager::kGranularity64K,
                vmem::kPageGraphics);

            if (phys_res) {
                auto map_res = g_vmem->MapVirtualPages(
                    aligned_guest_va,
                    vmem::UnifiedMemoryManager::kGranularity64K,
                    *phys_res,
                    0,
                    vmem::kPageReadWrite | vmem::kPageGraphics);

                if (map_res) {
                    std::fprintf(stdout, "[VEH_RECOVERY] Successfully mapped physical pages to 0x%p. Resuming guest...\n",
                                 aligned_guest_va);
                    return EXCEPTION_CONTINUE_EXECUTION; // Restart faulting instruction safely!
                }
            }
        }
    }

    // Pass up to the crash handler or debugger if we can't recover
    return EXCEPTION_CONTINUE_SEARCH;
}

}