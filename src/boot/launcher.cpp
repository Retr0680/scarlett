#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"

#include <cstdint>
#include <cstdio>
#include <filesystem>

int main(int argc, char** argv) {
    std::fprintf(stdout,
        "====================================================================\n"
        "  ScarlettHLE - Xbox Series X|S (Gen9) Compatibility Runtime (Linux)\n"
        "====================================================================\n");

    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path_to_xbox_gamecore_exe_or_xvc>\n", argv[0]);
        return 1;
    }

    const std::filesystem::path pkg_path = std::filesystem::absolute(argv[1]);
    if (!std::filesystem::exists(pkg_path)) {
        std::fprintf(stderr, "[BOOT] Fatal: Target package not found: %s\n", pkg_path.string().c_str());
        return 1;
    }

    // 1. Mount Virtual Volumes (G:\, D:\, T:\) relative to the package directory
    scarlett::xstorage::VirtualVolumeRouter::Initialize(pkg_path.parent_path());

    // 2. Reserve 64 GB Unified Memory Arena & bind to KernelX allocator
    scarlett::vmem::UnifiedMemoryManager vmem;
    if (auto res = vmem.Initialize(); !res) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to reserve 64 GB Unified Memory Arena.\n");
        return 1;
    }
    const uintptr_t arena_base = reinterpret_cast<uintptr_t>(vmem.GetArenaBase());
    scarlett::kernelx::BindGlobalUnifiedMemoryManager(&vmem);

    // 3. Initialize GX12 (D3D12X -> Host Vulkan 1.3) GPU device context
    scarlett::gx12::D3D12XBOX_CREATE_DEVICE_PARAMETERS dev_params{};
    dev_params.Version = 12U;
    scarlett::gx12::Gx12Context gx12_ctx;
    if (FAILED(gx12_ctx.Initialize(arena_base, &dev_params))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize Gx12Context.\n");
        return 1;
    }

    // 4. Initialize Guest x86-64 TEB/PEB environment & bind default ms_abi HLE thunks
    scarlett::cpu::GuestThreadContext guest_thread(0x020002000000ULL, &gx12_ctx);
    if (!guest_thread.InitializeThreadEnvironment()) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize GuestThreadContext.\n");
        return 1;
    }

    scarlett::loader::PeXvcLoader loader;
    guest_thread.BindDefaultHleThunks(loader);

    // 5. Load PE32+ executable or XVC (`msft-xvd`) package into the 64 GB arena
    constexpr uint64_t kDefaultImageBase = 0x020001800000ULL;
    scarlett::loader::LoadedImage image{};
    if (!loader.LoadFromFile(pkg_path.string(), kDefaultImageBase, image)) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to load PE32+/XVC image: %s\n", pkg_path.string().c_str());
        return 1;
    }

    std::fprintf(stdout,
        "[BOOT] Loaded %s Image @ 0x%012llX (Entry=0x%012llX, Sections=%zu, Relocs=%u, Imports=%u)\n",
        image.from_xvc_package ? "XVC+PE32+" : "PE32+",
        static_cast<unsigned long long>(image.mapped_base),
        static_cast<unsigned long long>(image.entry_point_va),
        image.sections.size(),
        image.relocs_applied,
        image.imports_resolved);

    // 6. Execute Guest EntryPoint (`ms_abi` + GS TEB swap)
    std::fprintf(stdout, "[BOOT] Jumping to Guest EntryPoint...\n\n");
    std::fflush(stdout);

    const uint64_t guest_exit = guest_thread.ExecuteEntryPoint(image.entry_point_va, image.mapped_base);
    const int exit_code = static_cast<int>(static_cast<uint32_t>(guest_exit));

    std::fprintf(stdout, "\n[BOOT] Guest returned cleanly with exit code: %d (0x%llX)\n",
                 exit_code, static_cast<unsigned long long>(guest_exit));
    return exit_code;
}
