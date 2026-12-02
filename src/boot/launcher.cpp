#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xgr/acp_audio_hle.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/spatial_audio.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/xstorage/xstorage_queue.hpp"

#include <SDL3/SDL.h>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <memory>

namespace scarlett::kernelx {
HRESULT SCARLETT_MS_ABI HLE_XSpatialAudioCreateClient(REFIID riid, void** ppClient);
}

namespace {

struct RuntimeSubsystems {
    scarlett::vmem::UnifiedMemoryManager              vmem;
    scarlett::xgr::XTaskQueueHandle                   task_queue       = nullptr;
    uint64_t                                          default_user     = 0ULL;
    std::unique_ptr<scarlett::xstorage::XboxDirectStorageQueue> dstorage_queue;
    scarlett::gx12::Gx12Context                       gx12_ctx;
    std::unique_ptr<scarlett::gx12::ScarlettDisplayEngine> display_engine;
    scarlett::xgr::IXAudio2*                          xaudio2          = nullptr;
    scarlett::xgr::IXAudio2MasteringVoice*            mastering_voice  = nullptr;
    IUnknown*                                         spatial_audio    = nullptr;
    IUnknown*                                         game_input       = nullptr;
    bool                                              vmem_bound       = false;

    ~RuntimeSubsystems() {
        Shutdown();
    }

    void Shutdown() noexcept {
        if (game_input) {
            game_input->Release();
            game_input = nullptr;
        }
        if (spatial_audio) {
            spatial_audio->Release();
            spatial_audio = nullptr;
        }
        if (mastering_voice) {
            mastering_voice->DestroyVoice();
            mastering_voice = nullptr;
        }
        if (xaudio2) {
            xaudio2->Release();
            xaudio2 = nullptr;
        }
        if (dstorage_queue) {
            dstorage_queue->WaitForIdle();
            dstorage_queue.reset();
        }
        gx12_ctx.AttachDisplayEngine(nullptr);
        display_engine.reset();
        if (default_user != 0ULL) {
            scarlett::xgr::HLE_XUserCloseHandle(default_user);
            default_user = 0ULL;
        }
        if (task_queue) {
            scarlett::xgr::HLE_XTaskQueueCloseHandle(task_queue);
            task_queue = nullptr;
        }
        if (vmem_bound) {
            scarlett::kernelx::BindGlobalUnifiedMemoryManager(nullptr);
            vmem_bound = false;
        }
        SDL_Quit();
        std::fprintf(stdout, "[BOOT] Clean teardown of audio, display, queues, and VMEM complete.\n");
    }
};

} // namespace

