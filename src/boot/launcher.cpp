#include "scarlett/loader/pe_mapper.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include <cstdio>
#include <filesystem>

// We fall back to native GS register setup directly if the helper is not exposed
#if defined(__linux__)
    #include <sys/syscall.h>
    #include <asm/prctl.h>
    #include <sys/prctl.h>
    #ifndef ARCH_SET_GS
        #define ARCH_SET_GS 0x1001
    #endif
#endif

// Thread Environment Block structure to map GS
struct SyntheticWin64Teb {
    void* stack_base;
    void* stack_limit;
    void* sub_system_tib;
    void* fiber_data;
    void* arbitrary_user_pointer;
    SyntheticWin64Teb* self;
    void* environment_pointer;
    uint32_t process_id;
    uint32_t thread_id;
    void* active_rpc_handle;
    void* tls_array_ptr; // Must be strictly at +0x58
};

static void SetupThreadTeb() {
#if defined(__linux__)
    thread_local SyntheticWin64Teb teb{};
    teb.self = &teb;
    teb.tls_array_ptr = &teb;
    syscall(SYS_arch_prctl, ARCH_SET_GS, &teb);
#endif
}

int main(int argc, char** argv) {
    std::fprintf(stdout,
        "====================================================================\n"
        "  ScarlettHLE - Xbox Series X|S (Gen9) Compatibility Runtime (Linux)\n"
        "====================================================================\n");

    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path_to_xbox_gamecore_pe64.exe>\n", argv[0]);
        return 1;
    }

    const std::filesystem::path exe_path = std::filesystem::absolute(argv);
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
    auto resolver = [&](std::string_view dll_name, std::string_view func_name, uint16_t ordinal) -> void* {
        if (void* resolved = scarlett::kernelx::ResolveMasterScarlettExport(dll_name, func_name)) {
            return resolved;
        }
        return tracer.CreateDiagnosticStub(dll_name, func_name, ordinal);
    };

    // 5. Construct PeMapper with resolver args
    scarlett::loader::PeMapper mapper(tracer, resolver);
    auto mapped_res = mapper.MapImage(exe_path); // Invoke your MapImage loader method

    if (!mapped_res) {
        std::fprintf(stderr, "[BOOT] Fatal: PE32+ mapping failed.\n");
        return 1;
    }

    const auto& image = *mapped_res;
    std::fprintf(stdout,
        "[BOOT] Mapped PE32+ Image at base %p (Size: %zu bytes, EntryPoint: %p)\n",
        image.base_address, image.image_size, image.entry_point);

    // 6. Setup synthetic Win64 TEB on GS base
    SetupThreadTeb();

    // 7. Jump into Guest PE64 EntryPoint (ms_abi)
    std::fprintf(stdout, "[BOOT] Jumping to Guest PE64 AddressOfEntryPoint (%p)...\n", image.entry_point);
    using GuestEntryPointFn = int (SCARLETT_MS_ABI *)();
    auto guest_entry = reinterpret_cast<GuestEntryPointFn>(image.entry_point);

    const int guest_exit_code = guest_entry();
    std::fprintf(stdout, "[BOOT] Guest PE64 returned cleanly with exit code: %d\n", guest_exit_code);
    return guest_exit_code;
}