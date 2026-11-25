// src/boot/main.cpp
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/loader/pe_mapper.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace scarlett::kernelx {
    void SetMemoryManager(vmem::UnifiedMemoryManager* vmem);
    void* LookupHleExport(std::string_view dll_name, std::string_view func_name);
}

static LONG WINAPI ScarlettVectoredExceptionHandler(PEXCEPTION_POINTERS ep) {
    const DWORD code = ep->ExceptionRecord->ExceptionCode;
    // Ignore benign Win32 thread-naming exceptions (0x406D1388) and OutputDebugString
    if (code == 0x406D1388 || code == DBG_PRINTEXCEPTION_C || code == DBG_PRINTEXCEPTION_WIDE_C) {
        return EXCEPTION_CONTINUE_EXECUTION;
    }

    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_ILLEGAL_INSTRUCTION) {
        const auto* ctx = ep->ContextRecord;
        std::fprintf(stderr,
            "\n[FATAL GUEST EXCEPTION 0x%08lX] RIP=0x%016llX | Faulting VA=0x%016llX\n"
            "  RAX=0x%016llX RBX=0x%016llX RCX=0x%016llX RDX=0x%016llX\n"
            "  RSI=0x%016llX RDI=0x%016llX R8 =0x%016llX R9 =0x%016llX\n"
            "  RSP=0x%016llX RBP=0x%016llX\n",
            code, ctx->Rip, ep->ExceptionRecord->ExceptionInformation[1],
            ctx->Rax, ctx->Rbx, ctx->Rcx, ctx->Rdx,
            ctx->rsi, ctx->Rdi, ctx->R8,  ctx->R9,
            ctx->Rsp, ctx->Rbp);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char** argv) {
    if (argc < 2) {
        std::fprintf(stderr, "Usage: scarlett_boot <path_to_gamecore_exe>\n");
        return 1;
    }

    AddVectoredExceptionHandler(1, &ScarlettVectoredExceptionHandler);

    scarlett::vmem::UnifiedMemoryManager vmem;
    if (!vmem.Initialize()) {
        std::fprintf(stderr, "[BOOT] Failed to reserve 64 GB placeholder arena.\n");
        return 1;
    }
    scarlett::kernelx::SetMemoryManager(&vmem);

    scarlett::diag::SyscallTracer tracer;
    scarlett::loader::PeMapper mapper(tracer, &scarlett::kernelx::LookupHleExport);

    auto mod_res = mapper.MapImage(argv[1]);
    if (!mod_res) {
        std::fprintf(stderr, "[BOOT] PE Mapping failed with error code %u\n",
                     static_cast<uint32_t>(mod_res.error()));
        return 1;
    }

    std::fprintf(stdout, "[BOOT] Mapped %s at 0x%p (Entry: 0x%p). Transferring control...\n",
                 argv[1], mod_res->image_base, mod_res->entry_point);

    using EntryPointFn = int(__stdcall*)();
    auto entry = reinterpret_cast<EntryPointFn>(mod_res->entry_point);
    return entry();
}