int main(int argc, char** argv) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);
    std::fprintf(stdout,
        "====================================================================\n"
        "  ScarlettHLE - Xbox Series X|S (Gen9) Compatibility Runtime (Linux)\n"
        "====================================================================\n");

    if (argc < 2) {
        std::fprintf(stderr, "Usage: %s <path_to_exe_or_xvc_or_game_dir> [--content <dir>] [--save <dir>] [--scratch <dir>] [--allow-unresolved-imports] [--strict-imports]\n", argv[0]);
        return 1;
    }

    std::filesystem::path raw_target;
    std::filesystem::path override_content;
    std::filesystem::path override_save;
    std::filesystem::path override_scratch;
    bool allow_unresolved_imports = true;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--content" && i + 1 < argc) {
            override_content = std::filesystem::absolute(argv[++i]);
        } else if (arg == "--save" && i + 1 < argc) {
            override_save = std::filesystem::absolute(argv[++i]);
        } else if (arg == "--scratch" && i + 1 < argc) {
            override_scratch = std::filesystem::absolute(argv[++i]);
        } else if (arg == "--allow-unresolved-imports") {
            allow_unresolved_imports = true;
        } else if (arg == "--strict-imports") {
            allow_unresolved_imports = false;
        } else if (raw_target.empty()) {
            raw_target = std::filesystem::absolute(arg);
        }
    }

    if (raw_target.empty() || !std::filesystem::exists(raw_target)) {
        std::fprintf(stderr, "[BOOT] Fatal: Target package not found: %s\n", raw_target.string().c_str());
        return 1;
    }

    scarlett::loader::ResolvedPackageTarget resolved_pkg{};
    if (!scarlett::loader::PeXvcLoader::ResolvePackageTarget(raw_target, resolved_pkg)) {
        std::fprintf(stderr, "[BOOT] Fatal: Unable to locate launchable PE32+/XVC target in: %s\n", raw_target.string().c_str());
        return 1;
    }
    if (!override_content.empty()) resolved_pkg.content_root = override_content;
    if (!override_save.empty()) resolved_pkg.title_storage_root = override_save;
    if (!override_scratch.empty()) resolved_pkg.scratch_root = override_scratch;

    std::fprintf(stdout,
                 "[BOOT] Package Target: %s (Kind=%s)\n",
                 resolved_pkg.executable_path.string().c_str(),
                 resolved_pkg.is_directory_package ? "Directory" : (resolved_pkg.is_xvc_package ? "XVC" : "PE32+"));

    // 1. Mount Virtual Volumes (G:\ package root, D:\ content, T:\ title storage, S:\ scratch)
    scarlett::xstorage::VirtualVolumeRouter::Initialize(
        resolved_pkg.package_root,
        resolved_pkg.content_root,
        resolved_pkg.title_storage_root,
        resolved_pkg.scratch_root);
    if (!scarlett::xstorage::VirtualVolumeRouter::IsInitialized()) {
        std::fprintf(stderr, "[BOOT] Fatal: VirtualVolumeRouter initialization failed.\n");
        return 1;
    }

    RuntimeSubsystems rt;

    // 2. Reserve 64 GB Unified Memory Arena & bind to KernelX allocator
    if (auto res = rt.vmem.Initialize(); !res) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to reserve 64 GB Unified Memory Arena.\n");
        return 1;
    }
    const uintptr_t arena_base = reinterpret_cast<uintptr_t>(rt.vmem.GetArenaBase());
    scarlett::kernelx::BindGlobalUnifiedMemoryManager(&rt.vmem);
    rt.vmem_bound = true;

    // 3. Initialize default XTaskQueue & default XUser profile
    if (FAILED(scarlett::xgr::HLE_XTaskQueueCreate(
            scarlett::xgr::XTaskQueueDispatchMode::Manual,
            scarlett::xgr::XTaskQueueDispatchMode::Manual,
            &rt.task_queue))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize default XTaskQueue.\n");
        return 1;
    }
    {
        scarlett::xgr::XAsyncBlock user_async{};
        user_async.queue = rt.task_queue;
        if (FAILED(scarlett::xgr::HLE_XUserAddAsync(0U, &user_async)) ||
            FAILED(scarlett::xgr::HLE_XAsyncGetStatus(&user_async, true)) ||
            FAILED(scarlett::xgr::HLE_XUserAddResult(&user_async, &rt.default_user))) {
            std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize default XUser profile.\n");
            return 1;
        }
        uint64_t xuid = 0ULL;
        (void)scarlett::xgr::HLE_XUserGetId(rt.default_user, &xuid);
        std::fprintf(stdout, "[BOOT] Default XUser Ready (Handle=0x%016llX, XUID=0x%016llX).\n",
                     static_cast<unsigned long long>(rt.default_user),
                     static_cast<unsigned long long>(xuid));
    }

    // 4. Initialize DirectStorage-X async queue
    rt.dstorage_queue = std::make_unique<scarlett::xstorage::XboxDirectStorageQueue>(2048);

    // 5. Initialize GX12 (D3D12X -> Host Vulkan 1.3) GPU device context & SDL3 display (headless fallback safe)
    scarlett::gx12::D3D12XBOX_CREATE_DEVICE_PARAMETERS dev_params{};
    dev_params.Version = 12U;
    if (FAILED(rt.gx12_ctx.Initialize(arena_base, &dev_params))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize Gx12Context.\n");
        return 1;
    }

    rt.display_engine = std::make_unique<scarlett::gx12::ScarlettDisplayEngine>();
    if (FAILED(rt.display_engine->Initialize(nullptr, rt.gx12_ctx.GetHostDevice(), nullptr, 1280, 720))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize ScarlettDisplayEngine.\n");
        return 1;
    }
    rt.gx12_ctx.AttachDisplayEngine(rt.display_engine.get());

    // 6. Initialize ACP XAudio2 & Spatial Audio subsystems
    if (FAILED(scarlett::xgr::HLE_XAudio2Create(&rt.xaudio2, 0U, 0U)) || !rt.xaudio2) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize ACP XAudio2 HLE.\n");
        return 1;
    }
    if (FAILED(rt.xaudio2->CreateMasteringVoice(&rt.mastering_voice, 2U, 48000U, 0U, nullptr, nullptr, 0U))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to create XAudio2 mastering voice.\n");
        return 1;
    }
    if (FAILED(scarlett::kernelx::HLE_XSpatialAudioCreateClient(
            IID_IUnknown, reinterpret_cast<void**>(&rt.spatial_audio)))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize Spatial Audio HLE.\n");
        return 1;
    }

    // 7. Initialize GameInput HLE subsystem
    if (FAILED(scarlett::xgr::HLE_GameInputCreate(reinterpret_cast<void**>(&rt.game_input)))) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize GameInput HLE.\n");
        return 1;
    }

    // 8. Initialize Guest x86-64 TEB/PEB environment & bind full HLE thunks
    scarlett::cpu::GuestThreadContext guest_thread(0x020002000000ULL, &rt.gx12_ctx);
    if (!guest_thread.InitializeThreadEnvironment()) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to initialize GuestThreadContext.\n");
        return 1;
    }

    scarlett::loader::PeXvcLoader loader;
    loader.SetAllowUnresolvedImports(allow_unresolved_imports);
    guest_thread.BindDefaultHleThunks(loader);

    // 9. Load PE32+ executable or XVC (`msft-xvd`) package into the 64 GB arena
    //    Place guest image well above TEB/PEB/COM/UCRT-heap reservations (0x020002000000..0x020090000000)
    //    so multi-hundred-MB Gen9 executables never overwrite main-thread TEB/PEB memory.
    constexpr uint64_t kDefaultImageBase = 0x020100000000ULL;
    scarlett::loader::LoadedImage image{};
    if (!loader.LoadFromFile(resolved_pkg.executable_path.string(), kDefaultImageBase, image)) {
        std::fprintf(stderr, "[BOOT] Fatal: Failed to load PE32+/XVC image: %s\n",
                     resolved_pkg.executable_path.string().c_str());
        return 1;
    }

    std::fprintf(stdout,
        "[BOOT] Loaded %s Image @ 0x%012llX (Entry=0x%012llX, Sections=%zu, Relocs=%u, Imports=%u, Stubbed=%u)\n",
        image.from_xvc_package ? "XVC+PE32+" : "PE32+",
        static_cast<unsigned long long>(image.mapped_base),
        static_cast<unsigned long long>(image.entry_point_va),
        image.sections.size(),
        image.relocs_applied,
        image.imports_resolved,
        image.unresolved_count);

    // Ensure the main image loader remains active for dynamic LoadLibrary/GetProcAddress calls
    scarlett::loader::PeXvcLoader::SetActiveLoader(&loader);

    // 10. Execute Guest EntryPoint (`ms_abi` + GS TEB swap + SIGSEGV/SIGILL fault guard)
    std::fprintf(stdout, "[BOOT] Jumping to Guest EntryPoint...\n\n");
    std::fflush(stdout);

    scarlett::cpu::InstallRageAllocatorHooksIfPresent(image.mapped_base, image.size_of_image);
    scarlett::cpu::SetActiveGuestImageBase(image.mapped_base, image.size_of_image);
    scarlett::cpu::SetGuestTrapContinuationEnabled(allow_unresolved_imports);
    scarlett::cpu::InstallGuestFaultHandlers();
    const uint64_t guest_exit = guest_thread.ExecuteEntryPoint(image.entry_point_va, image.mapped_base);
    scarlett::cpu::UninstallGuestFaultHandlers();
    scarlett::cpu::SetGuestTrapContinuationEnabled(false);
    const int exit_code = static_cast<int>(static_cast<uint32_t>(guest_exit));

    std::fprintf(stdout, "\n[BOOT] Guest returned cleanly with exit code: %d (0x%llX)\n",
                 exit_code, static_cast<unsigned long long>(guest_exit));

    const auto missing_diags = loader.GetUnresolvedImportDiagnostics();
    if (!missing_diags.empty()) {
        std::fprintf(stdout, "[BOOT] Unresolved Import Summary (%zu unique stubbed symbol(s)):\n",
                     missing_diags.size());
        for (const auto& d : missing_diags) {
            std::fprintf(stdout, "       - %s!%s (calls=%llu)\n",
                         d.module_name.c_str(), d.symbol_name.c_str(),
                         static_cast<unsigned long long>(d.call_count));
        }
    }
    return exit_code;
}
