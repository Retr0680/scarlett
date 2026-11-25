#include "scarlett/win32_compat.hpp"
#include <cstdio>

namespace scarlett::diag {

LONG SCARLETT_MS_ABI ProcessGuestCrashDump(PEXCEPTION_POINTERS ep) noexcept {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;

    if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C) {
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    std::fprintf(stderr, "\n=== SCARLETT COMPATIBILITY LAYER CRASH ANALYSIS ===\n");
    std::fprintf(stderr, "Exception Code: 0x%08X\n", static_cast<unsigned int>(code));
    std::fprintf(stderr, "Fault Address:  0x%p\n", ep->ExceptionRecord->ExceptionAddress);

    if (code == EXCEPTION_ACCESS_VIOLATION) {
        const ULONG_PTR is_write = ep->ExceptionRecord->ExceptionInformation[0];
        const ULONG_PTR fault_va = ep->ExceptionRecord->ExceptionInformation[1];
        std::fprintf(stderr, "Violation Details: Thread attempted to %s memory at address 0x%016llX\n",
                     is_write ? "WRITE" : "READ", static_cast<unsigned long long>(fault_va));

        if (fault_va >= 0x0000020000000000ULL && fault_va < 0x0000021000000000ULL) {
            std::fprintf(stderr, "Diagnostic Note: Fault target lies within the 64 GB 'MEM_GRAPHICS' Unified Arena!\n"
                                 "                 This likely indicates a physical page mapping gap.\n");
        }
    }

    const auto* ctx = ep->ContextRecord;
    std::fprintf(stderr, "\n--- Register State ---\n");
    std::fprintf(stderr, "  RIP: 0x%016llX   RSP: 0x%016llX   RBP: 0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rip),
                 static_cast<unsigned long long>(ctx->Rsp),
                 static_cast<unsigned long long>(ctx->Rbp));
    std::fprintf(stderr, "  RAX: 0x%016llX   RBX: 0x%016llX   RCX: 0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rax),
                 static_cast<unsigned long long>(ctx->Rbx),
                 static_cast<unsigned long long>(ctx->Rcx));
    std::fprintf(stderr, "  RDX: 0x%016llX   RSI: 0x%016llX   RDI: 0x%016llX\n",
                 static_cast<unsigned long long>(ctx->Rdx),
                 static_cast<unsigned long long>(ctx->Rsi),
                 static_cast<unsigned long long>(ctx->Rdi));
    std::fprintf(stderr, "  R8 : 0x%016llX   R9 : 0x%016llX   R10: 0x%016llX\n",
                 static_cast<unsigned long long>(ctx->R8),
                 static_cast<unsigned long long>(ctx->R9),
                 static_cast<unsigned long long>(ctx->R10));

    std::fprintf(stderr, "====================================================\n\n");
    return EXCEPTION_CONTINUE_SEARCH;
}

}