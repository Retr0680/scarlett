#include "scarlett/loader/pe_mapper.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include <cstdio>
#include <filesystem>

#if defined(__linux__)
    #include <sys/syscall.h>
    #include <asm/prctl.h>
    #include <sys/prctl.h>
    #ifndef ARCH_SET_GS
        #define ARCH_SET_GS 0x1001
    #endif
#endif

struct SyntheticWin64Teb {
    void* stack_base;
    void* stack_limit;
    void* sub_system_tib;
    void* fiber_data;
    void* arbitrary_user_pointer;
    SyntheticWin64Teb* self;              // Offset +0x30
    void* environment_pointer;
    uint32_t process_id;
    uint32_t thread_id;
    void* active_rpc_handle;
    void* tls_array_ptr;                 // Offset +0x58
};

int main(int argc, char** argv) {
    std::fprintf(stdout,
        "====================================================================\n"
        "  ScarlettHLE - Xbox Series X|S (Gen9) Compatibility Runtime (Linux)\n"
        "====================================================================\n");

    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path_to_xbox_gamecore_pe64.exe>\n", argv[0]);
        return 1;
    }

    const std::filesystem::path exe_path = std::filesystem::absolute(argv[1]);
    if (!std::filesystem::exists(exe_path)) {
        std::fprintf(stderr, "[BOOT] Fatal: Target executable not found: %s\n", exe_path.string().c_str());
        return 1;
    }

    // 1. Mount Virtual Volumes (G:\, D:\, T:\) relative to the executable's directory
    scarlett::xstorage::VirtualVolumeRouter::Initialize(exe_path.parent_path());

    // 2. Initialize 64 GB Unified Memory Arena & Bind to KernelX Allocator
    scarlett::vmem::UnifiedMemoryManager vmem;
    if (auto res = vmem.Initialize(); !res) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to reserve 64 GB Unified Memory Arena.\n");
        return 1;
    }
    scarlett::kernelx::BindGlobalUnifiedMemoryManager(&vmem);

    // 3. Initialize Dynamic Syscall / Unimplemented Import Tracer
    scarlett::diag::SyscallTracer tracer;

    // 4. Create Export Resolver Lambda matching 'ExportLookupFn' (expects exactly 2 arguments)
    auto resolver = [&](std::string_view dll_name, std::string_view func_name) -> void* {
        if (void* resolved = scarlett::kernelx::ResolveMasterScarlettExport(dll_name, func_name)) {
            return resolved;
        }
        return tracer.CreateDiagnosticStub(dll_name, func_name, 0);
    };

    // 5. Construct PeMapper with resolver args
    scarlett::loader::PeMapper mapper(tracer, resolver);
    auto mapped_res = mapper.MapImage(exe_path);

    if (!mapped_res) {
        std::fprintf(stderr, "[BOOT] Fatal: PE32+ mapping failed.\n");
        return 1;
    }

    const auto& image = *mapped_res;
    std::fprintf(stdout, "[BOOT] Mapped PE32+ Image successfully. EntryPoint: %p\n", image.entry_point);

    // 6. Allocate thread-local Synthetic Win64 TEB block
    thread_local SyntheticWin64Teb teb{};
    teb.self          = &teb;
    teb.tls_array_ptr = &teb;

    // 7. Bind GS register base and jump immediately with NO intermediate printf/library calls!
    std::fprintf(stdout, "[BOOT] Binding GS register and jumping to Guest PE64 AddressOfEntryPoint...\n\n");
    std::fflush(stdout);

#if defined(__linux__)
    // Explicit system call setting the hardware GS base register
    syscall(SYS_arch_prctl, ARCH_SET_GS, &teb);
#endif

    using GuestEntryPointFn = int (SCARLETT_MS_ABI *)();
    auto guest_entry = reinterpret_cast<GuestEntryPointFn>(image.entry_point);

    const int guest_exit_code = guest_entry();
    
    std::fprintf(stdout, "\n[BOOT] Guest PE64 returned cleanly with exit code: %d\n", guest_exit_code);
    return guest_exit_code;
}