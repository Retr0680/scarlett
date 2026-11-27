#include "scarlett/loader/pe_mapper.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include <cstddef>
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

// Exact Windows 64-bit TEB / NT_TIB64 binary layout
struct SyntheticWin64Teb {
    void*               exception_list;         // +0x00
    void*               stack_base;             // +0x08
    void*               stack_limit;            // +0x10
    void*               sub_system_tib;         // +0x18
    void*               fiber_data;             // +0x20
    void*               arbitrary_user_pointer; // +0x28
    SyntheticWin64Teb*  self;                   // +0x30 (NT_TIB.Self)
    void*               environment_pointer;    // +0x38
    uint64_t            process_id;             // +0x40 (CLIENT_ID.UniqueProcess - 64-bit HANDLE)
    uint64_t            thread_id;              // +0x48 (CLIENT_ID.UniqueThread  - 64-bit HANDLE)
    void*               active_rpc_handle;      // +0x50
    void*               tls_array_ptr;          // +0x58 (TEB.ThreadLocalStoragePointer)
    void*               peb_ptr;                // +0x60 (TEB.ProcessEnvironmentBlock)
    uint32_t            last_error_value;       // +0x68 (TEB.LastErrorValue)
    uint32_t            pad0;                   // +0x6C
    void*               tls_slots[64];          // +0x70 (Static TLS array backing)
};

static_assert(offsetof(SyntheticWin64Teb, self) == 0x30,
              "Win64 TEB Self pointer must be strictly at GS:[0x30]");
static_assert(offsetof(SyntheticWin64Teb, tls_array_ptr) == 0x58,
              "Win64 TEB ThreadLocalStoragePointer must be strictly at GS:[0x58]");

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

    // 4. Create Export Resolver Lambda matching 'ExportLookupFn'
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

    // 6. Allocate thread-local Synthetic Win64 TEB block with verified +0x30 and +0x58 offsets
    thread_local SyntheticWin64Teb teb{};
    teb.self          = &teb;
    teb.process_id    = 0x1000;
    teb.thread_id     = GetCurrentThreadId();
    teb.tls_array_ptr = teb.tls_slots;
    teb.tls_slots[0]  = &teb;

    // 7. Bind GS register base and jump into Guest PE64 EntryPoint (ms_abi)
    std::fprintf(stdout, "[BOOT] Binding GS register and jumping to Guest PE64 AddressOfEntryPoint...\n\n");
    std::fflush(stdout);

#if defined(__linux__)
    syscall(SYS_arch_prctl, ARCH_SET_GS, &teb);
#endif

    using GuestEntryPointFn = int (SCARLETT_MS_ABI *)();
    auto guest_entry = reinterpret_cast<GuestEntryPointFn>(image.entry_point);

    const int guest_exit_code = guest_entry();

    std::fprintf(stdout, "\n[BOOT] Guest PE64 returned cleanly with exit code: %d\n", guest_exit_code);
    return guest_exit_code;
}