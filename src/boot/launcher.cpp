#include "scarlett/loader/pe_mapper.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include <cstdio>
#include <filesystem>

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

    // 4. Map Guest PE32+ Image, Apply Relocations, & Patch IAT
    scarlett::loader::PeMapper mapper;
    auto mapped_res = mapper.LoadExecutable(
        exe_path,
        [&](std::string_view dll_name, std::string_view func_name, uint16_t ordinal) -> void* {
            if (void* resolved = scarlett::kernelx::ResolveMasterScarlettExport(dll_name, func_name)) {
                std::fprintf(stdout, "[IAT_BIND] %.*s!%.*s -> %p\n",
                             static_cast<int>(dll_name.size()), dll_name.data(),
                             static_cast<int>(func_name.size()), func_name.data(),
                             resolved);
                return resolved;
            }
            std::fprintf(stdout, "[IAT_STUB] %.*s!%.*s (Ord:%u) -> SyscallTracer JIT Thunk\n",
                         static_cast<int>(dll_name.size()), dll_name.data(),
                         static_cast<int>(func_name.size()), func_name.data(),
                         ordinal);
            return tracer.CreateDiagnosticStub(dll_name, func_name, ordinal);
        });

    if (!mapped_res) {
        std::fprintf(stderr, "[BOOT] Fatal: PE32+ mapping failed with LoadError=%d\n",
                     static_cast<int>(mapped_res.error()));
        return 1;
    }

    const auto& image = *mapped_res;
    std::fprintf(stdout,
        "[BOOT] Mapped PE32+ Image at base %p (Size: %zu bytes, EntryPoint: %p)\n",
        image.base_address, image.image_size, image.entry_point);

    // 5. Initialize Synthetic Win64 TEB on GS Segment Base & Run Static TLS Callbacks
    scarlett::loader::EnsureLinuxThreadTebInitialized(image.base_address);
    scarlett::loader::PeMapper::ExecuteTlsCallbacks(image);

    // 6. Jump across the ABI boundary into Guest PE64 EntryPoint (ms_abi)
    std::fprintf(stdout, "[BOOT] Jumping to Guest PE64 AddressOfEntryPoint (%p)...\n", image.entry_point);
    using GuestEntryPointFn = int (SCARLETT_MS_ABI *)();
    auto guest_entry = reinterpret_cast<GuestEntryPointFn>(image.entry_point);

    const int guest_exit_code = guest_entry();
    std::fprintf(stdout, "[BOOT] Guest PE64 returned cleanly with exit code: %d\n", guest_exit_code);
    return guest_exit_code;
}