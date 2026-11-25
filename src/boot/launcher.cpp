#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/loader/pe_mapper.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>

namespace scarlett::kernelx {
    void SetMemoryManager(vmem::UnifiedMemoryManager* vmem);
    void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name);
}

// Global exception filter registered in Phase 8
namespace scarlett::diag {
    LONG WINAPI ProcessGuestCrashDump(PEXCEPTION_POINTERS ep) noexcept;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        std::fprintf(stderr, "Usage: scarlett_boot <path_to_gdk_mount> <path_to_title_executable>\n");
        return 1;
    }

    // 1. Register our Vectored Exception Handler to intercept faults in MEM_GRAPHICS
    AddVectoredExceptionHandler(1, &scarlett::diag::ProcessGuestCrashDump);

    // 2. Initialize the Virtual Volume Router to redirect G:\, D:\, and T:\ drives
    scarlett::xstorage::VirtualVolumeRouter::Initialize(argv[1]);

    // 3. Initialize the 64 GB Unified Virtual Memory Arena
    scarlett::vmem::UnifiedMemoryManager vmem;
    if (!vmem.Initialize()) {
        std::fprintf(stderr, "[BOOT] Failed to allocate the contiguous 64 GB placeholder arena.\n");
        return 1;
    }
    scarlett::kernelx::SetMemoryManager(&vmem);

    // 4. Resolve the PE header layouts and link our clean-room HLE DLL stubs
    scarlett::diag::SyscallTracer tracer;
    scarlett::loader::PeMapper mapper(tracer, &scarlett::kernelx::ResolveMasterScarlettExport);

    auto mod_res = mapper.MapImage(argv[2]);
    if (!mod_res) {
        std::fprintf(stderr, "[BOOT] PE Mapping failed for target executable with error %u\n",
                     static_cast<uint32_t>(mod_res.error()));
        return 1;
    }

    std::fprintf(stdout, "[BOOT] Native mapping successfully finalized for '%s'.\n"
                         "       Jumping to entry point at 0x%p. Entering Game Core Main Loop...\n\n",
                 argv[2], mod_res->entry_point);

    // 5. Transfer execution control natively over to the guest Game Core entry point
    using EntryPointFn = int(__stdcall*)();
    auto entry = reinterpret_cast<EntryPointFn>(mod_res->entry_point);
    return entry();
}