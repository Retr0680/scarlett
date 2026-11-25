#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dbghelp.h>
#include <cstdio>

#pragma comment(lib, "dbghelp.lib")

namespace scarlett::diag {

// Intercepts fatal guest exceptions, resolve local call stacks, and gracefully dump diagnostics
LONG WINAPI ProcessGuestCrashDump(PEXCEPTION_POINTERS ep) noexcept {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    
    // Ignore benign debugger and internal thread-naming signals
    if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C) {
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    std::fprintf(stderr, "\n=== SCARLETT COMPATIBILITY LAYER CRASH ANALYSIS ===\n");
    std::fprintf(stderr, "Exception Code: 0x%08lX\n", code);
    std::fprintf(stderr, "Fault Address:  0x%p\n", ep->ExceptionRecord->ExceptionAddress);

    if (code == EXCEPTION_ACCESS_VIOLATION) {
        const ULONG_PTR is_write = ep->ExceptionRecord->ExceptionInformation[0];
        const ULONG_PTR fault_va = ep->ExceptionRecord->ExceptionInformation[1];
        std::fprintf(stderr, "Violation Details: Thread attempted to %s memory at address 0x%016llX\n",
                     is_write ? "WRITE" : "READ", static_cast<unsigned long long>(fault_va));
        
        // Context Check: Detect if address is inside our mapped unified arena
        if (fault_va >= 0x0000020000000000ULL && fault_va < 0x0000021000000000ULL) {
            std::fprintf(stderr, "Diagnostic Note: Fault target lies within the 64 GB 'MEM_GRAPHICS' Unified Arena!\n"
                                 "                 This likely indicates a physical page mapping gap.\n");
        }
    }

    const auto* ctx = ep->ContextRecord;
    std::fprintf(stderr, "\n--- Register State ---\n");
    std::fprintf(stderr, "  RIP: 0x%016llX   RSP: 0x%016llX   RBP: 0x%016llX\n", ctx->Rip, ctx->Rsp, ctx->Rbp);
    std::fprintf(stderr, "  RAX: 0x%016llX   RBX: 0x%016llX   RCX: 0x%016llX\n", ctx->Rax, ctx->Rbx, ctx->Rcx);
    std::fprintf(stderr, "  RDX: 0x%016llX   RSI: 0x%016llX   RDI: 0x%016llX\n", ctx->Rdx, ctx->Rsi, ctx->Rdi);
    std::fprintf(stderr, "  R8 : 0x%016llX   R9 : 0x%016llX   R10: 0x%016llX\n", ctx->R8,  ctx->R9,  ctx->R10);

    // Dynamic Stack Backtrace using DbgHelp
    std::fprintf(stderr, "\n--- Call Stack Trace ---\n");
    SymInitialize(GetCurrentProcess(), nullptr, TRUE);

    STACKFRAME64 frame{};
    frame.AddrPC.Offset    = ctx->Rip;
    frame.AddrPC.Mode      = AddrModeFlat;
    frame.AddrStack.Offset = ctx->Rsp;
    frame.AddrStack.Mode   = AddrModeFlat;
    frame.AddrFrame.Offset = ctx->Rbp;
    frame.AddrFrame.Mode   = AddrModeFlat;

    DWORD machine_type = IMAGE_FILE_MACHINE_AMD64;
    HANDLE hThread      = GetCurrentThread();
    HANDLE hProcess     = GetCurrentProcess();

    int depth = 0;
    while (StackWalk64(machine_type, hProcess, hThread, &frame, const_cast<PCONTEXT>(ctx),
                       nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr) && depth < 20) {
        
        char symbol_buffer[sizeof(SYMBOL_INFO) + MAX_SYM_NAME * sizeof(char)] = {0};
        auto* symbol = reinterpret_cast<SYMBOL_INFO*>(symbol_buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen   = MAX_SYM_NAME;

        DWORD64 displacement = 0;
        if (SymFromAddr(hProcess, frame.AddrPC.Offset, &displacement, symbol)) {
            std::fprintf(stderr, "  [%d] %s + 0x%llX (PC: 0x%016llX)\n",
                         depth, symbol->Name, displacement, frame.AddrPC.Offset);
        } else {
            std::fprintf(stderr, "  [%d] UnknownModule (PC: 0x%016llX)\n", depth, frame.AddrPC.Offset);
        }
        depth++;
    }

    SymCleanup(hProcess);
    std::fprintf(stderr, "====================================================\n\n");

    return EXCEPTION_CONTINUE_SEARCH;
}

}