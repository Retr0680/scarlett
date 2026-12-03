#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/d3d12x_vtable.hpp"
#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/gx12/pso_cache.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/registry_spoof.hpp"
#include "scarlett/kernelx/engine_middleware_hle.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/xstorage/xstorage_queue.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/gameinput_hle.hpp"
#include "scarlett/xgr/acp_audio_hle.hpp"

#include <atomic>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <csignal>
#include <filesystem>
#include <string>
#include <sys/mman.h>
#include <sys/wait.h>
#include <thread>
#include <ucontext.h>
#include <unistd.h>
#include <vector>

#if defined(SCARLETT_HAS_ZLIB)
#include <zlib.h>
#endif

namespace {

struct GuestGuid {
    uint32_t data1;
    uint16_t data2;
    uint16_t data3;
    uint8_t  data4[8];
};

static_assert(sizeof(GuestGuid) == 16U);

// IID_IDXGIFactory1: {770AAE78-F26F-4DBA-A829-253C83D1B387}
constexpr GuestGuid kIidDxgiFactory1{
    0x770AAE78U, 0xF26FU, 0x4DBAU, {0xA8U, 0x29U, 0x25U, 0x3CU, 0x83U, 0xD1U, 0xB3U, 0x87U}};

// IID_ID3D12Device: {189819F1-1DB6-4B57-BE54-1821339B85F7}
constexpr GuestGuid kIidD3D12Device{
    0x189819F1U, 0x1DB6U, 0x4B57U, {0xBEU, 0x54U, 0x18U, 0x21U, 0x33U, 0x9BU, 0x85U, 0xF7U}};

// IID_IDXGISwapChain: {310D36A0-D2E7-4C0A-AA04-6A9D23B8886A}
constexpr GuestGuid kIidIdxgiSwapChain{
    0x310D36A0U, 0xD2E7U, 0x4C0AU, {0xAAU, 0x04U, 0x6AU, 0x9DU, 0x23U, 0xB8U, 0x88U, 0x6AU}};

// IID_IUnknown: {00000000-0000-0000-C000-000000000046}
constexpr GuestGuid kIidIUnknown{
    0x00000000U, 0x0000U, 0x0000U, {0xC0U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x00U, 0x46U}};

std::vector<uint8_t> BuildDxPe32PlusImage() {
    constexpr uint32_t kHeaderSize = 0x200U;
    constexpr uint32_t kTextRva    = 0x1000U;
    constexpr uint32_t kRdataRva   = 0x2000U;
    constexpr uint32_t kSecSize    = 0x200U;

    std::vector<uint8_t> img(kHeaderSize + kSecSize * 2U, 0U);
    auto w16 = [&](size_t off, uint16_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
    auto w32 = [&](size_t off, uint32_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };
    auto w64 = [&](size_t off, uint64_t v) { std::memcpy(img.data() + off, &v, sizeof(v)); };

    // DOS Header + PE32+ NT / Optional Headers
    w16(0x00, 0x5A4DU);
    w32(0x3C, 0x80U);
    w32(0x80, 0x00004550U);
    w16(0x84, 0x8664U);
    w16(0x86, 2U);
    w16(0x94, 0x00F0U);

    constexpr size_t kOpt = 0x98U;
    w16(kOpt + 0x00, 0x020BU);
    w32(kOpt + 0x10, kTextRva);
    w64(kOpt + 0x18, 0x0000000140000000ULL);
    w32(kOpt + 0x20, 0x1000U);
    w32(kOpt + 0x24, 0x200U);
    w32(kOpt + 0x38, 0x4000U);
    w32(kOpt + 0x3C, kHeaderSize);
    w32(kOpt + 0x5C, 16U);
    // Import directory at .rdata + 0x00 (3 descriptors: d3d12.dll, dxgi.dll, null terminator)
    w32(kOpt + 0x78, kRdataRva);
    w32(kOpt + 0x7C, 60U);

    // .text and .rdata section headers
    constexpr size_t kSec0 = 0x188U;
    std::memcpy(img.data() + kSec0, ".text", 5);
    w32(kSec0 + 0x08, 0x200U);
    w32(kSec0 + 0x0C, kTextRva);
    w32(kSec0 + 0x10, kSecSize);
    w32(kSec0 + 0x14, kHeaderSize);
    w32(kSec0 + 0x24, 0x60000020U);

    constexpr size_t kSec1 = 0x1B0U;
    std::memcpy(img.data() + kSec1, ".rdata", 6);
    w32(kSec1 + 0x08, 0x200U);
    w32(kSec1 + 0x0C, kRdataRva);
    w32(kSec1 + 0x10, kSecSize);
    w32(kSec1 + 0x14, kHeaderSize + kSecSize);
    w32(kSec1 + 0x24, 0x40000040U);

    // Entry point stub (`mov eax, 0x1337; ret`)
    img[kHeaderSize + 0] = 0xB8U;
    img[kHeaderSize + 1] = 0x37U;
    img[kHeaderSize + 2] = 0x13U;
    img[kHeaderSize + 3] = 0x00U;
    img[kHeaderSize + 4] = 0x00U;
    img[kHeaderSize + 5] = 0xC3U;

    // Import descriptors, ILT/IAT slots, DLL names, and Hint/Name entries
    constexpr size_t kRd = kHeaderSize + kSecSize;
    w32(kRd + 0x00, kRdataRva + 0x40U);
    w32(kRd + 0x0C, kRdataRva + 0x68U);
    w32(kRd + 0x10, kRdataRva + 0x40U);

    w32(kRd + 0x14, kRdataRva + 0x50U);
    w32(kRd + 0x20, kRdataRva + 0x74U);
    w32(kRd + 0x24, kRdataRva + 0x50U);

    w64(kRd + 0x40, static_cast<uint64_t>(kRdataRva + 0x80U));
    w64(kRd + 0x50, static_cast<uint64_t>(kRdataRva + 0x94U));

    std::memcpy(img.data() + kRd + 0x68, "d3d12.dll", 10);
    std::memcpy(img.data() + kRd + 0x74, "dxgi.dll", 9);
    w16(kRd + 0x80, 0U);
    std::memcpy(img.data() + kRd + 0x82, "D3D12CreateDevice", 18);
    w16(kRd + 0x94, 0U);
    std::memcpy(img.data() + kRd + 0x96, "CreateDXGIFactory1", 19);

    return img;
}

} // namespace

int main() {
    std::fprintf(stdout, "=== STARTING MASTER RUNTIME PIPELINE INTEGRATION TEST ===\n");

    scarlett::vmem::UnifiedMemoryManager vmem;
    assert(vmem.Initialize().has_value());
    const uintptr_t arena_base = reinterpret_cast<uintptr_t>(vmem.GetArenaBase());
    assert(arena_base != 0U);
    std::fprintf(stdout, "[TEST] 64 GB Virtual Arena reserved at base 0x%012llX\n",
                 static_cast<unsigned long long>(arena_base));

    scarlett::gx12::D3D12XBOX_CREATE_DEVICE_PARAMETERS dev_params{};
    dev_params.Version = 12U;
    scarlett::gx12::Gx12Context gx12_ctx;
    assert(SUCCEEDED(gx12_ctx.Initialize(arena_base, &dev_params)));

    {
        scarlett::cpu::GuestThreadContext guest_thread(0x020002000000ULL, &gx12_ctx);
        assert(guest_thread.InitializeThreadEnvironment());

        scarlett::loader::PeXvcLoader loader;
        guest_thread.BindDefaultHleThunks(loader);

        // 1. Direct ms_abi thunk checks for CreateDXGIFactory1/2 and D3D12CreateDevice
        using FnCreateFactory1     = int32_t (__attribute__((ms_abi)) *)(const void*, void**);
        using FnCreateFactory2     = int32_t (__attribute__((ms_abi)) *)(uint32_t, const void*, void**);
        using FnD3D12CreateDevice  = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        using FnD3D12CreateDeviceG = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnQueryInterface     = int32_t (__attribute__((ms_abi)) *)(void*, const void*, void**);
        using FnAddRef             = uint32_t (__attribute__((ms_abi)) *)(void*);
        using FnRelease            = uint32_t (__attribute__((ms_abi)) *)(void*);

        void* hle_f1 = nullptr;
        void* hle_f2 = nullptr;
        assert(reinterpret_cast<FnCreateFactory1>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory1))(nullptr, &hle_f1) == 0);
        assert(hle_f1 != nullptr);
        assert(reinterpret_cast<FnCreateFactory2>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory2))(0U, nullptr, &hle_f2) == 0);
        assert(hle_f2 != nullptr);
        assert(guest_thread.stats().hle_create_dxgi_factory_calls == 2U);

        void* direct_dev = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDeviceG>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_D3D12CreateDevice))(nullptr, nullptr, nullptr, &direct_dev) == 0);
        assert(direct_dev != nullptr);
        assert(guest_thread.stats().hle_create_d3d12_device_calls == 1U);
        std::fprintf(stdout, "[TEST] D3D12CreateDevice ms_abi Thunk (Dev=0x%012llX, Calls=%u) Verified.\n\n",
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(direct_dev)),
                     guest_thread.stats().hle_create_d3d12_device_calls);

        // 2. PE32+ import resolution via PeXvcLoader (d3d12.dll!D3D12CreateDevice + dxgi.dll!CreateDXGIFactory1)
        const auto dx_pe_bytes = BuildDxPe32PlusImage();
        constexpr uint64_t kPeLoadBase = 0x020001800000ULL;
        scarlett::loader::LoadedImage pe_img{};
        assert(loader.LoadFromMemory(dx_pe_bytes, kPeLoadBase, pe_img));
        assert(!pe_img.from_xvc_package);
        assert(pe_img.imports_resolved == 2U);

        const uint64_t iat_d3d12_addr = kPeLoadBase + 0x2000ULL + 0x40ULL;
        const uint64_t iat_dxgi_addr  = kPeLoadBase + 0x2000ULL + 0x50ULL;
        const uint64_t resolved_d3d12 = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_d3d12_addr));
        const uint64_t resolved_dxgi  = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_dxgi_addr));
        assert(resolved_d3d12 != 0ULL && resolved_dxgi != 0ULL);

        void* pe_dev = nullptr;
        void* pe_fac = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDevice>(static_cast<uintptr_t>(resolved_d3d12))(nullptr, 0U, nullptr, &pe_dev) == 0);
        assert(pe_dev != nullptr);
        assert(reinterpret_cast<FnCreateFactory1>(static_cast<uintptr_t>(resolved_dxgi))(nullptr, &pe_fac) == 0);
        assert(pe_fac != nullptr);
        std::fprintf(stdout, "[TEST] PeXvcLoader Import Resolution (d3d12!D3D12CreateDevice=0x%012llX, dxgi!CreateDXGIFactory1=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(resolved_d3d12),
                     static_cast<unsigned long long>(resolved_dxgi));

        // 3. XVC-wrapped PE32+ import resolution (`msft-xvd` @ 0x200, PE32+ @ 0x1000)
        std::vector<uint8_t> xvc_pkg(0x1000U + dx_pe_bytes.size(), 0U);
        std::memcpy(xvc_pkg.data() + 0x200U, "msft-xvd", 8);
        std::memcpy(xvc_pkg.data() + 0x1000U, dx_pe_bytes.data(), dx_pe_bytes.size());

        scarlett::loader::LoadedImage xvc_img{};
        assert(loader.LoadFromMemory(xvc_pkg, kPeLoadBase, xvc_img));
        assert(xvc_img.from_xvc_package);
        assert(xvc_img.imports_resolved == 2U);

        const uint64_t xvc_resolved_d3d12 = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_d3d12_addr));
        const uint64_t xvc_resolved_dxgi  = *reinterpret_cast<const uint64_t*>(static_cast<uintptr_t>(iat_dxgi_addr));
        assert(xvc_resolved_d3d12 == resolved_d3d12);
        assert(xvc_resolved_dxgi == resolved_dxgi);

        void* xvc_dev = nullptr;
        void* xvc_fac = nullptr;
        assert(reinterpret_cast<FnD3D12CreateDevice>(static_cast<uintptr_t>(xvc_resolved_d3d12))(nullptr, 0U, nullptr, &xvc_dev) == 0);
        assert(xvc_dev != nullptr);
        assert(reinterpret_cast<FnCreateFactory1>(static_cast<uintptr_t>(xvc_resolved_dxgi))(nullptr, &xvc_fac) == 0);
        assert(xvc_fac != nullptr);
        std::fprintf(stdout, "[TEST] XVC-Wrapped PE32+ Import Resolution (FromXvc=%d, Dev=0x%012llX, Fac=0x%012llX) Verified.\n\n",
                     xvc_img.from_xvc_package ? 1 : 0,
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(xvc_dev)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(xvc_fac)));

        // 4. Explicit 16-byte COM IID GUID structs (`riid`) for CreateDXGIFactory1/2 & D3D12CreateDevice
        void* guid_fac1 = nullptr;
        void* guid_fac2 = nullptr;
        void* guid_dev  = nullptr;
        assert(reinterpret_cast<FnCreateFactory1>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory1))(&kIidDxgiFactory1, &guid_fac1) == 0);
        assert(guid_fac1 != nullptr);
        assert(reinterpret_cast<FnCreateFactory2>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_CreateDXGIFactory2))(0U, &kIidDxgiFactory1, &guid_fac2) == 0);
        assert(guid_fac2 != nullptr);
        assert(reinterpret_cast<FnD3D12CreateDeviceG>(reinterpret_cast<uintptr_t>(&scarlett::cpu::Hle_D3D12CreateDevice))(nullptr, nullptr, &kIidD3D12Device, &guid_dev) == 0);
        assert(guid_dev != nullptr);
        std::fprintf(stdout, "[TEST] Explicit riid GUID Structs (Fac1=0x%012llX, Fac2=0x%012llX, Dev=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_fac1)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_fac2)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(guid_dev)));

        // 5. Swapchain creation, QueryInterface, and AddRef/Release with explicit 16-byte GUIDs
        void* swap_chain = scarlett::cpu::CreateGuestSwapChain(&gx12_ctx, 3U);
        assert(swap_chain != nullptr);
        const auto* sc_vtbl = *reinterpret_cast<const uint64_t* const*>(swap_chain);
        using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);
        assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(sc_vtbl[8]))(swap_chain, 1U, 0U) == 0);
        assert(gx12_ctx.PresentFrame(1U));

        using FnCreateSwapChain = int32_t (__attribute__((ms_abi)) *)(void*, void*, const void*, void**);
        void* dxgi_factory = reinterpret_cast<void*>(hle_f1);
        const auto* dxgi_vtbl = *reinterpret_cast<const uint64_t* const*>(dxgi_factory);
        void* sc_obj = nullptr;
        assert(reinterpret_cast<FnCreateSwapChain>(static_cast<uintptr_t>(dxgi_vtbl[10]))(dxgi_factory, nullptr, &kIidIdxgiSwapChain, &sc_obj) == 0);
        assert(sc_obj != nullptr);

        const auto* sc_obj_vtbl = *reinterpret_cast<const uint64_t* const*>(sc_obj);
        void* qi_obj = nullptr;
        assert(reinterpret_cast<FnQueryInterface>(static_cast<uintptr_t>(sc_obj_vtbl[0]))(sc_obj, &kIidIUnknown, &qi_obj) == 0);
        assert(qi_obj != nullptr);

        const auto* qi_vtbl = *reinterpret_cast<const uint64_t* const*>(qi_obj);
        const uint32_t refs_after_addref  = reinterpret_cast<FnAddRef>(static_cast<uintptr_t>(qi_vtbl[1]))(qi_obj);
        assert(refs_after_addref >= 2U);
        const uint32_t refs_after_release = reinterpret_cast<FnRelease>(static_cast<uintptr_t>(qi_vtbl[2]))(qi_obj);
        assert(refs_after_release == refs_after_addref - 1U);

        assert(guest_thread.stats().hle_create_dxgi_factory_calls == 6U);
        assert(guest_thread.stats().hle_create_d3d12_device_calls == 4U);
        assert(guest_thread.stats().com_factory_create_swapchain_calls == 1U);
        std::fprintf(stdout, "[TEST] Swapchain CreateSwapChain, QueryInterface & AddRef/Release (SC=0x%012llX, QI=0x%012llX, AddRef=%u, Release=%u) Verified.\n\n",
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(sc_obj)),
                     static_cast<unsigned long long>(reinterpret_cast<uint64_t>(qi_obj)),
                     refs_after_addref,
                     refs_after_release);
        // 6. Execute mapped PE32+ guest entry point (`ms_abi` + GS TEB swap)
        const uint64_t entry_ret = guest_thread.ExecuteEntryPoint(pe_img.entry_point_va, kPeLoadBase);
        assert(entry_ret == 0x1337ULL);
        std::fprintf(stdout, "[TEST] GuestThreadContext::ExecuteEntryPoint (Entry=0x%012llX, Ret=0x%llX) Verified.\n\n",
                     static_cast<unsigned long long>(pe_img.entry_point_va),
                     static_cast<unsigned long long>(entry_ret));

        // 7. Map a guest R16_UINT index buffer in the 64 GB arena & submit RDNA2 PM4 Type-3 commands
        const uint64_t ib_guest_va = arena_base + 0x03000000ULL;
        constexpr size_t kIbRegionSize = scarlett::vmem::UnifiedMemoryManager::kGranularity64K;
        constexpr uint32_t kIbFlags = scarlett::vmem::PageFlags::kPageReadWrite | scarlett::vmem::PageFlags::kPageGraphics;
        auto ib_va_res = vmem.ReserveVirtualRange(reinterpret_cast<void*>(ib_guest_va), kIbRegionSize, kIbRegionSize);
        assert(ib_va_res.has_value());
        auto ib_phys_res = vmem.AllocatePhysicalPages(kIbRegionSize, kIbRegionSize, kIbFlags);
        assert(ib_phys_res.has_value());
        auto ib_map_res = vmem.MapVirtualPages(*ib_va_res, kIbRegionSize, *ib_phys_res, 0ULL, kIbFlags);
        assert(ib_map_res.has_value());
        auto* indices16 = reinterpret_cast<uint16_t*>(ib_guest_va);
        indices16[0] = 0U; indices16[1] = 1U; indices16[2] = 2U;
        indices16[3] = 2U; indices16[4] = 3U; indices16[5] = 0U;

        const uint64_t ib32_guest_va = ib_guest_va + 0x100ULL;
        auto* indices32 = reinterpret_cast<uint32_t*>(ib32_guest_va);
        indices32[0] = 0U; indices32[1] = 1U; indices32[2] = 2U;

        // 256-byte aligned RDNA2 CS, VS, and PS shader microcode (s_nop 0; s_endpgm)
        const uint64_t cs_pgm_va = ib_guest_va + 0x200ULL;
        const uint64_t vs_pgm_va = ib_guest_va + 0x300ULL;
        const uint64_t ps_pgm_va = ib_guest_va + 0x400ULL;
        for (uint64_t pgm_va : {cs_pgm_va, vs_pgm_va, ps_pgm_va}) {
            auto* code = reinterpret_cast<uint32_t*>(pgm_va);
            code[0] = 0xBF800000U; // s_nop 0
            code[1] = 0xBF810000U; // s_endpgm
        }

        auto make_pm4_type3 = [](uint32_t opcode, uint32_t body_words) -> uint32_t {
            return (3U << 30) | (((body_words - 1U) & 0x3FFFU) << 16) | ((opcode & 0xFFU) << 8);
        };
        const uint32_t cs_pgm_lo = static_cast<uint32_t>((cs_pgm_va >> 8) & 0xFFFFFFFFULL);
        const uint32_t cs_pgm_hi = static_cast<uint32_t>(cs_pgm_va >> 40);
        const uint32_t vs_pgm_lo = static_cast<uint32_t>((vs_pgm_va >> 8) & 0xFFFFFFFFULL);
        const uint32_t vs_pgm_hi = static_cast<uint32_t>(vs_pgm_va >> 40);
        const uint32_t ps_pgm_lo = static_cast<uint32_t>((ps_pgm_va >> 8) & 0xFFFFFFFFULL);
        const uint32_t ps_pgm_hi = static_cast<uint32_t>(ps_pgm_va >> 40);
        const uint32_t ib16_lo = static_cast<uint32_t>(ib_guest_va & 0xFFFFFFFFULL);
        const uint32_t ib16_hi = static_cast<uint32_t>(ib_guest_va >> 32);
        const uint32_t ib32_lo = static_cast<uint32_t>(ib32_guest_va & 0xFFFFFFFFULL);
        const uint32_t ib32_hi = static_cast<uint32_t>(ib32_guest_va >> 32);
        const uint32_t pm4_stream[] = {
            make_pm4_type3(0x10U, 1U), 0x00000000U,                               // IT_NOP
            make_pm4_type3(0x76U, 3U), 0x00000008U, ps_pgm_lo, ps_pgm_hi,         // IT_SET_SH_REG: SPI_SHADER_PGM_LO_PS..HI_PS (0x2C08..0x2C09)
            make_pm4_type3(0x76U, 2U), 0x0000000CU, 0xDEADBEEFU,                  // IT_SET_SH_REG: SPI_SHADER_USER_DATA_PS_0 (0x2C0C)
            make_pm4_type3(0x76U, 3U), 0x00000048U, vs_pgm_lo, vs_pgm_hi,         // IT_SET_SH_REG: SPI_SHADER_PGM_LO_VS..HI_VS (0x2C48..0x2C49)
            make_pm4_type3(0x76U, 2U), 0x0000004CU, 0x12345678U,                  // IT_SET_SH_REG: SPI_SHADER_USER_DATA_VS_0 (0x2C4C)
            make_pm4_type3(0x76U, 3U), 0x00000200U, cs_pgm_lo, cs_pgm_hi,         // IT_SET_SH_REG: SPI_SHADER_PGM_LO_CS..HI_CS (0x2E00..0x2E01)
            make_pm4_type3(0x76U, 2U), 0x00000240U, 0xCAFEBABEU,                  // IT_SET_SH_REG: SPI_SHADER_USER_DATA_CS_0 (0x2E40)
            make_pm4_type3(0x27U, 5U), 6U, ib16_lo, ib16_hi, 6U, 0x00000000U,     // IT_DRAW_INDEX_2 (6 R16_UINT indices)
            make_pm4_type3(0x27U, 5U), 3U, ib32_lo, ib32_hi, 3U, (1U << 21),      // IT_DRAW_INDEX_2 (3 R32_UINT indices)
            make_pm4_type3(0x2DU, 2U), 3U, 0x00000000U,                           // IT_DRAW_INDEX_AUTO (3 vertices)
            make_pm4_type3(0x15U, 4U), 4U, 2U, 1U, 0x00000000U,                   // IT_DISPATCH_DIRECT (4x2x1 thread groups)
        };
        uint32_t pm4_packets = 0U;
        assert(gx12_ctx.ExecutePm4CommandBuffer(pm4_stream, &pm4_packets));
        assert(pm4_packets == 11U);
        std::fprintf(stdout, "[TEST] Gx12Context::ExecutePm4CommandBuffer (PacketsExecuted=%u) Verified.\n\n",
                     pm4_packets);
    }

    // 8. Verify RDNA2 CFG Parsing, SM 6.6 HLSL Lifting & DXC -> SPIR-V Compilation
    {
        // RDNA2 Compute ISA: v_mov_b32_e32 v0, s0 (0x7E000200); s_endpgm (0xBF810000)
        const uint32_t rdna2_cs_isa[] = {
            0x7E000200U,
            0xBF810000U,
        };
        scarlett::shader_lifter::Xs2CfgParser cfg_parser;
        auto cs_blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(rdna2_cs_isa), sizeof(rdna2_cs_isa));
        assert(!cs_blocks.empty());

        scarlett::shader_lifter::Xs2DivergenceEmulator div_emu;
        const std::string lifted_cs_body = div_emu.EmulateDivergence(cs_blocks);
        const std::string wrapped_cs_hlsl =
            scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(lifted_cs_body);
        assert(wrapped_cs_hlsl.find("LiftedShaderEntry") != std::string::npos);

        // RDNA2 Vertex ISA: v_mov_b32_e32 v0, s3; exp pos0 v0,v0,v0,v0 done; s_endpgm
        const uint32_t rdna2_vs_isa[] = {
            0x7E000203U,
            0xC40018CFU, 0x00000000U,
            0xBF810000U,
        };
        auto vs_blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(rdna2_vs_isa), sizeof(rdna2_vs_isa));
        assert(!vs_blocks.empty());
        const std::string lifted_vs_body = div_emu.LiftVertexShader(vs_blocks);
        const std::string wrapped_vs_hlsl =
            scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(lifted_vs_body);
        assert(wrapped_vs_hlsl.find("ScarlettVertexMain") != std::string::npos);

        // RDNA2 Pixel ISA: v_mov_b32_e32 v0, s17; exp mrt0 v0,v0,v0,v0 done; s_endpgm
        const uint32_t rdna2_ps_isa[] = {
            0x7E000211U,
            0xC400180FU, 0x00000000U,
            0xBF810000U,
        };
        auto ps_blocks = cfg_parser.BuildControlFlowGraph(
            reinterpret_cast<const uint8_t*>(rdna2_ps_isa), sizeof(rdna2_ps_isa));
        assert(!ps_blocks.empty());
        const std::string lifted_ps_body = div_emu.LiftPixelShader(ps_blocks);
        const std::string wrapped_ps_hlsl =
            scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(lifted_ps_body);
        assert(wrapped_ps_hlsl.find("ScarlettPixelMain") != std::string::npos);

        scarlett::shader_lifter::DxilSpirvCompiler spirv_compiler;
        auto cs_spv = spirv_compiler.CompileHlslToSpirv(wrapped_cs_hlsl, L"ScarlettWave64ComputeMain", L"cs_6_6");
        auto vs_spv = spirv_compiler.CompileHlslToSpirv(wrapped_vs_hlsl, L"ScarlettVertexMain", L"vs_6_6");
        auto ps_spv = spirv_compiler.CompileHlslToSpirv(wrapped_ps_hlsl, L"ScarlettPixelMain", L"ps_6_6");
        if (spirv_compiler.IsAvailable()) {
            for (const auto* res : {&cs_spv, &vs_spv, &ps_spv}) {
                if (!res->success) {
                    std::fprintf(stderr, "[DXC_ERR] %s\n", res->diagnostics.c_str());
                }
                assert(res->success);
                assert(!res->spirv_words.empty());
                assert(res->spirv_words[0] == 0x07230203U);
            }
        } else {
            assert(!cs_spv.success && !vs_spv.success && !ps_spv.success);
        }

        std::fprintf(stdout, "[TEST] RDNA2 Shader Lifter (CfgBlocks=%zu, DxcAvailable=%d, CS/VS/PS SpirvWords=%zu/%zu/%zu) Verified.\n\n",
                     cs_blocks.size(), spirv_compiler.IsAvailable() ? 1 : 0,
                     cs_spv.spirv_words.size(), vs_spv.spirv_words.size(), ps_spv.spirv_words.size());
    }

    // 9. Verify VirtualVolumeRouter + DirectStorage-X Async Queue (File/Memory Reads & Fence Completion)
    const std::filesystem::path storage_test_root =
        std::filesystem::temp_directory_path() / ("scarlett_test_storage_" + std::to_string(GetCurrentThreadId()));
    std::filesystem::remove_all(storage_test_root);
    std::filesystem::create_directories(storage_test_root);

    {
        scarlett::xstorage::VirtualVolumeRouter::Initialize(storage_test_root);
        assert(scarlett::xstorage::VirtualVolumeRouter::IsInitialized());

        const std::string translated_g = scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8("G:\\assets\\mesh.bin");
        const std::string translated_d = scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8("D:/data/level.pak");
        const std::string translated_t = scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8("\\\\?\\T:\\save\\slot1.dat");
        assert(translated_g.find("/assets/mesh.bin") != std::string::npos);
        assert(translated_d.find("/data/level.pak") != std::string::npos);
        assert(translated_t.find("/_title_scratch/save/slot1.dat") != std::string::npos);

        // Create a guest file on G:\ and write test payload at offset 64
        HANDLE wr_file = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"G:\\dstorage_asset.bin", GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(wr_file != INVALID_HANDLE_VALUE);

        std::vector<uint8_t> disk_blob(256, 0x11U);
        const char kFileMagic[] = "SCARLETT_DSTORAGE_FILE_PAYLOAD_OK";
        std::memcpy(disk_blob.data() + 64, kFileMagic, sizeof(kFileMagic));
        DWORD bytes_written = 0;
        assert(WriteFile(wr_file, disk_blob.data(), static_cast<DWORD>(disk_blob.size()), &bytes_written, nullptr));
        assert(bytes_written == disk_blob.size());
        CloseHandle(wr_file);

        HANDLE rd_file = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"G:\\dstorage_asset.bin", GENERIC_READ, 0, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(rd_file != INVALID_HANDLE_VALUE);

        // Map a 64 KB MEM_GRAPHICS destination page in the unified arena
        const uint64_t ds_dst_va = arena_base + 0x04000000ULL;
        constexpr size_t kDsRegionSize = scarlett::vmem::UnifiedMemoryManager::kGranularity64K;
        constexpr uint32_t kDsFlags = scarlett::vmem::PageFlags::kPageReadWrite | scarlett::vmem::PageFlags::kPageGraphics;
        auto ds_va_res   = vmem.ReserveVirtualRange(reinterpret_cast<void*>(ds_dst_va), kDsRegionSize, kDsRegionSize);
        assert(ds_va_res.has_value());
        auto ds_phys_res = vmem.AllocatePhysicalPages(kDsRegionSize, kDsRegionSize, kDsFlags);
        assert(ds_phys_res.has_value());
        auto ds_map_res  = vmem.MapVirtualPages(*ds_va_res, kDsRegionSize, *ds_phys_res, 0ULL, kDsFlags);
        assert(ds_map_res.has_value());

        auto* file_dst_ptr      = reinterpret_cast<uint8_t*>(ds_dst_va);
        auto* mem_dst_ptr       = reinterpret_cast<uint8_t*>(ds_dst_va + 0x1000ULL);
        auto* cancelled_dst_ptr = reinterpret_cast<uint8_t*>(ds_dst_va + 0x2000ULL);
        auto* bcpack_dst_ptr    = reinterpret_cast<uint8_t*>(ds_dst_va + 0x3000ULL);
        std::memset(cancelled_dst_ptr, 0xAAU, 64);

        const uint8_t mem_src_buf[64] = {
            0x53, 0x43, 0x41, 0x52, 0x4C, 0x45, 0x54, 0x54,
            0x5F, 0x4D, 0x45, 0x4D, 0x5F, 0x4F, 0x4B, 0x00
        };

        // Split BC1 planes: 2 blocks (each 4B endpoints + 4B selectors = 8B)
        const uint8_t bcpack_src[16] = {
            0x01, 0x02, 0x03, 0x04, // block 0 endpoints
            0x05, 0x06, 0x07, 0x08, // block 1 endpoints
            0xA1, 0xA2, 0xA3, 0xA4, // block 0 selectors
            0xB1, 0xB2, 0xB3, 0xB4  // block 1 selectors
        };

        scarlett::xstorage::XboxDirectStorageQueue ds_queue(64);
        detail::LinuxD3D12FenceStub ds_fence(0ULL);

        scarlett::xstorage::DStorageRequestXbox req_file{};
        req_file.options_flags     = static_cast<uint32_t>(scarlett::xstorage::XboxCompressionFormat::None);
        req_file.file_handle       = rd_file;
        req_file.file_offset       = 64ULL;
        req_file.compressed_size   = sizeof(kFileMagic);
        req_file.uncompressed_size = sizeof(kFileMagic);
        req_file.destination_va    = file_dst_ptr;
        req_file.cancellation_tag  = 0x1001ULL;
        ds_queue.EnqueueRequest(&req_file);

        scarlett::xstorage::DStorageRequestXbox req_mem{};
        req_mem.options_flags     = 0x100U | static_cast<uint32_t>(scarlett::xstorage::XboxCompressionFormat::None);
        req_mem.file_handle       = INVALID_HANDLE_VALUE;
        req_mem.memory_source     = mem_src_buf;
        req_mem.compressed_size   = 16U;
        req_mem.uncompressed_size = 16U;
        req_mem.destination_va    = mem_dst_ptr;
        req_mem.cancellation_tag  = 0x1002ULL;
        ds_queue.EnqueueRequest(&req_mem);

        scarlett::xstorage::DStorageRequestXbox req_bcpack{};
        req_bcpack.options_flags     = 0x100U | static_cast<uint32_t>(scarlett::xstorage::XboxCompressionFormat::BCPack_BC1);
        req_bcpack.file_handle       = INVALID_HANDLE_VALUE;
        req_bcpack.memory_source     = bcpack_src;
        req_bcpack.compressed_size   = sizeof(bcpack_src);
        req_bcpack.uncompressed_size = sizeof(bcpack_src);
        req_bcpack.destination_va    = bcpack_dst_ptr;
        req_bcpack.cancellation_tag  = 0x1003ULL;
        ds_queue.EnqueueRequest(&req_bcpack);

        scarlett::xstorage::DStorageRequestXbox req_cancel{};
        req_cancel.options_flags     = 0x100U;
        req_cancel.file_handle       = INVALID_HANDLE_VALUE;
        req_cancel.memory_source     = mem_src_buf;
        req_cancel.compressed_size   = 16U;
        req_cancel.uncompressed_size = 16U;
        req_cancel.destination_va    = cancelled_dst_ptr;
        req_cancel.cancellation_tag  = 0xDEAD0001ULL;
        ds_queue.EnqueueRequest(&req_cancel);
        ds_queue.CancelRequestsWithTag(0xFFFF0000ULL, 0xDEAD0000ULL);

#if defined(SCARLETT_HAS_ZLIB)
        auto* zlib_dst_ptr = reinterpret_cast<uint8_t*>(ds_dst_va + 0x4000ULL);
        const char kZlibPlain[] = "SCARLETT_ZLIB_DIRECTSTORAGE_PAYLOAD_VERIFIED";
        Bytef zcomp[128]{};
        uLongf zcomp_len = sizeof(zcomp);
        assert(::compress2(zcomp, &zcomp_len,
                           reinterpret_cast<const Bytef*>(kZlibPlain),
                           static_cast<uLong>(sizeof(kZlibPlain)),
                           Z_BEST_SPEED) == Z_OK);
        scarlett::xstorage::DStorageRequestXbox req_zlib{};
        req_zlib.options_flags     = 0x100U | static_cast<uint32_t>(scarlett::xstorage::XboxCompressionFormat::Zlib);
        req_zlib.file_handle       = INVALID_HANDLE_VALUE;
        req_zlib.memory_source     = zcomp;
        req_zlib.compressed_size   = static_cast<uint32_t>(zcomp_len);
        req_zlib.uncompressed_size = sizeof(kZlibPlain);
        req_zlib.destination_va    = zlib_dst_ptr;
        req_zlib.cancellation_tag  = 0x1004ULL;
        ds_queue.EnqueueRequest(&req_zlib);
#endif

        ds_queue.EnqueueSignal(&ds_fence, 42ULL);
        ds_queue.Submit();
        ds_queue.WaitForIdle();

        assert(ds_fence.GetCompletedValue() == 42ULL);
        assert(ds_queue.GetErrorCount() == 0U);
        assert(ds_queue.GetCancelledRequestCount() == 1ULL);
        assert(std::memcmp(file_dst_ptr, kFileMagic, sizeof(kFileMagic)) == 0);
        assert(std::memcmp(mem_dst_ptr, mem_src_buf, 16) == 0);
        assert(cancelled_dst_ptr[0] == 0xAAU);
        assert(bcpack_dst_ptr[0] == 0x01 && bcpack_dst_ptr[4] == 0xA1);
        assert(bcpack_dst_ptr[8] == 0x05 && bcpack_dst_ptr[12] == 0xB1);
#if defined(SCARLETT_HAS_ZLIB)
        assert(std::memcmp(zlib_dst_ptr, kZlibPlain, sizeof(kZlibPlain)) == 0);
#endif

        // Verify error tracking on invalid handle request (must not crash)
        scarlett::xstorage::DStorageRequestXbox req_bad{};
        req_bad.options_flags     = 0U;
        req_bad.file_handle       = INVALID_HANDLE_VALUE;
        req_bad.compressed_size   = 16U;
        req_bad.uncompressed_size = 16U;
        req_bad.destination_va    = file_dst_ptr;
        req_bad.cancellation_tag  = 0xBAD0ULL;
        ds_queue.EnqueueRequest(&req_bad);
        ds_queue.EnqueueSignal(&ds_fence, 43ULL);
        ds_queue.Submit();
        ds_queue.WaitForIdle();
        assert(ds_fence.GetCompletedValue() == 43ULL);
        assert(ds_queue.GetErrorCount() == 1U);
        const auto err_rec = ds_queue.RetrieveErrorRecord();
        assert(err_rec.hr == E_HANDLE && err_rec.cancellation_tag == 0xBAD0ULL);

        CloseHandle(rd_file);
        std::fprintf(stdout, "[TEST] xstorage DirectStorage-X (Completed=%llu, Cancelled=%llu, Fence=%llu) Verified.\n\n",
                     static_cast<unsigned long long>(ds_queue.GetCompletedRequestCount()),
                     static_cast<unsigned long long>(ds_queue.GetCancelledRequestCount()),
                     static_cast<unsigned long long>(ds_fence.GetCompletedValue()));
    }

    // 10. Verify XGR: XUser, GDK Auth Token Brokerage, & XGameSave Container Persistence
    {
        scarlett::xgr::XTaskQueueHandle queue = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XTaskQueueCreate(
            scarlett::xgr::XTaskQueueDispatchMode::Manual,
            scarlett::xgr::XTaskQueueDispatchMode::Manual,
            &queue)));
        assert(queue != nullptr);

        // 10a. XUser lifecycle
        scarlett::xgr::XAsyncBlock user_async{};
        user_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserAddAsync(0U, &user_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XAsyncGetStatus(&user_async, true)));

        uint64_t user_handle = 0ULL;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserAddResult(&user_async, &user_handle)));
        assert(user_handle != 0ULL);

        uint64_t xuid = 0ULL;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetId(user_handle, &xuid)));
        assert(xuid != 0ULL);

        scarlett::xgr::XUserState ustate = scarlett::xgr::XUserState::SignedOut;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetState(user_handle, &ustate)));
        assert(ustate == scarlett::xgr::XUserState::SignedIn);

        char gamertag[64]{};
        size_t gamertag_used = 0;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetGamertag(
            user_handle, scarlett::xgr::XUserGamertagComponent::Classic, sizeof(gamertag), gamertag, &gamertag_used)));
        assert(gamertag_used > 1 && std::strlen(gamertag) > 0);

        bool has_priv = false;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserCheckPrivilege(user_handle, 0U, 254U, &has_priv, nullptr)));
        assert(has_priv);

        uint64_t dup_handle = 0ULL;
        assert(SUCCEEDED(scarlett::xgr::HLE_XUserDuplicateHandle(user_handle, &dup_handle)));
        assert(dup_handle == user_handle);

        // 10b. GDK Token Brokerage (request-bound JWT + signature)
        auto fetch_token = [&](const char16_t* url, const uint8_t* body, size_t body_sz) {
            scarlett::xgr::XAsyncBlock tok_async{};
            tok_async.queue = queue;
            assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Async(
                user_handle, url, u"POST", u"Content-Type: application/json", body_sz, body, &tok_async)));
            assert(SUCCEEDED(scarlett::xgr::HLE_XAsyncGetStatus(&tok_async, true)));

            size_t tok_sz = 0;
            assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16GetResultSize(&tok_async, &tok_sz)));
            assert(tok_sz > sizeof(scarlett::xgr::XboxTokenAndSignature));

            std::vector<uint8_t> buf(tok_sz, 0);
            scarlett::xgr::XboxTokenAndSignature* tok_ptr = nullptr;
            size_t used = 0;
            assert(SUCCEEDED(scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Result(
                &tok_async, buf.size(), buf.data(), &tok_ptr, &used)));
            assert(tok_ptr != nullptr && used == tok_sz);
            return std::pair<std::string, std::string>{
                scarlett::utf::ToUtf8(tok_ptr->token),
                scarlett::utf::ToUtf8(tok_ptr->signature)
            };
        };

        const uint8_t body_a[] = "{\"op\":\"sync\"}";
        const uint8_t body_b[] = "{\"op\":\"commit\"}";
        auto [tok_a, sig_a] = fetch_token(u"https://title.xboxlive.com/profile", body_a, sizeof(body_a) - 1);
        auto [tok_b, sig_b] = fetch_token(u"https://title.xboxlive.com/profile", body_b, sizeof(body_b) - 1);
        assert(tok_a.starts_with("XBL3.0 x=scarlett;"));
        assert(!sig_a.empty() && !sig_b.empty());
        assert(tok_a != tok_b && sig_a != sig_b);

        // 10c. XGameSave Provider, Container Create/Update/Delete/Enumerate/Read/Quota
        scarlett::xgr::XAsyncBlock save_init_async{};
        save_init_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveInitializeProviderAsync(
            reinterpret_cast<const char*>(static_cast<uintptr_t>(user_handle)),
            "00000000-0000-0000-0000-0000SCARLETT",
            0,
            &save_init_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XAsyncGetStatus(&save_init_async, true)));

        scarlett::xgr::XboxGameSaveProviderHandle save_provider = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveInitializeProviderResult(&save_init_async, &save_provider)));
        assert(save_provider != nullptr);

        scarlett::xgr::XboxGameSaveContainerHandle container = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveCreateContainer(save_provider, "SaveSlot0", &container)));
        assert(container != nullptr);

        // Write blobs atomically
        scarlett::xgr::XboxGameSaveUpdateHandle upd1 = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveCreateUpdate(save_provider, "SaveSlot0", &upd1)));
        const uint8_t profile_bytes[]  = {'S', 'C', 'A', 'R', 1, 2, 3, 4};
        const uint8_t settings_bytes[] = {'{', '"', 'v', '"', ':', '1', '}'};
        const uint8_t temp_bytes[]     = {0xDE, 0xAD, 0xBE, 0xEF};
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitBlobWrite(upd1, "profile.bin", profile_bytes, sizeof(profile_bytes))));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitBlobWrite(upd1, "temp.bin", temp_bytes, sizeof(temp_bytes))));
        scarlett::xgr::XAsyncBlock upd1_async{};
        upd1_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitUpdateAsync(upd1, &upd1_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitUpdateResult(&upd1_async)));
        scarlett::xgr::HLE_XGameSaveCloseUpdate(upd1);

        // Second transaction: write settings.json and delete temp.bin
        scarlett::xgr::XboxGameSaveUpdateHandle upd2 = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveCreateUpdate(save_provider, "SaveSlot0", &upd2)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitBlobWrite(upd2, "settings.json", settings_bytes, sizeof(settings_bytes))));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitBlobDelete(upd2, "temp.bin")));
        scarlett::xgr::XAsyncBlock upd2_async{};
        upd2_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitUpdateAsync(upd2, &upd2_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveSubmitUpdateResult(&upd2_async)));
        scarlett::xgr::HLE_XGameSaveCloseUpdate(upd2);

        // Enumerate containers and blobs
        struct EnumStats { uint32_t count = 0; uint64_t bytes = 0; uint32_t blobs = 0; } cstats;
        auto container_cb = [](const scarlett::xgr::XboxGameSaveContainerInfo* info, void* ctx) SCARLETT_MS_ABI -> bool {
            auto* st = static_cast<EnumStats*>(ctx);
            if (std::string(info->name) == "SaveSlot0") {
                ++st->count;
                st->blobs = info->blob_count;
                st->bytes = info->total_size;
            }
            return true;
        };
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveEnumerateContainerInfo(save_provider, &cstats, container_cb)));
        assert(cstats.count == 1U && cstats.blobs == 2U && cstats.bytes == sizeof(profile_bytes) + sizeof(settings_bytes));

        std::vector<std::string> found_blobs;
        auto blob_cb = [](const scarlett::xgr::XboxGameSaveBlobInfo* info, void* ctx) SCARLETT_MS_ABI -> bool {
            static_cast<std::vector<std::string>*>(ctx)->push_back(info->name);
            return true;
        };
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveEnumerateBlobInfo(container, &found_blobs, blob_cb)));
        assert(found_blobs.size() == 2U);

        // Read blobs back and verify byte-for-byte persistence
        const char* read_names[2] = {"profile.bin", "settings.json"};
        scarlett::xgr::XAsyncBlock read_async{};
        read_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveReadBlobDataAsync(container, read_names, 2, &read_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XAsyncGetStatus(&read_async, true)));

        size_t read_buf_sz = 0;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveReadBlobDataGetResultSize(&read_async, &read_buf_sz)));
        assert(read_buf_sz > 0);
        std::vector<uint8_t> read_buf(read_buf_sz, 0);
        uint32_t read_count = 0;
        auto* blob_out = reinterpret_cast<scarlett::xgr::XboxGameSaveBlobData*>(read_buf.data());
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveReadBlobDataResult(
            &read_async, read_buf.size(), blob_out, &read_count)));
        assert(read_count == 2U);
        assert(std::string(blob_out[0].info.name) == "profile.bin" && blob_out[0].info.size == sizeof(profile_bytes));
        assert(std::memcmp(blob_out[0].data, profile_bytes, sizeof(profile_bytes)) == 0);
        assert(std::string(blob_out[1].info.name) == "settings.json" && blob_out[1].info.size == sizeof(settings_bytes));
        assert(std::memcmp(blob_out[1].data, settings_bytes, sizeof(settings_bytes)) == 0);

        // Quota check
        scarlett::xgr::XAsyncBlock quota_async{};
        quota_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveGetRemainingQuotaAsync(save_provider, &quota_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XAsyncGetStatus(&quota_async, true)));
        int64_t remaining_quota = 0;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveGetRemainingQuotaResult(&quota_async, &remaining_quota)));
        assert(remaining_quota == (256LL * 1024LL * 1024LL) - static_cast<int64_t>(sizeof(profile_bytes) + sizeof(settings_bytes)));

        // Delete container & verify removal
        scarlett::xgr::XAsyncBlock del_async{};
        del_async.queue = queue;
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveDeleteContainerAsync(save_provider, "SaveSlot0", &del_async)));
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveDeleteContainerResult(&del_async)));

        EnumStats cstats_after{};
        assert(SUCCEEDED(scarlett::xgr::HLE_XGameSaveEnumerateContainerInfo(save_provider, &cstats_after, container_cb)));
        assert(cstats_after.count == 0U);

        scarlett::xgr::HLE_XGameSaveCloseContainer(container);
        scarlett::xgr::HLE_XGameSaveCloseProvider(save_provider);
        scarlett::xgr::HLE_XUserCloseHandle(dup_handle);
        scarlett::xgr::HLE_XUserCloseHandle(user_handle);
        scarlett::xgr::HLE_XTaskQueueCloseHandle(queue);

        std::fprintf(stdout, "[TEST] XGR (XUser=%s, XUID=0x%016llX, TokenBroker=OK, GameSavePersistence=OK) Verified.\n\n",
                     gamertag, static_cast<unsigned long long>(xuid));
    }

    std::filesystem::remove_all(storage_test_root);

    // 11. Verify GX12 SPIR-V Pipeline Binding & PM4 Shader Stage Validation (Headless ICD-less + DXC)
    {
        scarlett::gx12::Gx12Context spirv_ctx;
        assert(SUCCEEDED(spirv_ctx.Initialize(arena_base, &dev_params)));

        const uint64_t pso_arena_va = arena_base + 0x05000000ULL;
        constexpr size_t kPsoRegionSize = scarlett::vmem::UnifiedMemoryManager::kGranularity64K;
        constexpr uint32_t kPsoFlags = scarlett::vmem::PageFlags::kPageReadWrite | scarlett::vmem::PageFlags::kPageGraphics;
        auto pso_va_res   = vmem.ReserveVirtualRange(reinterpret_cast<void*>(pso_arena_va), kPsoRegionSize, kPsoRegionSize);
        assert(pso_va_res.has_value());
        auto pso_phys_res = vmem.AllocatePhysicalPages(kPsoRegionSize, kPsoRegionSize, kPsoFlags);
        assert(pso_phys_res.has_value());
        auto pso_map_res  = vmem.MapVirtualPages(*pso_va_res, kPsoRegionSize, *pso_phys_res, 0ULL, kPsoFlags);
        assert(pso_map_res.has_value());

        auto* pso_ib = reinterpret_cast<uint16_t*>(pso_arena_va);
        pso_ib[0] = 0U; pso_ib[1] = 1U; pso_ib[2] = 2U;

        auto make_pm4_type3 = [](uint32_t opcode, uint32_t body_words) -> uint32_t {
            return (3U << 30) | (((body_words - 1U) & 0x3FFFU) << 16) | ((opcode & 0xFFU) << 8);
        };
        const uint32_t ib_lo = static_cast<uint32_t>(pso_arena_va & 0xFFFFFFFFULL);
        const uint32_t ib_hi = static_cast<uint32_t>(pso_arena_va >> 32);

        // 11a. Negative check: PM4 dispatch/draw with NO bound shader stages must fail
        const uint32_t unbound_dispatch[] = {
            make_pm4_type3(0x15U, 4U), 2U, 1U, 1U, 0x00000000U
        };
        assert(!spirv_ctx.ExecutePm4CommandBuffer(unbound_dispatch, nullptr));

        const uint32_t unbound_draw[] = {
            make_pm4_type3(0x27U, 5U), 3U, ib_lo, ib_hi, 3U, 0x00000000U
        };
        assert(!spirv_ctx.ExecutePm4CommandBuffer(unbound_draw, nullptr));

        // 11b. Lift RDNA2 CS/VS/PS -> SM 6.6 -> SPIR-V and bind through PsoCacheManager & Gx12Context
        const uint32_t rdna2_cs[] = { 0x7E000200U, 0xBF810000U };
        const uint32_t rdna2_vs[] = { 0x7E000203U, 0xC40018CFU, 0x00000000U, 0xBF810000U };
        const uint32_t rdna2_ps[] = { 0x7E000211U, 0xC400180FU, 0x00000000U, 0xBF810000U };

        scarlett::shader_lifter::Xs2CfgParser cfg_parser;
        scarlett::shader_lifter::Xs2DivergenceEmulator lifter;
        scarlett::shader_lifter::DxilSpirvCompiler compiler;
        scarlett::gx12::PsoCacheManager pso_cache(&spirv_ctx);

        if (compiler.IsAvailable()) {
            auto cs_blocks = cfg_parser.BuildControlFlowGraph(reinterpret_cast<const uint8_t*>(rdna2_cs), sizeof(rdna2_cs));
            auto vs_blocks = cfg_parser.BuildControlFlowGraph(reinterpret_cast<const uint8_t*>(rdna2_vs), sizeof(rdna2_vs));
            auto ps_blocks = cfg_parser.BuildControlFlowGraph(reinterpret_cast<const uint8_t*>(rdna2_ps), sizeof(rdna2_ps));

            auto cs_spv = compiler.CompileHlslToSpirv(
                scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(lifter.EmulateDivergence(cs_blocks)),
                L"ScarlettWave64ComputeMain", L"cs_6_6");
            auto vs_spv = compiler.CompileHlslToSpirv(
                scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66VertexShader(lifter.LiftVertexShader(vs_blocks)),
                L"ScarlettVertexMain", L"vs_6_6");
            auto ps_spv = compiler.CompileHlslToSpirv(
                scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66PixelShader(lifter.LiftPixelShader(ps_blocks)),
                L"ScarlettPixelMain", L"ps_6_6");
            assert(cs_spv.success && vs_spv.success && ps_spv.success);

            // Reject mismatched SPIR-V stage bindings
            assert(!spirv_ctx.BindComputeShaderSpirv(vs_spv.spirv_words));
            assert(!spirv_ctx.BindGraphicsShadersSpirv(cs_spv.spirv_words, ps_spv.spirv_words));

            ID3D12PipelineState* bad_pso = nullptr;
            assert(FAILED(pso_cache.CreateComputePipelineStateFromSpirv(vs_spv.spirv_words, &bad_pso)));
            assert(bad_pso == nullptr);

            // Create & bind Compute PSO via PsoCacheManager
            ID3D12PipelineState* cmp_pso = nullptr;
            assert(SUCCEEDED(pso_cache.CreateComputePipelineStateFromSpirv(cs_spv.spirv_words, &cmp_pso)));
            assert(cmp_pso != nullptr);
            assert(spirv_ctx.SetPipelineState(cmp_pso));
            assert(spirv_ctx.GetBoundComputePipelineState().IsValid());
            assert(spirv_ctx.GetBoundComputePipelineState().cs.entry_point == "ScarlettWave64ComputeMain");
            assert(spirv_ctx.GetBoundComputePipelineState().cs.spirv_words == cs_spv.spirv_words);

            // Create & bind Graphics PSO via PsoCacheManager (and verify cache hit)
            ID3D12PipelineState* gfx_pso1 = nullptr;
            ID3D12PipelineState* gfx_pso2 = nullptr;
            assert(SUCCEEDED(pso_cache.CreateGraphicsPipelineStateFromSpirv(vs_spv.spirv_words, ps_spv.spirv_words, &gfx_pso1)));
            assert(SUCCEEDED(pso_cache.CreateGraphicsPipelineStateFromSpirv(vs_spv.spirv_words, ps_spv.spirv_words, &gfx_pso2)));
            assert(gfx_pso1 != nullptr && gfx_pso1 == gfx_pso2);
            assert(spirv_ctx.SetPipelineState(gfx_pso1));
            assert(spirv_ctx.GetBoundGraphicsPipelineState().IsValid());
            assert(spirv_ctx.GetBoundGraphicsPipelineState().vs.entry_point == "ScarlettVertexMain");
            assert(spirv_ctx.GetBoundGraphicsPipelineState().ps.entry_point == "ScarlettPixelMain");

            // Execute PM4 IT_DISPATCH_DIRECT & IT_DRAW_INDEX_2 against bound SPIR-V PSOs
            const uint32_t spirv_pm4[] = {
                make_pm4_type3(0x15U, 4U), 8U, 4U, 1U, 0x00000000U,
                make_pm4_type3(0x27U, 5U), 3U, ib_lo, ib_hi, 3U, 0x00000000U
            };
            uint32_t executed = 0;
            assert(spirv_ctx.ExecutePm4CommandBuffer(spirv_pm4, &executed));
            assert(executed == 2U);
            assert(spirv_ctx.GetValidatedComputeDispatches() == 1ULL);
            assert(spirv_ctx.GetValidatedGraphicsDraws() == 1ULL);

            gfx_pso2->Release();
            gfx_pso1->Release();
            cmp_pso->Release();
        }

        // 11c. Verify PM4 IT_SET_SH_REG -> auto RDNA2->SPIR-V lift + validation on IT_DRAW_INDEX_2 & IT_DISPATCH_DIRECT
        const uint64_t cs_va = pso_arena_va + 0x200ULL;
        const uint64_t vs_va = pso_arena_va + 0x300ULL;
        const uint64_t ps_va = pso_arena_va + 0x400ULL;
        std::memcpy(reinterpret_cast<void*>(cs_va), rdna2_cs, sizeof(rdna2_cs));
        std::memcpy(reinterpret_cast<void*>(vs_va), rdna2_vs, sizeof(rdna2_vs));
        std::memcpy(reinterpret_cast<void*>(ps_va), rdna2_ps, sizeof(rdna2_ps));

        const uint32_t pm4_auto_lift[] = {
            make_pm4_type3(0x76U, 3U), 0x00000008U, static_cast<uint32_t>(ps_va >> 8), static_cast<uint32_t>(ps_va >> 40),
            make_pm4_type3(0x76U, 3U), 0x00000048U, static_cast<uint32_t>(vs_va >> 8), static_cast<uint32_t>(vs_va >> 40),
            make_pm4_type3(0x76U, 3U), 0x00000200U, static_cast<uint32_t>(cs_va >> 8), static_cast<uint32_t>(cs_va >> 40),
            make_pm4_type3(0x27U, 5U), 3U, ib_lo, ib_hi, 3U, 0x00000000U,
            make_pm4_type3(0x15U, 4U), 2U, 2U, 1U, 0x00000000U
        };
        uint32_t auto_pkts = 0;
        assert(spirv_ctx.ExecutePm4CommandBuffer(pm4_auto_lift, &auto_pkts));
        assert(auto_pkts == 5U);
        if (compiler.IsAvailable()) {
            assert(spirv_ctx.GetBoundComputePipelineState().IsValid());
            assert(spirv_ctx.GetBoundGraphicsPipelineState().IsValid());
        }

        std::fprintf(stdout,
                     "[TEST] GX12 SPIR-V Pipeline Binding (DxcAvailable=%d, CS_Words=%zu, VS_Words=%zu, PS_Words=%zu, ValidatedDraws=%llu, ValidatedDispatches=%llu) Verified.\n\n",
                     compiler.IsAvailable() ? 1 : 0,
                     spirv_ctx.GetBoundComputePipelineState().cs.spirv_words.size(),
                     spirv_ctx.GetBoundGraphicsPipelineState().vs.spirv_words.size(),
                     spirv_ctx.GetBoundGraphicsPipelineState().ps.spirv_words.size(),
                     static_cast<unsigned long long>(spirv_ctx.GetValidatedGraphicsDraws()),
                     static_cast<unsigned long long>(spirv_ctx.GetValidatedComputeDispatches()));
    }

    // 12. Verify D3D12X Resource/Descriptor/RootSig/IA Wiring + Multi-Threaded Guest Sync
    {
        scarlett::gx12::Gx12Context d3d12x_ctx;
        assert(SUCCEEDED(d3d12x_ctx.Initialize(arena_base, &dev_params)));
        scarlett::cpu::GuestThreadContext d3d12x_thread(arena_base + 0x02400000ULL, &d3d12x_ctx);
        assert(d3d12x_thread.InitializeThreadEnvironment());

        void* dev = nullptr;
        assert(scarlett::cpu::HleMsAbi_D3D12XboxCreateDevice(nullptr, nullptr, nullptr, &dev) == 0);
        assert(dev != nullptr);
        const auto* dev_vtbl = *reinterpret_cast<const uint64_t* const*>(dev);

        using FnCreateQueue   = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnCreateAlloc   = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        using FnCreateGfxPso  = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnCreateCmdList = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, void*, void*, const void*, void**);
        using FnCreateHeap    = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
        using FnGetIncSize    = uint32_t (__attribute__((ms_abi)) *)(void*, uint32_t);
        using FnCreateRootSig = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, size_t, const void*, void**);
        using FnCreateCbv     = void (__attribute__((ms_abi)) *)(void*, const void*, uint64_t);
        using FnCreateSrv     = void (__attribute__((ms_abi)) *)(void*, void*, const void*, uint64_t);
        using FnCreateUav     = void (__attribute__((ms_abi)) *)(void*, void*, void*, const void*, uint64_t);
        using FnCreateRes     = int32_t (__attribute__((ms_abi)) *)(void*, const void*, uint32_t, const void*, uint32_t, const void*, const void*, void**);
        using FnCreateFence   = int32_t (__attribute__((ms_abi)) *)(void*, uint64_t, uint32_t, const void*, void**);

        void* queue    = nullptr;
        void* alloc    = nullptr;
        void* fence    = nullptr;
        void* root_sig = nullptr;
        void* srv_heap = nullptr;
        assert(reinterpret_cast<FnCreateQueue>(static_cast<uintptr_t>(dev_vtbl[8]))(dev, nullptr, nullptr, &queue) == 0);
        assert(reinterpret_cast<FnCreateAlloc>(static_cast<uintptr_t>(dev_vtbl[9]))(dev, 0U, nullptr, &alloc) == 0);
        assert(reinterpret_cast<FnCreateFence>(static_cast<uintptr_t>(dev_vtbl[36]))(dev, 0ULL, 0U, nullptr, &fence) == 0);

        const uint8_t root_blob[16] = {1, 2, 3, 4, 5, 6, 7, 8};
        assert(reinterpret_cast<FnCreateRootSig>(static_cast<uintptr_t>(dev_vtbl[16]))(
            dev, 0U, root_blob, sizeof(root_blob), nullptr, &root_sig) == 0);

        struct { uint32_t type, num_desc, flags, node_mask; } heap_desc{0U, 4U, 1U, 0U};
        assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(
            dev, &heap_desc, nullptr, &srv_heap) == 0);
        const uint32_t inc_sz = reinterpret_cast<FnGetIncSize>(static_cast<uintptr_t>(dev_vtbl[15]))(dev, 0U);
        assert(inc_sz == 32U);

        // Create VB, IB, CB, and Texture2D committed resources
        struct {
            uint32_t dimension; uint64_t alignment; uint64_t width; uint32_t height;
            uint16_t depth; uint16_t mips; uint32_t format;
        } vb_desc{1U, 0ULL, 256ULL, 1U, 1U, 1U, 0U},
          tex_desc{3U, 0ULL, 4ULL, 4U, 1U, 1U, 28U};

        void* vb_res = nullptr; void* ib_res = nullptr; void* cb_res = nullptr; void* tex_res = nullptr;
        assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &vb_desc, 0U, nullptr, nullptr, &vb_res) == 0);
        assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &vb_desc, 0U, nullptr, nullptr, &ib_res) == 0);
        assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &vb_desc, 0U, nullptr, nullptr, &cb_res) == 0);
        assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &tex_desc, 0U, nullptr, nullptr, &tex_res) == 0);

        using FnResMap   = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
        using FnResUnmap = void (__attribute__((ms_abi)) *)(void*, uint32_t, const void*);
        using FnResVa    = uint64_t (__attribute__((ms_abi)) *)(void*);

        auto map_write = [&](void* res, const void* src, size_t len) -> uint64_t {
            const auto* rvtbl = *reinterpret_cast<const uint64_t* const*>(res);
            void* ptr = nullptr;
            assert(reinterpret_cast<FnResMap>(static_cast<uintptr_t>(rvtbl[8]))(res, 0U, nullptr, &ptr) == 0);
            std::memcpy(ptr, src, len);
            reinterpret_cast<FnResUnmap>(static_cast<uintptr_t>(rvtbl[9]))(res, 0U, nullptr);
            return reinterpret_cast<FnResVa>(static_cast<uintptr_t>(rvtbl[11]))(res);
        };

        const float vb_data[12] = {0.f, 0.5f, 0.f, 1.f, -0.5f, -0.5f, 0.f, 1.f, 0.5f, -0.5f, 0.f, 1.f};
        const uint16_t ib_data[3] = {0U, 1U, 2U};
        const uint32_t cb_data[4] = {0x11111111U, 0x22222222U, 0x33333333U, 0x44444444U};
        const uint8_t tex_data[64] = {0xFFU};
        const uint64_t vb_va  = map_write(vb_res, vb_data, sizeof(vb_data));
        const uint64_t ib_va  = map_write(ib_res, ib_data, sizeof(ib_data));
        const uint64_t cb_va  = map_write(cb_res, cb_data, sizeof(cb_data));
        const uint64_t tex_va = map_write(tex_res, tex_data, sizeof(tex_data));

        scarlett::gx12::CommittedResourceRecord rec_check{};
        assert(d3d12x_ctx.TryGetCommittedResource(tex_va, rec_check));
        assert(rec_check.dimension == D3D12_RESOURCE_DIMENSION_TEXTURE2D && rec_check.width == 4U && rec_check.height == 4U);

        // Descriptor heap handles + CBV/SRV/UAV creation
        using FnHeapStart = uint64_t* (__attribute__((ms_abi)) *)(void*, uint64_t*);
        const auto* heap_vtbl = *reinterpret_cast<const uint64_t* const*>(srv_heap);
        uint64_t cpu_start = 0ULL;
        uint64_t gpu_start = 0ULL;
        reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(heap_vtbl[9]))(srv_heap, &cpu_start);
        reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(heap_vtbl[10]))(srv_heap, &gpu_start);
        assert(cpu_start != 0ULL && gpu_start == cpu_start);

        struct { uint64_t buf_loc; uint32_t sz; uint32_t pad; } cbv_desc{cb_va, 256U, 0U};
        struct { uint32_t fmt, dim, map; uint32_t mips[4]; } srv_desc{28U, 4U, 0x1688U, {0U, 1U, 0U, 0U}};
        struct { uint32_t fmt, dim; } uav_desc{0U, 1U};
        reinterpret_cast<FnCreateCbv>(static_cast<uintptr_t>(dev_vtbl[17]))(dev, &cbv_desc, cpu_start + 0ULL * inc_sz);
        reinterpret_cast<FnCreateSrv>(static_cast<uintptr_t>(dev_vtbl[18]))(dev, tex_res, &srv_desc, cpu_start + 1ULL * inc_sz);
        reinterpret_cast<FnCreateUav>(static_cast<uintptr_t>(dev_vtbl[19]))(dev, cb_res, nullptr, &uav_desc, cpu_start + 2ULL * inc_sz);

        // Create Graphics PSO & Command List
        const uint32_t vs_isa[] = { 0x7E000203U, 0xC40018CFU, 0x00000000U, 0xBF810000U };
        const uint32_t ps_isa[] = { 0x7E000211U, 0xC400180FU, 0x00000000U, 0xBF810000U };
        struct {
            void* rs;
            struct { const void* code; size_t len; } vs, ps, ds, hs, gs;
        } pso_desc{root_sig, {vs_isa, sizeof(vs_isa)}, {ps_isa, sizeof(ps_isa)}, {}, {}, {}};
        void* pso = nullptr;
        assert(reinterpret_cast<FnCreateGfxPso>(static_cast<uintptr_t>(dev_vtbl[10]))(dev, &pso_desc, nullptr, &pso) == 0);

        void* cmd_list = nullptr;
        assert(reinterpret_cast<FnCreateCmdList>(static_cast<uintptr_t>(dev_vtbl[12]))(
            dev, 0U, 0U, alloc, pso, nullptr, &cmd_list) == 0);
        const auto* cl_vtbl = *reinterpret_cast<const uint64_t* const*>(cmd_list);

        using FnClClose        = int32_t (__attribute__((ms_abi)) *)(void*);
        using FnClSetPso       = void (__attribute__((ms_abi)) *)(void*, void*);
        using FnClBarrier      = void (__attribute__((ms_abi)) *)(void*, uint32_t, const void*);
        using FnClSetHeaps     = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
        using FnClSetRootSig   = void (__attribute__((ms_abi)) *)(void*, void*);
        using FnClSetRootTable = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint64_t);
        using FnClSetIb        = void (__attribute__((ms_abi)) *)(void*, const void*);
        using FnClSetVb        = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, const void*);
        using FnClDrawIdx      = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);

        struct { uint32_t type, flags; void* res; uint32_t sub, s_before, s_after; } barrier{
            0U, 0U, tex_res, 0xFFFFFFFFU, D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_GENERIC_READ
        };
        struct { uint64_t va; uint32_t sz, stride; } vb_view{vb_va, sizeof(vb_data), 16U};
        struct { uint64_t va; uint32_t sz, fmt; } ib_view{ib_va, sizeof(ib_data), 57U};

        reinterpret_cast<FnClSetPso>(static_cast<uintptr_t>(cl_vtbl[25]))(cmd_list, pso);
        reinterpret_cast<FnClBarrier>(static_cast<uintptr_t>(cl_vtbl[26]))(cmd_list, 1U, &barrier);
        reinterpret_cast<FnClSetHeaps>(static_cast<uintptr_t>(cl_vtbl[28]))(cmd_list, 1U, &srv_heap);
        reinterpret_cast<FnClSetRootSig>(static_cast<uintptr_t>(cl_vtbl[30]))(cmd_list, root_sig);
        reinterpret_cast<FnClSetRootTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 0U, gpu_start + 0ULL * inc_sz);
        reinterpret_cast<FnClSetRootTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 1U, gpu_start + 1ULL * inc_sz);
        reinterpret_cast<FnClSetVb>(static_cast<uintptr_t>(cl_vtbl[44]))(cmd_list, 0U, 1U, &vb_view);
        reinterpret_cast<FnClSetIb>(static_cast<uintptr_t>(cl_vtbl[43]))(cmd_list, &ib_view);
        reinterpret_cast<FnClDrawIdx>(static_cast<uintptr_t>(cl_vtbl[13]))(cmd_list, 3U, 1U, 0U, 0, 0U);
        assert(reinterpret_cast<FnClClose>(static_cast<uintptr_t>(cl_vtbl[9]))(cmd_list) == 0);

        const auto* q_vtbl = *reinterpret_cast<const uint64_t* const*>(queue);
        using FnExecCmdLists = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
        using FnQueueSignal  = int32_t (__attribute__((ms_abi)) *)(void*, void*, uint64_t);
        reinterpret_cast<FnExecCmdLists>(static_cast<uintptr_t>(q_vtbl[10]))(queue, 1U, &cmd_list);

        assert(d3d12x_ctx.GetBoundGraphicsRootSignature() == reinterpret_cast<uint64_t>(root_sig));
        assert(d3d12x_ctx.GetBoundGraphicsDescriptorSlot(0U) != 0U);
        assert(d3d12x_ctx.GetBoundGraphicsDescriptorSlot(1U) != 0U);
        assert(d3d12x_ctx.GetBoundVertexBuffer(0U).buffer_location == vb_va);
        assert(d3d12x_ctx.GetBoundVertexBuffer(0U).stride_in_bytes == 16U);
        assert(d3d12x_ctx.GetBoundIndexBufferVa() == ib_va);
        assert(d3d12x_ctx.GetResourceBarrierCount() >= 1ULL);
        assert(d3d12x_ctx.TryGetCommittedResource(tex_va, rec_check));
        assert(rec_check.current_state == D3D12_RESOURCE_STATE_GENERIC_READ);
        assert(d3d12x_ctx.GetValidatedGraphicsDraws() == 1ULL);

        // Multi-threaded Guest CreateThread + WaitForSingleObject/MultipleObjects + CriticalSection + Fence Event sync
        HANDLE fence_event = scarlett::kernelx::HLE_CreateEventW(nullptr, TRUE, FALSE, nullptr);
        HANDLE done_event  = scarlett::kernelx::HLE_CreateEventW(nullptr, FALSE, FALSE, nullptr);
        assert(fence_event != nullptr && done_event != nullptr);

        const auto* f_vtbl = *reinterpret_cast<const uint64_t* const*>(fence);
        using FnFenceGetVal   = uint64_t (__attribute__((ms_abi)) *)(void*);
        using FnFenceSetEvent = int32_t (__attribute__((ms_abi)) *)(void*, uint64_t, void*);

        assert(reinterpret_cast<FnFenceSetEvent>(static_cast<uintptr_t>(f_vtbl[9]))(fence, 77ULL, fence_event) == 0);
        assert(scarlett::kernelx::HLE_WaitForSingleObject(fence_event, 0U) == WAIT_TIMEOUT);
        assert(reinterpret_cast<FnFenceGetVal>(static_cast<uintptr_t>(f_vtbl[7]))(fence) == 0ULL);

        struct SyncSharedState {
            CRITICAL_SECTION cs{};
            void*            queue       = nullptr;
            void*            fence       = nullptr;
            HANDLE           fence_event = nullptr;
            HANDLE           done_event  = nullptr;
            uint32_t         counter     = 0U;
            uint64_t         observed_fence = 0ULL;
        } sync_state{};
        scarlett::kernelx::HLE_InitializeCriticalSection(&sync_state.cs);
        sync_state.queue       = queue;
        sync_state.fence       = fence;
        sync_state.fence_event = fence_event;
        sync_state.done_event  = done_event;

        auto signal_worker = [](LPVOID param) SCARLETT_MS_ABI -> DWORD {
            auto* st = static_cast<SyncSharedState*>(param);
            scarlett::kernelx::HLE_EnterCriticalSection(&st->cs);
            ++st->counter;
            scarlett::kernelx::HLE_LeaveCriticalSection(&st->cs);

            const auto* qv = *reinterpret_cast<const uint64_t* const*>(st->queue);
            reinterpret_cast<FnQueueSignal>(static_cast<uintptr_t>(qv[14]))(st->queue, st->fence, 77ULL);
            return 0U;
        };

        auto render_wait_worker = [](LPVOID param) SCARLETT_MS_ABI -> DWORD {
            auto* st = static_cast<SyncSharedState*>(param);
            const DWORD w = scarlett::kernelx::HLE_WaitForSingleObject(st->fence_event, INFINITE);
            if (w != WAIT_OBJECT_0) return 1U;

            const auto* fv = *reinterpret_cast<const uint64_t* const*>(st->fence);
            st->observed_fence = reinterpret_cast<FnFenceGetVal>(static_cast<uintptr_t>(fv[7]))(st->fence);

            scarlett::kernelx::HLE_EnterCriticalSection(&st->cs);
            ++st->counter;
            scarlett::kernelx::HLE_LeaveCriticalSection(&st->cs);

            scarlett::kernelx::HLE_SetEvent(st->done_event);
            return 0U;
        };

        DWORD tid1 = 0U, tid2 = 0U;
        HANDLE t1 = scarlett::cpu::HleMsAbi_CreateThread(nullptr, 0U, signal_worker, &sync_state, 0U, &tid1);
        HANDLE t2 = scarlett::cpu::HleMsAbi_CreateThread(nullptr, 0U, render_wait_worker, &sync_state, CREATE_SUSPENDED, &tid2);
        assert(t1 != nullptr && t2 != nullptr && tid1 != 0U && tid2 != 0U);
        assert(scarlett::kernelx::HLE_ResumeThread(t2) == 1U);

        HANDLE wait_handles[3] = {t1, t2, done_event};
        const DWORD mw = scarlett::kernelx::HLE_WaitForMultipleObjects(3U, wait_handles, TRUE, INFINITE);
        assert(mw == WAIT_OBJECT_0);

        DWORD rc1 = 99U, rc2 = 99U;
        assert(scarlett::kernelx::HLE_GetExitCodeThread(t1, &rc1) && rc1 == 0U);
        assert(scarlett::kernelx::HLE_GetExitCodeThread(t2, &rc2) && rc2 == 0U);
        assert(sync_state.counter == 2U);
        assert(sync_state.observed_fence == 77ULL);

        scarlett::kernelx::HLE_CloseHandle(t1);
        scarlett::kernelx::HLE_CloseHandle(t2);
        scarlett::kernelx::HLE_CloseHandle(fence_event);
        scarlett::kernelx::HLE_CloseHandle(done_event);
        scarlett::kernelx::HLE_DeleteCriticalSection(&sync_state.cs);

        std::fprintf(stdout,
                     "[TEST] D3D12X Resource/Descriptor/RootSig/IA & Guest Multi-Thread Sync (Draws=%llu, Fence=%llu, Counter=%u) Verified.\n\n",
                     static_cast<unsigned long long>(d3d12x_ctx.GetValidatedGraphicsDraws()),
                     static_cast<unsigned long long>(sync_state.observed_fence),
                     sync_state.counter);
    }

    // 13. Verify DXBC/DXIL Container Translation + PsoCacheManager Bytecode Cache + Real Vulkan Buffer/Draw/Dispatch Execution
    {
        scarlett::shader_lifter::DxilSpirvCompiler dxc_compiler;
        if (dxc_compiler.IsAvailable()) {
            const std::string vs_hlsl = R"(
                cbuffer TintCB : register(b0) { float4 tint; };
                struct VSIn {
                    float4 pos : POSITION;
                    float4 col : COLOR0;
                };
                struct VSOut {
                    float4 pos : SV_Position;
                    float4 col : COLOR0;
                };
                VSOut main(VSIn i) {
                    VSOut o;
                    o.pos = i.pos;
                    o.col = i.col * tint;
                    return o;
                }
            )";
            const std::string ps_hlsl = R"(
                struct PSIn {
                    float4 pos : SV_Position;
                    float4 col : COLOR0;
                };
                float4 main(PSIn i) : SV_Target0 {
                    return i.col;
                }
            )";
            const std::string cs_hlsl = R"(
                RWByteAddressBuffer uav0 : register(u0);
                [numthreads(1, 1, 1)]
                void main(uint3 tid : SV_DispatchThreadID) {
                    uav0.Store(0, 0x12345678u);
                    uav0.Store(4, 0xCAFEBABEu);
                }
            )";

            const auto vs_dxil = dxc_compiler.CompileHlslToDxil(vs_hlsl, L"main", L"vs_6_0");
            const auto ps_dxil = dxc_compiler.CompileHlslToDxil(ps_hlsl, L"main", L"ps_6_0");
            const auto cs_dxil = dxc_compiler.CompileHlslToDxil(cs_hlsl, L"main", L"cs_6_0");
            assert(vs_dxil.success && ps_dxil.success && cs_dxil.success);

            uint32_t vs_magic = 0, ps_magic = 0, cs_magic = 0;
            std::memcpy(&vs_magic, vs_dxil.container_bytes.data(), 4);
            std::memcpy(&ps_magic, ps_dxil.container_bytes.data(), 4);
            std::memcpy(&cs_magic, cs_dxil.container_bytes.data(), 4);
            assert(vs_magic == 0x43425844U && ps_magic == 0x43425844U && cs_magic == 0x43425844U);

            auto run_stage13_pipeline = [&](bool enable_vulkan_offscreen) {
                scarlett::gx12::Gx12Context ctx13;
                assert(SUCCEEDED(ctx13.Initialize(arena_base, &dev_params)));

                scarlett::gx12::ScarlettDisplayEngine display13;
                if (enable_vulkan_offscreen) {
                    assert(SUCCEEDED(display13.InitializeOffscreenVulkan(256U, 256U)));
                    ctx13.AttachDisplayEngine(&display13);
                }

                scarlett::cpu::GuestThreadContext thread13(arena_base + 0x02C00000ULL, &ctx13);
                assert(thread13.InitializeThreadEnvironment());

                void* dev = nullptr;
                assert(scarlett::cpu::HleMsAbi_D3D12XboxCreateDevice(nullptr, nullptr, nullptr, &dev) == 0);
                const auto* dev_vtbl = *reinterpret_cast<const uint64_t* const*>(dev);

                using FnCreateQueue   = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnCreateAlloc   = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
                using FnCreateGfxPso  = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnCreateCmpPso  = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnCreateCmdList = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, void*, void*, const void*, void**);
                using FnCreateHeap    = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnGetIncSize    = uint32_t (__attribute__((ms_abi)) *)(void*, uint32_t);
                using FnCreateRootSig = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, size_t, const void*, void**);
                using FnCreateCbv     = void (__attribute__((ms_abi)) *)(void*, const void*, uint64_t);
                using FnCreateUav     = void (__attribute__((ms_abi)) *)(void*, void*, void*, const void*, uint64_t);
                using FnCreateRes     = int32_t (__attribute__((ms_abi)) *)(void*, const void*, uint32_t, const void*, uint32_t, const void*, const void*, void**);
                using FnResMap        = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
                using FnResUnmap      = void (__attribute__((ms_abi)) *)(void*, uint32_t, const void*);
                using FnResVa         = uint64_t (__attribute__((ms_abi)) *)(void*);
                using FnHeapStart     = uint64_t* (__attribute__((ms_abi)) *)(void*, uint64_t*);

                void* queue = nullptr; void* alloc = nullptr; void* root_sig = nullptr; void* heap = nullptr;
                assert(reinterpret_cast<FnCreateQueue>(static_cast<uintptr_t>(dev_vtbl[8]))(dev, nullptr, nullptr, &queue) == 0);
                assert(reinterpret_cast<FnCreateAlloc>(static_cast<uintptr_t>(dev_vtbl[9]))(dev, 0U, nullptr, &alloc) == 0);
                const uint8_t root_blob[16] = {9, 8, 7, 6};
                assert(reinterpret_cast<FnCreateRootSig>(static_cast<uintptr_t>(dev_vtbl[16]))(dev, 0U, root_blob, sizeof(root_blob), nullptr, &root_sig) == 0);
                struct { uint32_t type, num_desc, flags, node_mask; } heap_desc{0U, 4U, 1U, 0U};
                assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(dev, &heap_desc, nullptr, &heap) == 0);
                const uint32_t inc_sz = reinterpret_cast<FnGetIncSize>(static_cast<uintptr_t>(dev_vtbl[15]))(dev, 0U);

                const auto* heap_vtbl = *reinterpret_cast<const uint64_t* const*>(heap);
                uint64_t cpu_start = 0ULL, gpu_start = 0ULL;
                reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(heap_vtbl[9]))(heap, &cpu_start);
                reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(heap_vtbl[10]))(heap, &gpu_start);

                // Negative test: stage-mismatched DXBC container (VS passed as CS) must fail
                struct {
                    void* rs;
                    struct { const void* code; size_t len; } cs;
                    uint32_t node_mask;
                    struct { const void* code; size_t len; } cached;
                    uint32_t flags;
                } bad_cmp_desc{root_sig, {vs_dxil.container_bytes.data(), vs_dxil.container_bytes.size()}, 0U, {}, 0U};
                void* bad_pso = nullptr;
                assert(reinterpret_cast<FnCreateCmpPso>(static_cast<uintptr_t>(dev_vtbl[11]))(dev, &bad_cmp_desc, nullptr, &bad_pso) < 0);

                // Create Graphics & Compute PSOs from real DXBC/DXIL containers + verify bytecode cache hit
                struct {
                    void* rs;
                    struct { const void* code; size_t len; } vs, ps, ds, hs, gs;
                } gfx_desc{
                    root_sig,
                    {vs_dxil.container_bytes.data(), vs_dxil.container_bytes.size()},
                    {ps_dxil.container_bytes.data(), ps_dxil.container_bytes.size()},
                    {}, {}, {}
                };
                void* gfx_pso = nullptr;
                assert(reinterpret_cast<FnCreateGfxPso>(static_cast<uintptr_t>(dev_vtbl[10]))(dev, &gfx_desc, nullptr, &gfx_pso) == 0);
                assert(ctx13.GetOrCreatePsoCache().GetCachedShaderCount() == 2U);

                void* gfx_pso_cached = nullptr;
                assert(reinterpret_cast<FnCreateGfxPso>(static_cast<uintptr_t>(dev_vtbl[10]))(dev, &gfx_desc, nullptr, &gfx_pso_cached) == 0);
                assert(gfx_pso_cached != nullptr);

                struct {
                    void* rs;
                    struct { const void* code; size_t len; } cs;
                    uint32_t node_mask;
                    struct { const void* code; size_t len; } cached;
                    uint32_t flags;
                } cmp_desc{root_sig, {cs_dxil.container_bytes.data(), cs_dxil.container_bytes.size()}, 0U, {}, 0U};
                void* cmp_pso = nullptr;
                assert(reinterpret_cast<FnCreateCmpPso>(static_cast<uintptr_t>(dev_vtbl[11]))(dev, &cmp_desc, nullptr, &cmp_pso) == 0);
                assert(ctx13.GetOrCreatePsoCache().GetCachedShaderCount() == 3U);

                // Verify second CreateComputePipelineState hits shader cache for identical CS DXIL
                cmp_desc.node_mask = 1U;
                void* cmp_pso_2 = nullptr;
                assert(reinterpret_cast<FnCreateCmpPso>(static_cast<uintptr_t>(dev_vtbl[11]))(dev, &cmp_desc, nullptr, &cmp_pso_2) == 0);
                assert(ctx13.GetOrCreatePsoCache().GetShaderCacheHits() >= 1ULL);

                // Create Committed Resources: VB (3 vertices x float4 pos + float4 color), IB, CBV, UAV
                struct {
                    uint32_t dimension; uint64_t alignment; uint64_t width; uint32_t height;
                    uint16_t depth; uint16_t mips; uint32_t format;
                } buf_desc{1U, 0ULL, 256ULL, 1U, 1U, 1U, 0U};
                void* vb_res = nullptr; void* ib_res = nullptr; void* cb_res = nullptr; void* uav_res = nullptr;
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &vb_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &ib_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &cb_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &buf_desc, 0U, nullptr, nullptr, &uav_res) == 0);

                auto write_buf = [&](void* res, const void* src, size_t len) -> uint64_t {
                    const auto* rv = *reinterpret_cast<const uint64_t* const*>(res);
                    void* ptr = nullptr;
                    assert(reinterpret_cast<FnResMap>(static_cast<uintptr_t>(rv[8]))(res, 0U, nullptr, &ptr) == 0);
                    if (src && len > 0) std::memcpy(ptr, src, len);
                    else std::memset(ptr, 0, 256U);
                    reinterpret_cast<FnResUnmap>(static_cast<uintptr_t>(rv[9]))(res, 0U, nullptr);
                    return reinterpret_cast<FnResVa>(static_cast<uintptr_t>(rv[11]))(res);
                };

                struct Vertex { float pos[4]; float col[4]; };
                const Vertex tri_verts[3] = {
                    {{-0.8f, -0.8f, 0.5f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
                    {{ 0.8f, -0.8f, 0.5f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}},
                    {{ 0.0f,  0.8f, 0.5f, 1.0f}, {1.0f, 1.0f, 1.0f, 1.0f}}
                };
                const uint16_t tri_idx[3] = {0U, 1U, 2U};
                const float tint_cb[4] = {0.25f, 1.0f, 0.5f, 1.0f}; // green-tinted white triangle

                const uint64_t vb_va  = write_buf(vb_res, tri_verts, sizeof(tri_verts));
                const uint64_t ib_va  = write_buf(ib_res, tri_idx, sizeof(tri_idx));
                const uint64_t cb_va  = write_buf(cb_res, tint_cb, sizeof(tint_cb));
                const uint64_t uav_va = write_buf(uav_res, nullptr, 0U);

                struct { uint64_t buf_loc; uint32_t sz; uint32_t pad; } cbv_d{cb_va, 256U, 0U};
                struct { uint32_t fmt, dim; } uav_d{0U, 1U};
                reinterpret_cast<FnCreateCbv>(static_cast<uintptr_t>(dev_vtbl[17]))(dev, &cbv_d, cpu_start + 0ULL * inc_sz);
                reinterpret_cast<FnCreateUav>(static_cast<uintptr_t>(dev_vtbl[19]))(dev, uav_res, nullptr, &uav_d, cpu_start + 1ULL * inc_sz);

                void* cmd_list = nullptr;
                assert(reinterpret_cast<FnCreateCmdList>(static_cast<uintptr_t>(dev_vtbl[12]))(
                    dev, 0U, 0U, alloc, gfx_pso, nullptr, &cmd_list) == 0);
                const auto* cl_vtbl = *reinterpret_cast<const uint64_t* const*>(cmd_list);

                using FnClClose          = int32_t (__attribute__((ms_abi)) *)(void*);
                using FnClSetPso         = void (__attribute__((ms_abi)) *)(void*, void*);
                using FnClSetHeaps       = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
                using FnClSetGfxRootSig  = void (__attribute__((ms_abi)) *)(void*, void*);
                using FnClSetCmpRootSig  = void (__attribute__((ms_abi)) *)(void*, void*);
                using FnClSetGfxTable    = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint64_t);
                using FnClSetCmpTable    = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint64_t);
                using FnClSetIb          = void (__attribute__((ms_abi)) *)(void*, const void*);
                using FnClSetVb          = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, const void*);
                using FnClDrawIdx        = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);
                using FnClDispatch       = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t);

                struct { uint64_t va; uint32_t sz, stride; } vb_view{vb_va, sizeof(tri_verts), sizeof(Vertex)};
                struct { uint64_t va; uint32_t sz, fmt; } ib_view{ib_va, sizeof(tri_idx), 57U};

                reinterpret_cast<FnClSetPso>(static_cast<uintptr_t>(cl_vtbl[25]))(cmd_list, gfx_pso);
                reinterpret_cast<FnClSetHeaps>(static_cast<uintptr_t>(cl_vtbl[28]))(cmd_list, 1U, &heap);
                reinterpret_cast<FnClSetGfxRootSig>(static_cast<uintptr_t>(cl_vtbl[30]))(cmd_list, root_sig);
                reinterpret_cast<FnClSetGfxTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 0U, gpu_start + 0ULL * inc_sz);
                reinterpret_cast<FnClSetVb>(static_cast<uintptr_t>(cl_vtbl[44]))(cmd_list, 0U, 1U, &vb_view);
                reinterpret_cast<FnClSetIb>(static_cast<uintptr_t>(cl_vtbl[43]))(cmd_list, &ib_view);
                reinterpret_cast<FnClDrawIdx>(static_cast<uintptr_t>(cl_vtbl[13]))(cmd_list, 3U, 1U, 0U, 0, 0U);

                reinterpret_cast<FnClSetPso>(static_cast<uintptr_t>(cl_vtbl[25]))(cmd_list, cmp_pso);
                reinterpret_cast<FnClSetCmpRootSig>(static_cast<uintptr_t>(cl_vtbl[29]))(cmd_list, root_sig);
                reinterpret_cast<FnClSetCmpTable>(static_cast<uintptr_t>(cl_vtbl[31]))(cmd_list, 0U, gpu_start + 1ULL * inc_sz);
                reinterpret_cast<FnClDispatch>(static_cast<uintptr_t>(cl_vtbl[14]))(cmd_list, 1U, 1U, 1U);
                assert(reinterpret_cast<FnClClose>(static_cast<uintptr_t>(cl_vtbl[9]))(cmd_list) == 0);

                const auto* q_vtbl = *reinterpret_cast<const uint64_t* const*>(queue);
                using FnExecCmdLists = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
                reinterpret_cast<FnExecCmdLists>(static_cast<uintptr_t>(q_vtbl[10]))(queue, 1U, &cmd_list);

                void* swap_chain = scarlett::cpu::CreateGuestSwapChain(&ctx13, 3U);
                assert(swap_chain != nullptr);
                const auto* sc_vtbl = *reinterpret_cast<const uint64_t* const*>(swap_chain);
                using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);
                assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(sc_vtbl[8]))(swap_chain, 1U, 0U) == 0);

                assert(ctx13.GetBoundGraphicsPipelineState().IsValid());
                assert(ctx13.GetBoundComputePipelineState().IsValid());
                assert(ctx13.GetValidatedGraphicsDraws() == 1ULL);
                assert(ctx13.GetValidatedComputeDispatches() == 1ULL);
                assert(ctx13.GetPresentCount() == 1ULL);

                uint8_t center_rgba[4]{};
                uint32_t uav_word0 = 0U, uav_word1 = 0U;
                bool vulkan_active = (enable_vulkan_offscreen && display13.Device() != VK_NULL_HANDLE);
                if (vulkan_active) {
                    assert(display13.GetSubmittedDrawCount() == 1ULL);
                    assert(display13.GetSubmittedDispatchCount() == 1ULL);
                    assert(display13.GetPresentSubmittedCount() == 1ULL);
                    assert(display13.GetRegisteredVmemBufferCount() >= 3U);

                    const auto* uav_words = reinterpret_cast<const uint32_t*>(uav_va);
                    uav_word0 = uav_words[0];
                    uav_word1 = uav_words[1];
                    assert(uav_word0 == 0x12345678U);
                    assert(uav_word1 == 0xCAFEBABEU);

                    assert(display13.ReadbackOffscreenColorPixel(128U, 128U, center_rgba));
                    // Expect green-tinted triangle pixel around (64, 255, 128, 255)
                    assert(center_rgba[1] >= 200U && center_rgba[0] <= 100U && center_rgba[2] >= 100U && center_rgba[3] == 255U);
                } else {
                    assert(display13.Device() == VK_NULL_HANDLE);
                }

                std::fprintf(stdout,
                             "[TEST] Stage 13 %s Pipeline (CachedShaders=%zu, CacheHits=%llu, Draws=%llu, Dispatches=%llu, UAV=0x%08X/0x%08X, PixelRGBA=(%u,%u,%u,%u)) Verified.\n",
                             vulkan_active ? "Vulkan-Active" : "Headless",
                             ctx13.GetOrCreatePsoCache().GetCachedShaderCount(),
                             static_cast<unsigned long long>(ctx13.GetOrCreatePsoCache().GetShaderCacheHits()),
                             static_cast<unsigned long long>(ctx13.GetValidatedGraphicsDraws()),
                             static_cast<unsigned long long>(ctx13.GetValidatedComputeDispatches()),
                             uav_word0, uav_word1,
                             center_rgba[0], center_rgba[1], center_rgba[2], center_rgba[3]);
            };

            // Verify both real Vulkan execution (offscreen) and headless VK_NULL_HANDLE fallback path
            run_stage13_pipeline(true);
            run_stage13_pipeline(false);
        } else {
            std::fprintf(stdout, "[TEST] Stage 13 skipped DXIL tests (libdxcompiler unavailable).\n");
        }
        std::fprintf(stdout, "\n");
    }

    // ---------------------------------------------------------
    // 14. D3D12X Texture2D SRV + Sampler + Custom RTV/DSV & Depth Test Pipeline
    // ---------------------------------------------------------
    {
        scarlett::shader_lifter::DxilSpirvCompiler dxc14;
        if (dxc14.IsAvailable()) {
            const std::string vs14_hlsl = R"(
                struct VSIn {
                    float4 pos : POSITION;
                    float2 uv  : TEXCOORD0;
                };
                struct VSOut {
                    float4 pos : SV_Position;
                    float2 uv  : TEXCOORD0;
                };
                VSOut main(VSIn i) {
                    VSOut o;
                    o.pos = i.pos;
                    o.uv  = i.uv;
                    return o;
                }
            )";
            const std::string ps14_hlsl = R"(
                Texture2D<float4> tex0 : register(t0);
                SamplerState samp0 : register(s0);
                struct PSIn {
                    float4 pos : SV_Position;
                    float2 uv  : TEXCOORD0;
                };
                float4 main(PSIn i) : SV_Target0 {
                    return tex0.Sample(samp0, i.uv);
                }
            )";
            const auto vs14_dxil = dxc14.CompileHlslToDxil(vs14_hlsl, L"main", L"vs_6_0");
            const auto ps14_dxil = dxc14.CompileHlslToDxil(ps14_hlsl, L"main", L"ps_6_0");
            assert(vs14_dxil.success && ps14_dxil.success);

            auto run_stage14_pipeline = [&](bool enable_vulkan_offscreen) {
                scarlett::gx12::Gx12Context ctx14;
                assert(SUCCEEDED(ctx14.Initialize(arena_base, &dev_params)));

                scarlett::gx12::ScarlettDisplayEngine display14;
                if (enable_vulkan_offscreen) {
                    assert(SUCCEEDED(display14.InitializeOffscreenVulkan(256U, 256U)));
                    ctx14.AttachDisplayEngine(&display14);
                }

                scarlett::cpu::GuestThreadContext thread14(arena_base + 0x03400000ULL, &ctx14);
                assert(thread14.InitializeThreadEnvironment());

                void* dev = nullptr;
                assert(scarlett::cpu::HleMsAbi_D3D12XboxCreateDevice(nullptr, nullptr, nullptr, &dev) == 0);
                const auto* dev_vtbl = *reinterpret_cast<const uint64_t* const*>(dev);

                using FnCreateQueue   = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnCreateAlloc   = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
                using FnCreateGfxPso  = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnCreateCmdList = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, void*, void*, const void*, void**);
                using FnCreateHeap    = int32_t (__attribute__((ms_abi)) *)(void*, const void*, const void*, void**);
                using FnGetIncSize    = uint32_t (__attribute__((ms_abi)) *)(void*, uint32_t);
                using FnCreateRootSig = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, size_t, const void*, void**);
                using FnCreateSrv     = void (__attribute__((ms_abi)) *)(void*, void*, const void*, uint64_t);
                using FnCreateRtv     = void (__attribute__((ms_abi)) *)(void*, void*, const void*, uint64_t);
                using FnCreateDsv     = void (__attribute__((ms_abi)) *)(void*, void*, const void*, uint64_t);
                using FnCreateSampler = void (__attribute__((ms_abi)) *)(void*, const void*, uint64_t);
                using FnCreateRes     = int32_t (__attribute__((ms_abi)) *)(void*, const void*, uint32_t, const void*, uint32_t, const void*, const void*, void**);
                using FnResMap        = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, const void*, void**);
                using FnResUnmap      = void (__attribute__((ms_abi)) *)(void*, uint32_t, const void*);
                using FnResVa         = uint64_t (__attribute__((ms_abi)) *)(void*);
                using FnHeapStart     = uint64_t* (__attribute__((ms_abi)) *)(void*, uint64_t*);

                void* queue = nullptr; void* alloc = nullptr; void* root_sig = nullptr;
                void* srv_heap = nullptr; void* samp_heap = nullptr; void* rtv_heap = nullptr; void* dsv_heap = nullptr;
                assert(reinterpret_cast<FnCreateQueue>(static_cast<uintptr_t>(dev_vtbl[8]))(dev, nullptr, nullptr, &queue) == 0);
                assert(reinterpret_cast<FnCreateAlloc>(static_cast<uintptr_t>(dev_vtbl[9]))(dev, 0U, nullptr, &alloc) == 0);
                const uint8_t root_blob[16] = {14, 15, 16, 17};
                assert(reinterpret_cast<FnCreateRootSig>(static_cast<uintptr_t>(dev_vtbl[16]))(dev, 0U, root_blob, sizeof(root_blob), nullptr, &root_sig) == 0);

                struct { uint32_t type, num_desc, flags, node_mask; } srv_hd{0U, 4U, 1U, 0U};
                struct { uint32_t type, num_desc, flags, node_mask; } samp_hd{1U, 2U, 1U, 0U};
                struct { uint32_t type, num_desc, flags, node_mask; } rtv_hd{2U, 2U, 0U, 0U};
                struct { uint32_t type, num_desc, flags, node_mask; } dsv_hd{3U, 2U, 0U, 0U};
                assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(dev, &srv_hd, nullptr, &srv_heap) == 0);
                assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(dev, &samp_hd, nullptr, &samp_heap) == 0);
                assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(dev, &rtv_hd, nullptr, &rtv_heap) == 0);
                assert(reinterpret_cast<FnCreateHeap>(static_cast<uintptr_t>(dev_vtbl[14]))(dev, &dsv_hd, nullptr, &dsv_heap) == 0);
                const uint32_t inc_sz = reinterpret_cast<FnGetIncSize>(static_cast<uintptr_t>(dev_vtbl[15]))(dev, 0U);

                auto get_heap_starts = [](void* h, uint64_t& cpu_s, uint64_t& gpu_s) {
                    const auto* hv = *reinterpret_cast<const uint64_t* const*>(h);
                    reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(hv[9]))(h, &cpu_s);
                    reinterpret_cast<FnHeapStart>(static_cast<uintptr_t>(hv[10]))(h, &gpu_s);
                };
                uint64_t srv_cpu = 0, srv_gpu = 0, samp_cpu = 0, samp_gpu = 0, rtv_cpu = 0, rtv_gpu = 0, dsv_cpu = 0, dsv_gpu = 0;
                get_heap_starts(srv_heap, srv_cpu, srv_gpu);
                get_heap_starts(samp_heap, samp_cpu, samp_gpu);
                get_heap_starts(rtv_heap, rtv_cpu, rtv_gpu);
                get_heap_starts(dsv_heap, dsv_cpu, dsv_gpu);

                struct {
                    void* rs;
                    struct { const void* code; size_t len; } vs, ps, ds, hs, gs;
                } gfx_desc{
                    root_sig,
                    {vs14_dxil.container_bytes.data(), vs14_dxil.container_bytes.size()},
                    {ps14_dxil.container_bytes.data(), ps14_dxil.container_bytes.size()},
                    {}, {}, {}
                };
                void* gfx_pso = nullptr;
                assert(reinterpret_cast<FnCreateGfxPso>(static_cast<uintptr_t>(dev_vtbl[10]))(dev, &gfx_desc, nullptr, &gfx_pso) == 0);

                // Resources: VB, IB, Texture2D SRV #0 (magenta), Texture2D SRV #1 (lime), Custom RTV (256x256 BGRA8), Custom DSV (256x256 D32F)
                struct {
                    uint32_t dimension; uint64_t alignment; uint64_t width; uint32_t height;
                    uint16_t depth; uint16_t mips; uint32_t format;
                } vb_desc{1U, 0ULL, 512ULL, 1U, 1U, 1U, 0U},
                  ib_desc{1U, 0ULL, 256ULL, 1U, 1U, 1U, 0U},
                  tex_desc{3U, 0ULL, 4ULL, 4U, 1U, 1U, static_cast<uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM)},
                  rtv_desc{3U, 0ULL, 256ULL, 256U, 1U, 1U, static_cast<uint32_t>(DXGI_FORMAT_B8G8R8A8_UNORM)},
                  dsv_desc{3U, 0ULL, 256ULL, 256U, 1U, 1U, static_cast<uint32_t>(DXGI_FORMAT_D32_FLOAT)};

                void *vb_res = nullptr, *ib_res = nullptr, *tex0_res = nullptr, *tex1_res = nullptr, *rtv_res = nullptr, *dsv_res = nullptr;
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &vb_desc, 0U, nullptr, nullptr, &vb_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &ib_desc, 0U, nullptr, nullptr, &ib_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &tex_desc, 0U, nullptr, nullptr, &tex0_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &tex_desc, 0U, nullptr, nullptr, &tex1_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &rtv_desc, 0U, nullptr, nullptr, &rtv_res) == 0);
                assert(reinterpret_cast<FnCreateRes>(static_cast<uintptr_t>(dev_vtbl[27]))(dev, nullptr, 0U, &dsv_desc, 0U, nullptr, nullptr, &dsv_res) == 0);

                auto write_res = [&](void* res, const void* src, size_t len) -> uint64_t {
                    const auto* rv = *reinterpret_cast<const uint64_t* const*>(res);
                    void* ptr = nullptr;
                    assert(reinterpret_cast<FnResMap>(static_cast<uintptr_t>(rv[8]))(res, 0U, nullptr, &ptr) == 0);
                    if (src && len > 0) std::memcpy(ptr, src, len);
                    reinterpret_cast<FnResUnmap>(static_cast<uintptr_t>(rv[9]))(res, 0U, nullptr);
                    return reinterpret_cast<FnResVa>(static_cast<uintptr_t>(rv[11]))(res);
                };

                struct TexVertex { float pos[4]; float uv[2]; };
                // 3 quads (4 verts each = 12 verts):
                // Quad 0: center [-0.5, 0.5] x [-0.5, 0.5] at z=0.2 (passes depth 0.5)
                // Quad 1: full screen [-1.0, 1.0] x [-1.0, 1.0] at z=0.8 (rejected by depth 0.5 & 0.2)
                // Quad 2: top-left corner [-0.95, -0.60] x [-0.95, -0.60] at z=0.35 (passes depth 0.5)
                const TexVertex verts[12] = {
                    // Quad 0 (indices 0..3)
                    {{-0.5f, -0.5f, 0.20f, 1.0f}, {0.1f, 0.1f}},
                    {{ 0.5f, -0.5f, 0.20f, 1.0f}, {0.9f, 0.1f}},
                    {{ 0.5f,  0.5f, 0.20f, 1.0f}, {0.9f, 0.9f}},
                    {{-0.5f,  0.5f, 0.20f, 1.0f}, {0.1f, 0.9f}},
                    // Quad 1 (indices 4..7)
                    {{-1.0f, -1.0f, 0.80f, 1.0f}, {0.1f, 0.1f}},
                    {{ 1.0f, -1.0f, 0.80f, 1.0f}, {0.9f, 0.1f}},
                    {{ 1.0f,  1.0f, 0.80f, 1.0f}, {0.9f, 0.9f}},
                    {{-1.0f,  1.0f, 0.80f, 1.0f}, {0.1f, 0.9f}},
                    // Quad 2 (indices 8..11) -> top-left around pixel (25, 25)
                    {{-0.95f, -0.95f, 0.35f, 1.0f}, {0.1f, 0.1f}},
                    {{-0.60f, -0.95f, 0.35f, 1.0f}, {0.9f, 0.1f}},
                    {{-0.60f, -0.60f, 0.35f, 1.0f}, {0.9f, 0.9f}},
                    {{-0.95f, -0.60f, 0.35f, 1.0f}, {0.1f, 0.9f}},
                };
                const uint16_t indices[18] = {
                    0U, 1U, 2U, 0U, 2U, 3U,
                    4U, 5U, 6U, 4U, 6U, 7U,
                    8U, 9U, 10U, 8U, 10U, 11U
                };

                uint8_t tex0_pixels[4 * 4 * 4]{};
                uint8_t tex1_pixels[4 * 4 * 4]{};
                for (size_t i = 0; i < 16; ++i) {
                    tex0_pixels[i * 4 + 0] = 220U; tex0_pixels[i * 4 + 1] = 40U;
                    tex0_pixels[i * 4 + 2] = 180U; tex0_pixels[i * 4 + 3] = 255U;
                    tex1_pixels[i * 4 + 0] = 32U;  tex1_pixels[i * 4 + 1] = 240U;
                    tex1_pixels[i * 4 + 2] = 64U;  tex1_pixels[i * 4 + 3] = 255U;
                }

                const uint64_t vb_va   = write_res(vb_res, verts, sizeof(verts));
                const uint64_t ib_va   = write_res(ib_res, indices, sizeof(indices));
                (void)write_res(tex0_res, tex0_pixels, sizeof(tex0_pixels));
                (void)write_res(tex1_res, tex1_pixels, sizeof(tex1_pixels));
                const uint64_t rtv_va  = write_res(rtv_res, nullptr, 0U);
                const uint64_t dsv_va  = write_res(dsv_res, nullptr, 0U);

                struct { uint32_t fmt, view_dim; } srv_d{static_cast<uint32_t>(DXGI_FORMAT_R8G8B8A8_UNORM), 4U /* TEXTURE2D */};
                reinterpret_cast<FnCreateSrv>(static_cast<uintptr_t>(dev_vtbl[18]))(dev, tex0_res, &srv_d, srv_cpu + 0ULL * inc_sz);
                reinterpret_cast<FnCreateSrv>(static_cast<uintptr_t>(dev_vtbl[18]))(dev, tex1_res, &srv_d, srv_cpu + 1ULL * inc_sz);

                D3D12_SAMPLER_DESC samp_d{};
                samp_d.Filter   = 1U; // LINEAR
                samp_d.AddressU = 3U; // CLAMP
                samp_d.AddressV = 3U;
                samp_d.AddressW = 3U;
                samp_d.MaxLOD   = 1.0f;
                reinterpret_cast<FnCreateSampler>(static_cast<uintptr_t>(dev_vtbl[22]))(dev, &samp_d, samp_cpu);

                D3D12_RENDER_TARGET_VIEW_DESC rtv_d{};
                rtv_d.Format        = DXGI_FORMAT_B8G8R8A8_UNORM;
                rtv_d.ViewDimension = 4U; // TEXTURE2D
                reinterpret_cast<FnCreateRtv>(static_cast<uintptr_t>(dev_vtbl[20]))(dev, rtv_res, &rtv_d, rtv_cpu);

                D3D12_DEPTH_STENCIL_VIEW_DESC dsv_d{};
                dsv_d.Format        = DXGI_FORMAT_D32_FLOAT;
                dsv_d.ViewDimension = 3U; // TEXTURE2D
                reinterpret_cast<FnCreateDsv>(static_cast<uintptr_t>(dev_vtbl[21]))(dev, dsv_res, &dsv_d, dsv_cpu);

                void* cmd_list = nullptr;
                assert(reinterpret_cast<FnCreateCmdList>(static_cast<uintptr_t>(dev_vtbl[12]))(
                    dev, 0U, 0U, alloc, gfx_pso, nullptr, &cmd_list) == 0);
                const auto* cl_vtbl = *reinterpret_cast<const uint64_t* const*>(cmd_list);

                using FnClClose         = int32_t (__attribute__((ms_abi)) *)(void*);
                using FnClSetPso        = void (__attribute__((ms_abi)) *)(void*, void*);
                using FnClSetHeaps      = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
                using FnClSetGfxRootSig = void (__attribute__((ms_abi)) *)(void*, void*);
                using FnClSetGfxTable   = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint64_t);
                using FnClSetIb         = void (__attribute__((ms_abi)) *)(void*, const void*);
                using FnClSetVb         = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, const void*);
                using FnClOmSetRt       = void (__attribute__((ms_abi)) *)(void*, uint32_t, const uint64_t*, uint32_t, const uint64_t*);
                using FnClClearDsv      = void (__attribute__((ms_abi)) *)(void*, uint64_t, uint32_t, float, uint8_t, uint32_t, const void*);
                using FnClClearRtv      = void (__attribute__((ms_abi)) *)(void*, uint64_t, const float*, uint32_t, const void*);
                using FnClDrawIdx       = void (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t, uint32_t, int32_t, uint32_t);

                struct { uint64_t va; uint32_t sz, stride; } vb_view{vb_va, sizeof(verts), sizeof(TexVertex)};
                struct { uint64_t va; uint32_t sz, fmt; } ib_view{ib_va, sizeof(indices), 57U};

                void* heaps[2] = {srv_heap, samp_heap};
                const float clear_bg[4] = {20.0f / 255.0f, 50.0f / 255.0f, 200.0f / 255.0f, 1.0f};

                reinterpret_cast<FnClSetPso>(static_cast<uintptr_t>(cl_vtbl[25]))(cmd_list, gfx_pso);
                reinterpret_cast<FnClSetHeaps>(static_cast<uintptr_t>(cl_vtbl[28]))(cmd_list, 2U, heaps);
                reinterpret_cast<FnClSetGfxRootSig>(static_cast<uintptr_t>(cl_vtbl[30]))(cmd_list, root_sig);
                reinterpret_cast<FnClOmSetRt>(static_cast<uintptr_t>(cl_vtbl[46]))(cmd_list, 1U, &rtv_cpu, 1U, &dsv_cpu);
                reinterpret_cast<FnClClearRtv>(static_cast<uintptr_t>(cl_vtbl[48]))(cmd_list, rtv_cpu, clear_bg, 0U, nullptr);
                reinterpret_cast<FnClClearDsv>(static_cast<uintptr_t>(cl_vtbl[47]))(cmd_list, dsv_cpu, 1U, 0.5f, 0U, 0U, nullptr);
                reinterpret_cast<FnClSetVb>(static_cast<uintptr_t>(cl_vtbl[44]))(cmd_list, 0U, 1U, &vb_view);
                reinterpret_cast<FnClSetIb>(static_cast<uintptr_t>(cl_vtbl[43]))(cmd_list, &ib_view);

                // Bind SRV #0 (magenta) & Sampler #0, draw Quad 0 at z=0.2 (passes depth <= 0.5)
                reinterpret_cast<FnClSetGfxTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 0U, srv_gpu + 0ULL * inc_sz);
                reinterpret_cast<FnClSetGfxTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 1U, samp_gpu);
                reinterpret_cast<FnClDrawIdx>(static_cast<uintptr_t>(cl_vtbl[13]))(cmd_list, 6U, 1U, 0U, 0, 0U);

                // Bind SRV #1 (lime), draw Quad 1 at z=0.8 (must be rejected everywhere: 0.8 > 0.5 and 0.8 > 0.2)
                reinterpret_cast<FnClSetGfxTable>(static_cast<uintptr_t>(cl_vtbl[32]))(cmd_list, 0U, srv_gpu + 1ULL * inc_sz);
                reinterpret_cast<FnClDrawIdx>(static_cast<uintptr_t>(cl_vtbl[13]))(cmd_list, 6U, 1U, 6U, 0, 0U);

                // Draw Quad 2 with SRV #1 (lime) at z=0.35 in top-left corner (passes depth <= 0.5)
                reinterpret_cast<FnClDrawIdx>(static_cast<uintptr_t>(cl_vtbl[13]))(cmd_list, 6U, 1U, 12U, 0, 0U);
                assert(reinterpret_cast<FnClClose>(static_cast<uintptr_t>(cl_vtbl[9]))(cmd_list) == 0);

                const auto* q_vtbl = *reinterpret_cast<const uint64_t* const*>(queue);
                using FnExecCmdLists = void (__attribute__((ms_abi)) *)(void*, uint32_t, void* const*);
                reinterpret_cast<FnExecCmdLists>(static_cast<uintptr_t>(q_vtbl[10]))(queue, 1U, &cmd_list);

                void* swap_chain = scarlett::cpu::CreateGuestSwapChain(&ctx14, 3U);
                assert(swap_chain != nullptr);
                const auto* sc_vtbl = *reinterpret_cast<const uint64_t* const*>(swap_chain);
                using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);
                assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(sc_vtbl[8]))(swap_chain, 1U, 0U) == 0);

                assert(ctx14.GetValidatedGraphicsDraws() == 3ULL);
                assert(ctx14.GetBoundRtvVa() == rtv_va);
                assert(ctx14.GetBoundDsvVa() == dsv_va);
                assert(ctx14.GetClearRtvCount() == 1ULL);
                assert(ctx14.GetClearDsvCount() == 1ULL);
                assert(ctx14.GetPresentCount() == 1ULL);

                uint8_t center_px[4]{}, corner_tl[4]{}, corner_br[4]{};
                const bool vulkan_active = (enable_vulkan_offscreen && display14.Device() != VK_NULL_HANDLE);
                if (vulkan_active) {
                    assert(display14.GetRegisteredTextureCount() >= 4U); // 2 SRVs + RTV + DSV
                    assert(display14.GetRegisteredSamplerCount() >= 1U);
                    assert(display14.GetSubmittedDrawCount() == 3ULL);
                    assert(display14.GetPresentSubmittedCount() == 1ULL);

                    assert(display14.ReadbackRenderTargetPixel(rtv_va, 128U, 128U, center_px));
                    assert(display14.ReadbackRenderTargetPixel(rtv_va, 25U, 25U, corner_tl));
                    assert(display14.ReadbackRenderTargetPixel(rtv_va, 240U, 240U, corner_br));

                    // Center = SRV #0 magenta (220, 40, 180, 255), NOT occluded by z=0.8 Quad 1
                    assert(center_px[0] >= 200U && center_px[1] <= 60U && center_px[2] >= 160U && center_px[3] == 255U);
                    // Top-left = SRV #1 lime (32, 240, 64, 255)
                    assert(corner_tl[0] <= 50U && corner_tl[1] >= 220U && corner_tl[2] <= 80U && corner_tl[3] == 255U);
                    // Bottom-right = ClearRenderTargetView background (20, 50, 200, 255)
                    assert(corner_br[0] <= 35U && corner_br[1] >= 35U && corner_br[1] <= 65U && corner_br[2] >= 180U && corner_br[3] == 255U);
                } else {
                    assert(display14.Device() == VK_NULL_HANDLE);
                }

                std::fprintf(stdout,
                             "[TEST] Stage 14 %s Texture/RTV/DSV (Draws=%llu, ClearRTV=%llu, ClearDSV=%llu, Center=(%u,%u,%u,%u), TL=(%u,%u,%u,%u), BR=(%u,%u,%u,%u)) Verified.\n",
                             vulkan_active ? "Vulkan-Active" : "Headless",
                             static_cast<unsigned long long>(ctx14.GetValidatedGraphicsDraws()),
                             static_cast<unsigned long long>(ctx14.GetClearRtvCount()),
                             static_cast<unsigned long long>(ctx14.GetClearDsvCount()),
                             center_px[0], center_px[1], center_px[2], center_px[3],
                             corner_tl[0], corner_tl[1], corner_tl[2], corner_tl[3],
                             corner_br[0], corner_br[1], corner_br[2], corner_br[3]);
            };

            run_stage14_pipeline(true);
            run_stage14_pipeline(false);
        } else {
            std::fprintf(stdout, "[TEST] Stage 14 skipped DXIL tests (libdxcompiler unavailable).\n");
        }
        std::fprintf(stdout, "\n");
    }

    // ---------------------------------------------------------
    // 15. Multi-Frame Live Runtime Loop: Package G:/D: File I/O + DirectStorage-X + GameInput + XAudio2 Ring + 3x Present
    // ---------------------------------------------------------
    {
        const std::filesystem::path pkg15_root = std::filesystem::temp_directory_path() / ("scarlett_stage15_pkg_" + std::to_string(getpid()));
        const std::filesystem::path pkg15_content = pkg15_root / "Content";
        std::filesystem::remove_all(pkg15_root);
        std::filesystem::create_directories(pkg15_root / "assets");
        std::filesystem::create_directories(pkg15_content);

        // Write MicrosoftGame.config + dummy XVC container + asset blobs on G:\ and D:\.
        {
            std::FILE* f_cfg = std::fopen((pkg15_root / "MicrosoftGame.config").c_str(), "wb");
            assert(f_cfg != nullptr);
            const char cfg_xml[] = "<Game><ExecutableList><Executable Name=\"title.xvc\"/></ExecutableList></Game>\n";
            std::fwrite(cfg_xml, 1, sizeof(cfg_xml) - 1, f_cfg);
            std::fclose(f_cfg);

            // Minimal valid PE32+ inside an XVC ("msft-xvd") header at 0x1000
            std::vector<uint8_t> xvc_buf(0x1400U, 0U);
            std::memcpy(xvc_buf.data() + 0x200U, "msft-xvd", 8U);
            uint16_t mz = 0x5A4DU; uint32_t lfanew = 0x80U;
            std::memcpy(xvc_buf.data() + 0x1000U, &mz, 2U);
            std::memcpy(xvc_buf.data() + 0x103CU, &lfanew, 4U);
            std::memcpy(xvc_buf.data() + 0x1080U, "PE\0\0", 4U);
            uint16_t mach = 0x8664U, magic = 0x020BU;
            std::memcpy(xvc_buf.data() + 0x1084U, &mach, 2U);
            std::memcpy(xvc_buf.data() + 0x1098U, &magic, 2U);
            std::FILE* f_xvc = std::fopen((pkg15_root / "title.xvc").c_str(), "wb");
            assert(f_xvc != nullptr);
            std::fwrite(xvc_buf.data(), 1, xvc_buf.size(), f_xvc);
            std::fclose(f_xvc);

            const char asset_msg[] = "SCARLETT_STAGE15_STREAM_ASSET_PAYLOAD_0123456789ABCDEF";
            std::FILE* f_a = std::fopen((pkg15_root / "assets" / "level0.bin").c_str(), "wb");
            assert(f_a != nullptr);
            std::fwrite(asset_msg, 1, sizeof(asset_msg) - 1U, f_a);
            std::fclose(f_a);

            const char data_msg[] = "D_DRIVE_LOCALIZED_TEXTURES_OK";
            std::FILE* f_d = std::fopen((pkg15_content / "loc.dat").c_str(), "wb");
            assert(f_d != nullptr);
            std::fwrite(data_msg, 1, sizeof(data_msg) - 1U, f_d);
            std::fclose(f_d);
        }

        scarlett::loader::ResolvedPackageTarget pkg_target{};
        assert(scarlett::loader::PeXvcLoader::ResolvePackageTarget(pkg15_root, pkg_target));
        assert(pkg_target.is_directory_package);
        assert(pkg_target.package_root == std::filesystem::absolute(pkg15_root));
        assert(pkg_target.content_root == std::filesystem::absolute(pkg15_content));
        assert(pkg_target.executable_path == std::filesystem::absolute(pkg15_root / "title.xvc"));

        scarlett::xstorage::VirtualVolumeRouter::Initialize(
            pkg_target.package_root,
            pkg_target.content_root,
            pkg_target.title_storage_root,
            pkg_target.scratch_root);

        // Verify Win32/KernelX FindFirstFileW / FindNextFileW / FindClose, CreateFileW, GetFileSizeEx, SetFilePointerEx, ReadFile on G:\ and D:\.
        WIN32_FIND_DATAW find_data{};
        HANDLE hfind = scarlett::xstorage::VirtualVolumeRouter::HLE_FindFirstFileW(u"G:\\assets\\*.bin", &find_data);
        assert(hfind != INVALID_HANDLE_VALUE);
        assert(scarlett::utf::ToUtf8(find_data.cFileName) == "level0.bin");
        assert(!scarlett::xstorage::VirtualVolumeRouter::HLE_FindNextFileW(hfind, &find_data));
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_FindClose(hfind));

        HANDLE hf_g = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"G:\\assets\\level0.bin", GENERIC_READ, 0U, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(hf_g != INVALID_HANDLE_VALUE);
        LARGE_INTEGER g_sz{};
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileSizeEx(hf_g, &g_sz));
        assert(g_sz.QuadPart == 54);
        LARGE_INTEGER seek_off{}, new_pos{};
        seek_off.QuadPart = 9;
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_SetFilePointerEx(hf_g, seek_off, &new_pos, FILE_BEGIN));
        assert(new_pos.QuadPart == 9);
        char read_sub[8]{};
        DWORD bytes_read = 0U;
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_ReadFile(hf_g, read_sub, 7U, &bytes_read, nullptr) && bytes_read == 7U);
        assert(std::memcmp(read_sub, "STAGE15", 7U) == 0);
        assert(scarlett::kernelx::HLE_CloseHandle(hf_g));

        HANDLE hf_d = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"D:\\loc.dat", GENERIC_READ, 0U, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(hf_d != INVALID_HANDLE_VALUE);
        char d_buf[32]{};
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_ReadFile(hf_d, d_buf, 29U, &bytes_read, nullptr) && bytes_read == 29U);
        assert(std::memcmp(d_buf, "D_DRIVE_LOCALIZED_TEXTURES_OK", 29U) == 0);
        assert(scarlett::kernelx::HLE_CloseHandle(hf_d));

        // DirectStorage-X streaming from G:\assets\level0.bin into VMEM
        uint8_t* stream_dst = reinterpret_cast<uint8_t*>(arena_base + 0x03E00000ULL);
        assert(mprotect(stream_dst, 0x10000U, PROT_READ | PROT_WRITE) == 0);
        std::memset(stream_dst, 0, 0x1000U);

        HANDLE hf_ds = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"G:\\assets\\level0.bin", GENERIC_READ, 0U, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(hf_ds != INVALID_HANDLE_VALUE);

        scarlett::xstorage::XboxDirectStorageQueue ds_q15(64U);
        scarlett::gx12::Gx12Context ctx15;
        assert(SUCCEEDED(ctx15.Initialize(arena_base, &dev_params)));
        detail::LinuxD3D12FenceStub ds_fence15(0ULL);

        scarlett::xstorage::DStorageRequestXbox ds_req15{};
        ds_req15.file_handle       = hf_ds;
        ds_req15.file_offset       = 0ULL;
        ds_req15.uncompressed_size = 54U;
        ds_req15.destination_va    = stream_dst;
        ds_q15.EnqueueRequest(&ds_req15);
        ds_q15.EnqueueSignal(&ds_fence15, 100ULL);
        ds_q15.Submit();
        ds_q15.WaitForIdle();
        assert(ds_fence15.GetCompletedValue() == 100ULL);
        assert(std::memcmp(stream_dst, "SCARLETT_STAGE15_STREAM_ASSET_PAYLOAD_0123456789ABCDEF", 54U) == 0);
        assert(scarlett::kernelx::HLE_CloseHandle(hf_ds));

        // GameInput setup (headless-safe + synthetic fallback state + SetRumbleState verification)
        void* gi_raw = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_GameInputCreate(&gi_raw)) && gi_raw != nullptr);
        auto* gi = static_cast<scarlett::xgr::IGameInput*>(gi_raw);
        if (!scarlett::xgr::HLE_GameInputHasPhysicalGamepad()) {
            scarlett::xgr::GameInputGamepadState sim{};
            sim.buttons = scarlett::xgr::GameInputGamepadA | scarlett::xgr::GameInputGamepadDPadRight;
            sim.left_thumbstick_x = 0.75f;
            sim.right_trigger     = 0.50f;
            scarlett::xgr::HLE_GameInputSetSyntheticState(&sim);
        }

        // XAudio2 setup with real IXAudio2VoiceCallback tracking OnBufferStart / OnBufferEnd / OnStreamEnd
        struct AudioCbTracker final : public scarlett::xgr::IXAudio2VoiceCallback {
            std::atomic<uint32_t> started{0U};
            std::atomic<uint32_t> ended{0U};
            std::atomic<uint32_t> stream_ended{0U};
            void SCARLETT_MS_ABI OnVoiceProcessingPassStart(UINT32) override {}
            void SCARLETT_MS_ABI OnVoiceProcessingPassEnd() override {}
            void SCARLETT_MS_ABI OnStreamEnd() override { stream_ended.fetch_add(1U, std::memory_order_relaxed); }
            void SCARLETT_MS_ABI OnBufferStart(void*) override { started.fetch_add(1U, std::memory_order_relaxed); }
            void SCARLETT_MS_ABI OnBufferEnd(void*) override { ended.fetch_add(1U, std::memory_order_relaxed); }
            void SCARLETT_MS_ABI OnLoopEnd(void*) override {}
            void SCARLETT_MS_ABI OnVoiceError(void*, HRESULT) override {}
        } audio_cb;

        scarlett::xgr::IXAudio2* xa2 = nullptr;
        scarlett::xgr::IXAudio2MasteringVoice* master_v = nullptr;
        scarlett::xgr::IXAudio2SourceVoice* src_v = nullptr;
        assert(SUCCEEDED(scarlett::xgr::HLE_XAudio2Create(&xa2, 0U, 0U)) && xa2 != nullptr);
        assert(SUCCEEDED(xa2->CreateMasteringVoice(&master_v, 2U, 48000U, 0U, nullptr, nullptr, 0U)));

        WAVEFORMATEX pcm_fmt{};
        pcm_fmt.wFormatTag      = WAVE_FORMAT_PCM;
        pcm_fmt.nChannels       = 2U;
        pcm_fmt.nSamplesPerSec  = 48000U;
        pcm_fmt.wBitsPerSample  = 16U;
        pcm_fmt.nBlockAlign     = 4U;
        pcm_fmt.nAvgBytesPerSec = 48000U * 4U;
        assert(SUCCEEDED(xa2->CreateSourceVoice(&src_v, &pcm_fmt, 0U, 2.0f, &audio_cb, nullptr, nullptr)));
        assert(SUCCEEDED(src_v->Start(0U, 0U)));

        // Submit 3 PCM chunks (~16 ms = 768 frames = 3072 bytes each -> 1 frame per audio pump step)
        std::vector<uint8_t> pcm_chunk(768U * 4U, 0x2AU);
        for (uint32_t f = 0; f < 3U; ++f) {
            scarlett::xgr::XAUDIO2_BUFFER xbuf{};
            xbuf.Flags      = (f == 2U) ? 0x0040U : 0U; // End-of-stream on final buffer
            xbuf.AudioBytes = static_cast<UINT32>(pcm_chunk.size());
            xbuf.pAudioData = pcm_chunk.data();
            xbuf.pContext   = reinterpret_cast<void*>(static_cast<uintptr_t>(f + 1U));
            assert(SUCCEEDED(src_v->SubmitSourceBuffer(&xbuf, nullptr)));
        }

        // Display + Guest swapchain for 3 consecutive Presented frames
        scarlett::gx12::ScarlettDisplayEngine display15;
        assert(SUCCEEDED(display15.InitializeOffscreenVulkan(128U, 128U)));
        ctx15.AttachDisplayEngine(&display15);

        scarlett::cpu::GuestThreadContext thread15(arena_base + 0x03C00000ULL, &ctx15);
        assert(thread15.InitializeThreadEnvironment());
        void* sc15 = scarlett::cpu::CreateGuestSwapChain(&ctx15, 3U);
        assert(sc15 != nullptr);
        const auto* sc15_vtbl = *reinterpret_cast<const uint64_t* const*>(sc15);
        using FnSwapPresent = int32_t (__attribute__((ms_abi)) *)(void*, uint32_t, uint32_t);

        uint64_t prev_seq = 0ULL;
        for (uint32_t frame = 0; frame < 3U; ++frame) {
            scarlett::xgr::IGameInputReading* reading = nullptr;
            assert(SUCCEEDED(gi->vtbl->GetCurrentReading(gi, scarlett::xgr::GameInputKindGamepad, nullptr, &reading)));
            assert(reading != nullptr);
            const uint64_t seq = reading->vtbl->GetSequenceNumber(reading, scarlett::xgr::GameInputKindGamepad);
            assert(seq > prev_seq);
            prev_seq = seq;

            scarlett::xgr::GameInputGamepadState gstate{};
            assert(reading->vtbl->GetGamepadState(reading, &gstate));
            if (!scarlett::xgr::HLE_GameInputHasPhysicalGamepad()) {
                assert((gstate.buttons & scarlett::xgr::GameInputGamepadA) != 0U);
            }

            scarlett::xgr::IGameInputDevice* gdev = nullptr;
            reading->vtbl->GetDevice(reading, &gdev);
            assert(gdev != nullptr);
            const scarlett::xgr::GameInputRumbleParams rumble{0.3f * static_cast<float>(frame + 1U), 0.25f, 0.1f, 0.2f};
            gdev->vtbl->SetRumbleState(gdev, &rumble);
            gdev->vtbl->Release(gdev);
            reading->vtbl->Release(reading);

            // Drain 16ms audio frame deterministically & Present frame
            (void)scarlett::xgr::HLE_XAudio2PumpAudio(xa2, 16U);
            assert(reinterpret_cast<FnSwapPresent>(static_cast<uintptr_t>(sc15_vtbl[8]))(sc15, 1U, 0U) == 0);
        }

        // Verify all 3 audio chunks drained (with final OnBufferEnd + OnStreamEnd)
        scarlett::xgr::XAUDIO2_VOICE_STATE vstate{};
        src_v->GetState(&vstate);
        assert(vstate.BuffersQueued == 0U);
        assert(vstate.SamplesPlayed == 768ULL * 3ULL);
        assert(audio_cb.started.load() == 3U);
        assert(audio_cb.ended.load() == 3U);
        assert(audio_cb.stream_ended.load() == 1U);
        assert(scarlett::xgr::HLE_XAudio2GetRingBufferedBytes(src_v) == pcm_chunk.size() * 3U);

        uint64_t rumble_calls = 0ULL;
        const auto last_rumble = scarlett::xgr::HLE_GameInputGetLastRumbleState(&rumble_calls);
        assert(rumble_calls >= 3ULL);
        assert(last_rumble.low_frequency >= 0.89f && last_rumble.low_frequency <= 0.91f);
        assert(ctx15.GetPresentCount() == 3ULL);

        scarlett::xgr::HLE_GameInputSetSyntheticState(nullptr);
        src_v->DestroyVoice();
        master_v->DestroyVoice();
        xa2->Release();
        gi->vtbl->Release(gi);
        ctx15.AttachDisplayEngine(nullptr);
        std::filesystem::remove_all(pkg15_root);

        std::fprintf(stdout,
                     "[TEST] Stage 15 Multi-Frame Loop (Presents=%llu, AudioSamples=%llu, OnBufferEnd=%u, RumbleCalls=%llu) Verified.\n\n",
                     static_cast<unsigned long long>(ctx15.GetPresentCount()),
                     static_cast<unsigned long long>(vstate.SamplesPlayed),
                     audio_cb.ended.load(),
                     static_cast<unsigned long long>(rumble_calls));
    }

    // ---------------------------------------------------------
    // 16. Dynamic Module Loading, Missing-Import Stubs, VEH & RaiseException Handling
    // ---------------------------------------------------------
    {
        const std::filesystem::path pkg16_root = std::filesystem::temp_directory_path() / ("scarlett_stage16_mod_" + std::to_string(getpid()));
        std::filesystem::remove_all(pkg16_root);
        std::filesystem::create_directories(pkg16_root);
        scarlett::xstorage::VirtualVolumeRouter::Initialize(pkg16_root);

        // Synthesize a guest PE32+ DLL (`helper16.dll`) exporting HelperAdd42(int x) -> x + 42
        auto build_helper_dll = []() -> std::vector<uint8_t> {
            constexpr uint32_t kHdr = 0x200U, kText = 0x1000U, kRdata = 0x2000U, kSec = 0x200U;
            std::vector<uint8_t> img(kHdr + kSec * 2U, 0U);
            auto w16 = [&](size_t off, uint16_t v) { std::memcpy(img.data() + off, &v, 2U); };
            auto w32 = [&](size_t off, uint32_t v) { std::memcpy(img.data() + off, &v, 4U); };
            auto w64 = [&](size_t off, uint64_t v) { std::memcpy(img.data() + off, &v, 8U); };

            w16(0x00, 0x5A4DU); w32(0x3C, 0x80U);
            w32(0x80, 0x00004550U); w16(0x84, 0x8664U); w16(0x86, 2U);
            w16(0x94, 0x00F0U); w16(0x96, 0x2022U); // IMAGE_FILE_DLL | EXECUTABLE_IMAGE
            constexpr size_t kOpt = 0x98U;
            w16(kOpt + 0x00, 0x020BU);
            w32(kOpt + 0x10, kText + 0x10U); // EntryPoint
            w64(kOpt + 0x18, 0x0000000180000000ULL);
            w32(kOpt + 0x20, 0x1000U); w32(kOpt + 0x24, 0x200U);
            w32(kOpt + 0x38, 0x3000U); w32(kOpt + 0x3C, kHdr);
            w32(kOpt + 0x5C, 16U);
            w32(kOpt + 0x70, kRdata);  w32(kOpt + 0x74, 0x80U); // Export Directory

            constexpr size_t kSec0 = 0x188U, kSec1 = 0x1B0U;
            std::memcpy(img.data() + kSec0, ".text", 5U);
            w32(kSec0 + 0x08, kSec); w32(kSec0 + 0x0C, kText);
            w32(kSec0 + 0x10, kSec); w32(kSec0 + 0x14, kHdr); w32(kSec0 + 0x24, 0x60000020U);
            std::memcpy(img.data() + kSec1, ".rdata", 6U);
            w32(kSec1 + 0x08, kSec); w32(kSec1 + 0x0C, kRdata);
            w32(kSec1 + 0x10, kSec); w32(kSec1 + 0x14, kHdr + kSec); w32(kSec1 + 0x24, 0x40000040U);

            // .text+0x00: lea eax, [rcx + 42]; ret (HelperAdd42)
            const uint8_t fn_add42[4] = {0x8D, 0x41, 0x2A, 0xC3};
            std::memcpy(img.data() + kHdr, fn_add42, sizeof(fn_add42));
            // .text+0x10: xor eax, eax; ret (DllMain)
            const uint8_t fn_main[3]  = {0x31, 0xC0, 0xC3};
            std::memcpy(img.data() + kHdr + 0x10U, fn_main, sizeof(fn_main));

            // .rdata Export Directory at +0x00
            const size_t rd = kHdr + kSec;
            w32(rd + 0x10, 1U);                // Base ordinal
            w32(rd + 0x14, 1U);                // NumberOfFunctions
            w32(rd + 0x18, 1U);                // NumberOfNames
            w32(rd + 0x1C, kRdata + 0x30U);    // AddressOfFunctions
            w32(rd + 0x20, kRdata + 0x38U);    // AddressOfNames
            w32(rd + 0x24, kRdata + 0x40U);    // AddressOfNameOrdinals
            w32(rd + 0x30, kText);             // Function RVA -> HelperAdd42
            w32(rd + 0x38, kRdata + 0x50U);    // Name RVA
            w16(rd + 0x40, 0U);                // Ordinal index
            std::memcpy(img.data() + rd + 0x50U, "HelperAdd42", 12U);
            return img;
        };

        {
            const auto dll_bytes = build_helper_dll();
            std::FILE* f_dll = std::fopen((pkg16_root / "helper16.dll").c_str(), "wb");
            assert(f_dll != nullptr);
            std::fwrite(dll_bytes.data(), 1, dll_bytes.size(), f_dll);
            std::fclose(f_dll);
        }

        // Synthesize a guest PE32+ executable importing a missing symbol (`missing_sdk.dll!MissingSdkInit`)
        auto build_missing_import_exe = []() -> std::vector<uint8_t> {
            constexpr uint32_t kHdr = 0x200U, kText = 0x1000U, kRdata = 0x2000U, kSec = 0x200U;
            std::vector<uint8_t> img(kHdr + kSec * 2U, 0U);
            auto w16 = [&](size_t off, uint16_t v) { std::memcpy(img.data() + off, &v, 2U); };
            auto w32 = [&](size_t off, uint32_t v) { std::memcpy(img.data() + off, &v, 4U); };
            auto w64 = [&](size_t off, uint64_t v) { std::memcpy(img.data() + off, &v, 8U); };

            w16(0x00, 0x5A4DU); w32(0x3C, 0x80U);
            w32(0x80, 0x00004550U); w16(0x84, 0x8664U); w16(0x86, 2U); w16(0x94, 0x00F0U);
            constexpr size_t kOpt = 0x98U;
            w16(kOpt + 0x00, 0x020BU);
            w32(kOpt + 0x10, kText);
            w64(kOpt + 0x18, 0x0000000140000000ULL);
            w32(kOpt + 0x20, 0x1000U); w32(kOpt + 0x24, 0x200U);
            w32(kOpt + 0x38, 0x3000U); w32(kOpt + 0x3C, kHdr);
            w32(kOpt + 0x5C, 16U);
            w32(kOpt + 0x78, kRdata); w32(kOpt + 0x7C, 40U); // Import Directory

            constexpr size_t kSec0 = 0x188U, kSec1 = 0x1B0U;
            std::memcpy(img.data() + kSec0, ".text", 5U);
            w32(kSec0 + 0x08, kSec); w32(kSec0 + 0x0C, kText);
            w32(kSec0 + 0x10, kSec); w32(kSec0 + 0x14, kHdr); w32(kSec0 + 0x24, 0x60000020U);
            std::memcpy(img.data() + kSec1, ".rdata", 6U);
            w32(kSec1 + 0x08, kSec); w32(kSec1 + 0x0C, kRdata);
            w32(kSec1 + 0x10, kSec); w32(kSec1 + 0x14, kHdr + kSec); w32(kSec1 + 0x24, 0x40000040U);

            const size_t rd = kHdr + kSec;
            w32(rd + 0x00, kRdata + 0x40U); // ILT
            w32(rd + 0x0C, kRdata + 0x60U); // DLL Name
            w32(rd + 0x10, kRdata + 0x40U); // IAT
            w64(rd + 0x40, kRdata + 0x80U);
            std::memcpy(img.data() + rd + 0x60U, "missing_sdk.dll", 16U);
            w16(rd + 0x80, 0U);
            std::memcpy(img.data() + rd + 0x82U, "MissingSdkInit", 15U);

            // .text: sub rsp, 0x28; call qword [rip + disp32(iat=0x2040, next_ip=0x100A)]; add rsp, 0x28; ret
            const int32_t disp = static_cast<int32_t>((kRdata + 0x40U) - (kText + 10U));
            uint8_t stub_caller[15] = {
                0x48, 0x83, 0xEC, 0x28,
                0xFF, 0x15, 0, 0, 0, 0,
                0x48, 0x83, 0xC4, 0x28,
                0xC3
            };
            std::memcpy(&stub_caller[6], &disp, sizeof(disp));
            std::memcpy(img.data() + kHdr, stub_caller, sizeof(stub_caller));
            return img;
        };

        scarlett::gx12::Gx12Context ctx16;
        assert(SUCCEEDED(ctx16.Initialize(arena_base, &dev_params)));
        scarlett::cpu::GuestThreadContext thread16(arena_base + 0x04200000ULL, &ctx16);
        assert(thread16.InitializeThreadEnvironment());

        scarlett::loader::PeXvcLoader loader16;
        loader16.ClearDiagnostics();
        thread16.BindDefaultHleThunks(loader16);

        const auto missing_exe = build_missing_import_exe();
        const uint64_t exe16_base = arena_base + 0x04400000ULL;

        // 1. Strict mode must fail load and report the missing import
        loader16.SetAllowUnresolvedImports(false);
        scarlett::loader::LoadedImage strict_img{};
        assert(!loader16.LoadFromMemory(missing_exe, exe16_base, strict_img, "missing_imp.exe"));
        assert(strict_img.unresolved_imports.size() == 1U);
        assert(strict_img.unresolved_imports[0] == "missing_sdk.dll!MissingSdkInit");

        // 2. Safe fallback mode succeeds, binds stub thunk, and executes cleanly returning 0
        loader16.SetAllowUnresolvedImports(true);
        scarlett::loader::LoadedImage soft_img{};
        assert(loader16.LoadFromMemory(missing_exe, exe16_base, soft_img, "missing_imp.exe"));
        assert(soft_img.unresolved_count == 1U);
        assert(thread16.ExecuteEntryPoint(soft_img.entry_point_va, soft_img.mapped_base) == 0ULL);

        const auto diags = loader16.GetUnresolvedImportDiagnostics();
        assert(diags.size() == 1U);
        assert(diags[0].module_name == "missing_sdk.dll");
        assert(diags[0].symbol_name == "MissingSdkInit");
        assert(diags[0].call_count == 1ULL);

        // 3. Dynamic module resolution: GetModuleHandleW / LoadLibraryA / LoadLibraryW / GetProcAddress
        assert(scarlett::cpu::HleMsAbi_GetModuleHandleW(nullptr) == reinterpret_cast<HMODULE>(soft_img.mapped_base));
        HMODULE h_kernelx = scarlett::cpu::HleMsAbi_GetModuleHandleW(u"kernelx.dll");
        HMODULE h_k32     = scarlett::cpu::HleMsAbi_GetModuleHandleA("kernel32.dll");
        HMODULE h_xgr     = scarlett::cpu::HleMsAbi_LoadLibraryA("xgameruntime.dll");
        assert(h_kernelx != nullptr && h_k32 != nullptr && h_xgr != nullptr);

        using FnGetConsoleType = DWORD (SCARLETT_MS_ABI *)();
        auto* fn_console_type = reinterpret_cast<FnGetConsoleType>(
            scarlett::cpu::HleMsAbi_GetProcAddress(h_kernelx, "GetConsoleType"));
        assert(fn_console_type != nullptr && fn_console_type() == 4U);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_xgr, "XUserGetGamertag") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_k32, "RaiseException") != nullptr);

        HMODULE h_helper = scarlett::cpu::HleMsAbi_LoadLibraryW(u"G:\\helper16.dll");
        assert(h_helper != nullptr);
        using FnHelperAdd42 = uint32_t (SCARLETT_MS_ABI *)(uint32_t);
        auto* fn_add42 = reinterpret_cast<FnHelperAdd42>(
            scarlett::cpu::HleMsAbi_GetProcAddress(h_helper, "HelperAdd42"));
        assert(fn_add42 != nullptr && fn_add42(100U) == 142U);

        // 4. RaiseException(0x406D1388) + RtlAddVectoredExceptionHandler + SetUnhandledExceptionFilter
        const char* tname = "RenderWorker16";
        ULONG_PTR tname_args[4] = {0x1000ULL, reinterpret_cast<ULONG_PTR>(tname), 0x1001ULL, 0ULL};
        scarlett::cpu::HleMsAbi_RaiseException(EXCEPTION_MSVC_SET_THREAD_NAME, 0U, 4U, tname_args);
        assert(thread16.stats().thread_name_exceptions_handled == 1U);

        struct VehVerify {
            struct State {
                std::vector<int> order;
                DWORD last_code = 0U;
                ULONG_PTR last_param0 = 0ULL;
                int unhandled_calls = 0;
            };
            static State& S() {
                static State st;
                return st;
            }

            static LONG SCARLETT_MS_ABI FirstHandler(PEXCEPTION_POINTERS ep) {
                S().order.push_back(1);
                if (ep && ep->ExceptionRecord) {
                    S().last_code = ep->ExceptionRecord->ExceptionCode;
                    S().last_param0 = ep->ExceptionRecord->ExceptionInformation[0];
                }
                return EXCEPTION_CONTINUE_SEARCH;
            }
            static LONG SCARLETT_MS_ABI SecondHandler(PEXCEPTION_POINTERS ep) {
                S().order.push_back(2);
                (void)ep;
                return EXCEPTION_CONTINUE_EXECUTION;
            }
            static LONG SCARLETT_MS_ABI UnhandledFilter(PEXCEPTION_POINTERS ep) {
                ++S().unhandled_calls;
                if (ep && ep->ExceptionRecord) S().last_code = ep->ExceptionRecord->ExceptionCode;
                return EXCEPTION_EXECUTE_HANDLER;
            }
        };

        HANDLE veh2 = scarlett::cpu::HleMsAbi_RtlAddVectoredExceptionHandler(0U, &VehVerify::SecondHandler);
        HANDLE veh1 = scarlett::cpu::HleMsAbi_RtlAddVectoredExceptionHandler(1U, &VehVerify::FirstHandler);
        assert(veh1 != nullptr && veh2 != nullptr);

        const ULONG_PTR custom_arg = 0xCAFE1234ULL;
        scarlett::cpu::HleMsAbi_RaiseException(0xE0001234U, 0U, 1U, &custom_arg);
        assert(VehVerify::S().order.size() == 2U && VehVerify::S().order[0] == 1 && VehVerify::S().order[1] == 2);
        assert(VehVerify::S().last_code == 0xE0001234U && VehVerify::S().last_param0 == 0xCAFE1234ULL);

        assert(scarlett::cpu::HleMsAbi_RtlRemoveVectoredExceptionHandler(veh1) == 1U);
        assert(scarlett::cpu::HleMsAbi_RtlRemoveVectoredExceptionHandler(veh2) == 1U);
        const auto prev_filter = scarlett::cpu::HleMsAbi_SetUnhandledExceptionFilter(&VehVerify::UnhandledFilter);
        scarlett::cpu::HleMsAbi_RaiseException(0xE0005678U, 0U, 0U, nullptr);
        assert(VehVerify::S().unhandled_calls == 1 && VehVerify::S().last_code == 0xE0005678U);
        (void)scarlett::cpu::HleMsAbi_SetUnhandledExceptionFilter(prev_filter);

        loader16.ClearDiagnostics();
        std::filesystem::remove_all(pkg16_root);

        std::fprintf(stdout,
                     "[TEST] Stage 16 DynamicModules/VEH/RaiseException/MissingImports (HelperAdd42=%u, StubCalls=%llu, VEH=%u, ThreadNameSEH=%u) Verified.\n\n",
                     fn_add42(100U),
                     static_cast<unsigned long long>(diags[0].call_count),
                     thread16.stats().veh_dispatch_calls,
                     thread16.stats().thread_name_exceptions_handled);
    }

    // ---------------------------------------------------------
    // 17. MSVC UCRT, VCRUNTIME140, Win32 Startup/Sync & SIGSEGV Fault Reporter
    // ---------------------------------------------------------
    {
        // 1. Dynamic resolution across api-ms-win-crt-*, vcruntime140.dll, xmem.dll
        HMODULE h_crt_rt  = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-crt-runtime-l1-1-0.dll");
        HMODULE h_crt_hp  = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-crt-heap-l1-1-0.dll");
        HMODULE h_crt_io  = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-crt-stdio-l1-1-0.dll");
        HMODULE h_vcr140  = scarlett::cpu::HleMsAbi_LoadLibraryA("VCRUNTIME140.dll");
        HMODULE h_xmem    = scarlett::cpu::HleMsAbi_LoadLibraryA("xmem.dll");
        assert(h_crt_rt && h_crt_hp && h_crt_io && h_vcr140 && h_xmem);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_crt_rt, "_initterm") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_crt_hp, "malloc") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_crt_io, "__stdio_common_vsprintf") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_vcr140, "memcpy") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_xmem, "XMemAlloc") != nullptr);

        // 2. Win32 startup / timing / processor / memory info
        FILETIME ft{};
        scarlett::kernelx::HLE_GetSystemTimeAsFileTime(&ft);
        const uint64_t ft64 = (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime;
        assert(ft64 > 130000000000000000ULL);
        assert(scarlett::kernelx::HLE_GetCurrentProcessId() > 0U);
        assert(scarlett::kernelx::HLE_GetCurrentThreadId() > 0U);

        scarlett::kernelx::GuestStartupInfoW si{};
        scarlett::kernelx::HLE_GetStartupInfoW(&si);
        assert(si.cb == sizeof(scarlett::kernelx::GuestStartupInfoW));

        scarlett::kernelx::GuestMemoryStatusEx memst{};
        memst.dwLength = sizeof(memst);
        assert(scarlett::kernelx::HLE_GlobalMemoryStatusEx(&memst) == TRUE);
        assert(memst.ullTotalPhys == 16ULL * 1024ULL * 1024ULL * 1024ULL);
        assert(scarlett::kernelx::HLE_IsProcessorFeaturePresent(40U) == TRUE); // AVX2

        char mod_path_a[128]{};
        assert(scarlett::kernelx::HLE_GetModuleFileNameA(nullptr, mod_path_a, sizeof(mod_path_a)) > 0U);
        assert(std::strstr(mod_path_a, "G:\\") != nullptr);

        // 3. MSVC CRT startup: __p___argc / __p___argv / _initterm_e / _initterm
        assert(scarlett::kernelx::HLE__initialize_narrow_environment() == 0);
        assert(scarlett::kernelx::HLE__configure_narrow_argv(1) == 0);
        scarlett::kernelx::HLE__set_app_type(1);

        int* guest_argc = scarlett::kernelx::HLE___p___argc();
        char*** guest_argv = scarlett::kernelx::HLE___p___argv();
        assert(guest_argc != nullptr && *guest_argc == 1);
        assert(guest_argv != nullptr && *guest_argv != nullptr && (*guest_argv)[0] != nullptr);
        assert(reinterpret_cast<uint64_t>(guest_argc) >= 0x020000000000ULL &&
               reinterpret_cast<uint64_t>(guest_argc) < 0x021000000000ULL);

        struct CtorState {
            static int& PreCount() { static int v = 0; return v; }
            static int& CtorSum()  { static int v = 0; return v; }
            static int SCARLETT_MS_ABI PreInitOk()  { ++PreCount(); return 0; }
            static int SCARLETT_MS_ABI PreInitErr() { ++PreCount(); return -7; }
            static void SCARLETT_MS_ABI GlobalCtorA() { CtorSum() += 10; }
            static void SCARLETT_MS_ABI GlobalCtorB() { CtorSum() += 32; }
            static int SCARLETT_MS_ABI CmpI32(const void* a, const void* b) {
                const int va = *static_cast<const int*>(a);
                const int vb = *static_cast<const int*>(b);
                return (va > vb) - (va < vb);
            }
        };

        // Write initializer tables in guest VMEM and invoke _initterm_e / _initterm
        auto* pifv_table = static_cast<scarlett::kernelx::GuestPifvFn*>(
            scarlett::kernelx::HLE_malloc(sizeof(scarlett::kernelx::GuestPifvFn) * 4U));
        auto* pvfv_table = static_cast<scarlett::kernelx::GuestPvfvFn*>(
            scarlett::kernelx::HLE_malloc(sizeof(scarlett::kernelx::GuestPvfvFn) * 4U));
        assert(pifv_table != nullptr && pvfv_table != nullptr);
        assert(reinterpret_cast<uint64_t>(pifv_table) >= 0x020010000000ULL &&
               reinterpret_cast<uint64_t>(pifv_table) < 0x021000000000ULL);

        pifv_table[0] = &CtorState::PreInitOk;
        pifv_table[1] = nullptr;
        pifv_table[2] = &CtorState::PreInitOk;
        assert(scarlett::kernelx::HLE__initterm_e(pifv_table, pifv_table + 3) == 0);
        assert(CtorState::PreCount() == 2);

        // Verify non-zero initializer stops early
        pifv_table[1] = &CtorState::PreInitErr;
        assert(scarlett::kernelx::HLE__initterm_e(pifv_table, pifv_table + 3) == -7);
        assert(CtorState::PreCount() == 4);

        pvfv_table[0] = &CtorState::GlobalCtorA;
        pvfv_table[1] = nullptr;
        pvfv_table[2] = &CtorState::GlobalCtorB;
        scarlett::kernelx::HLE__initterm(pvfv_table, pvfv_table + 3);
        assert(CtorState::CtorSum() == 42);

        scarlett::kernelx::GuestOnexitTable onexit_tbl{};
        assert(scarlett::kernelx::HLE__initialize_onexit_table(&onexit_tbl) == 0);
        assert(scarlett::kernelx::HLE__register_onexit_function(
            &onexit_tbl, &CtorState::PreInitOk) == 0);

        // 4. Guest VMEM heap (malloc/calloc/realloc/free), XMemAlloc, strings, stdio, qsort
        auto* buf_a = static_cast<char*>(scarlett::kernelx::HLE_malloc(64U));
        auto* buf_b = static_cast<char*>(scarlett::kernelx::HLE_calloc(1U, 64U));
        assert(buf_a != nullptr && buf_b != nullptr);
        assert(scarlett::kernelx::HLE_strcpy_s(buf_a, 64U, "Scarlett") == 0);
        assert(scarlett::kernelx::HLE_strcat_s(buf_a, 64U, "_CRT") == 0);
        scarlett::kernelx::HLE_memcpy(buf_b, buf_a, 13U);
        assert(scarlett::kernelx::HLE_memcmp(buf_a, buf_b, 13U) == 0);
        assert(scarlett::kernelx::HLE__stricmp(buf_b, "scarlett_crt") == 0);

        const uint64_t vsprintf_args[3] = {
            reinterpret_cast<uint64_t>("Gen9"),
            9001ULL,
            reinterpret_cast<uint64_t>(u"OK")
        };
        char fmt_narrow[128]{};
        const int flen = scarlett::kernelx::HLE___stdio_common_vsprintf(
            0ULL, fmt_narrow, sizeof(fmt_narrow), "%s-%lld-%ls", nullptr, vsprintf_args);
        assert(flen == 12 && std::strcmp(fmt_narrow, "Gen9-9001-OK") == 0);

        char16_t fmt_wide[64]{};
        const uint64_t vsw_args[2] = { 42ULL, reinterpret_cast<uint64_t>(u"Boot") };
        const int wlen = scarlett::kernelx::HLE___stdio_common_vsnwprintf_s(
            0ULL, fmt_wide, 64U, 63U, u"%u:%ls", nullptr, vsw_args);
        assert(wlen == 7 && scarlett::kernelx::HLE_wcscmp(fmt_wide, u"42:Boot") == 0);

        int sort_arr[4] = {40, 10, 30, 20};
        scarlett::kernelx::HLE_qsort(sort_arr, 4U, sizeof(int), &CtorState::CmpI32);
        assert(sort_arr[0] == 10 && sort_arr[1] == 20 && sort_arr[2] == 30 && sort_arr[3] == 40);
        const int key_val = 30;
        const int* found = static_cast<const int*>(
            scarlett::kernelx::HLE_bsearch(&key_val, sort_arr, 4U, sizeof(int), &CtorState::CmpI32));
        assert(found == &sort_arr[2]);

        void* xmem_ptr = scarlett::kernelx::HLE_XMemAlloc(4096U, 0ULL);
        assert(xmem_ptr != nullptr && reinterpret_cast<uint64_t>(xmem_ptr) >= 0x020010000000ULL);
        scarlett::kernelx::HLE_XMemFree(xmem_ptr, 0ULL);
        scarlett::kernelx::HLE_free(buf_b);
        scarlett::kernelx::HLE_free(buf_a);
        scarlett::kernelx::HLE_free(pvfv_table);
        scarlett::kernelx::HLE_free(pifv_table);

        // 5. SRWLock, Semaphore, Mutex sync primitives
        SRWLOCK srw{nullptr};
        scarlett::kernelx::HLE_AcquireSRWLockExclusive(&srw);
        assert(srw.Ptr != nullptr);
        scarlett::kernelx::HLE_ReleaseSRWLockExclusive(&srw);
        assert(srw.Ptr == nullptr);

        HANDLE h_sem = scarlett::kernelx::HLE_CreateSemaphoreW(nullptr, 0, 4, nullptr);
        assert(h_sem != nullptr);
        assert(scarlett::kernelx::HLE_WaitForSingleObject(h_sem, 0U) == WAIT_TIMEOUT);
        LONG prev_sem = -1;
        assert(scarlett::kernelx::HLE_ReleaseSemaphore(h_sem, 2, &prev_sem) == TRUE && prev_sem == 0);
        assert(scarlett::kernelx::HLE_WaitForSingleObject(h_sem, 0U) == WAIT_OBJECT_0);
        assert(scarlett::kernelx::HLE_CloseHandle(h_sem) == TRUE);

        HANDLE h_mtx = scarlett::kernelx::HLE_CreateMutexA(nullptr, FALSE, nullptr);
        assert(h_mtx != nullptr);
        assert(scarlett::kernelx::HLE_WaitForSingleObject(h_mtx, 0U) == WAIT_OBJECT_0);
        assert(scarlett::kernelx::HLE_ReleaseMutex(h_mtx) == TRUE);
        assert(scarlett::kernelx::HLE_CloseHandle(h_mtx) == TRUE);

        // 6. Forked SIGSEGV diagnostic test verifying RIP/RVA/registers/last-8-HLE-imports log
        int pipefd[2]{};
        assert(::pipe(pipefd) == 0);
        const pid_t fault_pid = ::fork();
        assert(fault_pid >= 0);
        if (fault_pid == 0) {
            ::close(pipefd[0]);
            ::dup2(pipefd[1], STDERR_FILENO);
            ::close(pipefd[1]);
            scarlett::cpu::SetActiveGuestImageBase(0x020004400000ULL, 0x10000ULL);
            scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-runtime-l1-1-0.dll", "_initterm");
            scarlett::cpu::RecordRecentHleCall("fake_unimpl.dll", "MissingFaultTrigger", true);
            scarlett::cpu::InstallGuestFaultHandlers();
            auto* bad_ptr = reinterpret_cast<volatile uint64_t*>(0x0000000000001234ULL);
            *bad_ptr = 0xDEADBEEFULL;
            ::_exit(0);
        }
        ::close(pipefd[1]);
        std::string fault_log;
        char pipe_buf[512];
        for (;;) {
            const ssize_t n = ::read(pipefd[0], pipe_buf, sizeof(pipe_buf));
            if (n <= 0) break;
            fault_log.append(pipe_buf, static_cast<size_t>(n));
        }
        ::close(pipefd[0]);
        int fault_status = 0;
        assert(::waitpid(fault_pid, &fault_status, 0) == fault_pid);
        assert(WIFEXITED(fault_status) && WEXITSTATUS(fault_status) == (128 + SIGSEGV));
        assert(fault_log.find("[GUEST FAULT DIAGNOSTIC]") != std::string::npos);
        assert(fault_log.find("SIGSEGV") != std::string::npos);
        assert(fault_log.find("Fault Addr : 0x0000000000001234") != std::string::npos);
        assert(fault_log.find("fake_unimpl.dll!MissingFaultTrigger [STUB]") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 17 UCRT/VCRUNTIME140/Win32/XMem/SigSegvReporter (Fmt='%s', WideFmt='42:Boot', CtorSum=%d, FaultChildExit=%d) Verified.\n\n",
                     fmt_narrow,
                     CtorState::CtorSum(),
                     WEXITSTATUS(fault_status));
    }

    // ---------------------------------------------------------
    // 18. Native Main-Thread %gs TEB/PEB Machine-Code Execution Verification
    // ---------------------------------------------------------
    {
        scarlett::gx12::Gx12Context ctx18;
        assert(SUCCEEDED(ctx18.Initialize(arena_base, &dev_params)));

        const uint64_t teb18_base = arena_base + 0x04500000ULL;
        scarlett::cpu::GuestThreadContext thread18(teb18_base, &ctx18);
        assert(thread18.InitializeThreadEnvironment());

        // Verify TEB & PEB architectural fields before jumping to guest code
        const auto* teb18 = reinterpret_cast<const scarlett::cpu::GuestTeb*>(thread18.teb_va());
        const auto* peb18 = reinterpret_cast<const scarlett::cpu::GuestPeb*>(thread18.peb_va());
        assert(teb18->exception_list == 0xFFFFFFFFFFFFFFFFULL);
        assert(teb18->stack_base == thread18.stack_top_va());
        assert(teb18->stack_limit < teb18->stack_base);
        assert(teb18->self_teb == thread18.teb_va());
        assert(teb18->process_id != 0ULL && teb18->thread_id != 0ULL);
        assert(teb18->tls_array != 0ULL);
        assert(teb18->peb_address == thread18.peb_va());
        assert(peb18->ldr != 0ULL && peb18->process_parameters != 0ULL);

        // Emit native x86-64 guest machine code at arena_base + 0x04700000:
        //   mov rax, gs:[0x30]
        //   mov rcx, [rax + 0x08]
        //   mov rdx, gs:[0x60]
        //   mov r8,  [rdx + 0x10]
        //   lea r9,  [rip + disp32(out_buf)]
        //   stores out_buf.{self_teb, stack_base, peb_addr, image_base, ldr, proc_params, tls_array}
        //   mov eax, 0x1837; ret
        struct GsVerifyOut {
            uint64_t self_teb;
            uint64_t stack_base;
            uint64_t peb_addr;
            uint64_t image_base;
            uint64_t ldr;
            uint64_t proc_params;
            uint64_t tls_array;
        };

        const uint64_t code18_va = arena_base + 0x04700000ULL;
        assert(mprotect(reinterpret_cast<void*>(code18_va), 0x10000U, PROT_READ | PROT_WRITE) == 0);
        std::memset(reinterpret_cast<void*>(code18_va), 0, 0x10000U);

        constexpr size_t kOutOff = 0x200U;
        uint8_t* code = reinterpret_cast<uint8_t*>(code18_va);
        std::vector<uint8_t> mc = {
            0x65, 0x48, 0x8B, 0x04, 0x25, 0x30, 0x00, 0x00, 0x00, // mov rax, gs:[0x30]
            0x48, 0x8B, 0x48, 0x08,                               // mov rcx, [rax+0x08]
            0x65, 0x48, 0x8B, 0x14, 0x25, 0x60, 0x00, 0x00, 0x00, // mov rdx, gs:[0x60]
            0x4C, 0x8B, 0x42, 0x10                                // mov r8,  [rdx+0x10]
        };
        const size_t lea_pos = mc.size();
        mc.insert(mc.end(), {0x4C, 0x8D, 0x0D, 0, 0, 0, 0});     // lea r9, [rip+disp32]
        const int32_t disp = static_cast<int32_t>(kOutOff - mc.size());
        std::memcpy(&mc[lea_pos + 3], &disp, sizeof(disp));

        mc.insert(mc.end(), {
            0x49, 0x89, 0x01,                                     // mov [r9+0x00], rax
            0x49, 0x89, 0x49, 0x08,                               // mov [r9+0x08], rcx
            0x49, 0x89, 0x51, 0x10,                               // mov [r9+0x10], rdx
            0x4D, 0x89, 0x41, 0x18,                               // mov [r9+0x18], r8
            0x4C, 0x8B, 0x52, 0x18,                               // mov r10, [rdx+0x18]
            0x4D, 0x89, 0x51, 0x20,                               // mov [r9+0x20], r10
            0x4C, 0x8B, 0x5A, 0x20,                               // mov r11, [rdx+0x20]
            0x4D, 0x89, 0x59, 0x28,                               // mov [r9+0x28], r11
            0x4C, 0x8B, 0x50, 0x58,                               // mov r10, [rax+0x58]
            0x4D, 0x89, 0x51, 0x30,                               // mov [r9+0x30], r10
            0xB8, 0x37, 0x18, 0x00, 0x00,                         // mov eax, 0x1837
            0xC3                                                  // ret
        });
        std::memcpy(code, mc.data(), mc.size());
        assert(mprotect(reinterpret_cast<void*>(code18_va), 0x1000U, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
        __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + mc.size()));

        constexpr uint64_t kFakeGuestImage = 0x020100000000ULL;
        const uint64_t ret = thread18.ExecuteEntryPoint(code18_va, kFakeGuestImage);
        assert(ret == 0x1837ULL);

        const auto* out = reinterpret_cast<const GsVerifyOut*>(code18_va + kOutOff);
        assert(out->self_teb == thread18.teb_va());
        assert(out->stack_base == thread18.stack_top_va());
        assert(out->peb_addr == thread18.peb_va());
        assert(out->image_base == kFakeGuestImage);
        assert(out->ldr == teb18_base + 0x3000ULL);
        assert(out->proc_params == teb18_base + 0x3400ULL);
        assert(out->tls_array == teb18_base + 0x4000ULL);

        std::fprintf(stdout,
                     "[TEST] Stage 18 Main-Thread %%gs TEB/PEB (TEB=0x%012llX, StackBase=0x%012llX, PEB=0x%012llX, ImgBase=0x%012llX) Verified.\n\n",
                     static_cast<unsigned long long>(out->self_teb),
                     static_cast<unsigned long long>(out->stack_base),
                     static_cast<unsigned long long>(out->peb_addr),
                     static_cast<unsigned long long>(out->image_base));
    }

    // ---------------------------------------------------------
    // 19. Gen9 xmem Physical Pages, D3D12ConfigureVirtualMemoryX, Win32 Stack/Time/BCrypt, UCRT Math/Time & MSVCP140
    // ---------------------------------------------------------
    {
        // 1. Dynamic export checks across d3d12_xs.dll, xmem.dll, bcrypt.dll, api-ms-win-crt-math/time, MSVCP140.dll
        HMODULE h_d3d12xs = scarlett::cpu::HleMsAbi_LoadLibraryA("d3d12_xs.dll");
        HMODULE h_xmem19  = scarlett::cpu::HleMsAbi_LoadLibraryA("xmem.dll");
        HMODULE h_bcrypt  = scarlett::cpu::HleMsAbi_LoadLibraryA("bcrypt.dll");
        HMODULE h_math    = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-crt-math-l1-1-0.dll");
        HMODULE h_time    = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-crt-time-l1-1-0.dll");
        HMODULE h_msvcp   = scarlett::cpu::HleMsAbi_LoadLibraryA("MSVCP140.dll");
        assert(h_d3d12xs && h_xmem19 && h_bcrypt && h_math && h_time && h_msvcp);

        using FnCfgVm = HRESULT (SCARLETT_MS_ABI *)(const scarlett::gx12::D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION*);
        auto* fn_cfg_vm = reinterpret_cast<FnCfgVm>(
            scarlett::cpu::HleMsAbi_GetProcAddress(h_d3d12xs, "D3D12ConfigureVirtualMemoryX"));
        assert(fn_cfg_vm != nullptr);

        scarlett::gx12::D3D12XBOX_VIRTUAL_MEMORY_CONFIGURATION vm_cfg{};
        vm_cfg.TotalPhysicalMemoryBytes     = 10ULL * 1024ULL * 1024ULL * 1024ULL;
        vm_cfg.CpuDefaultMemoryBytes        = 4ULL * 1024ULL * 1024ULL * 1024ULL;
        vm_cfg.CpuWriteCombinedMemoryBytes  = 2ULL * 1024ULL * 1024ULL * 1024ULL;
        vm_cfg.GpuCachedMemoryBytes         = 4ULL * 1024ULL * 1024ULL * 1024ULL;
        vm_cfg.PageSizeFlags                = 1U;
        assert(SUCCEEDED(fn_cfg_vm(&vm_cfg)));
        assert(scarlett::gx12::GetConfiguredVirtualMemoryX().TotalPhysicalMemoryBytes == vm_cfg.TotalPhysicalMemoryBytes);

        // 2. XMemAllocatePhysicalPages + XMemMapPhysicalPages + XMemMapPhysicalPagesScatter aliasing roundtrip
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_xmem19, "XMemAllocatePhysicalPages") != nullptr);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(h_xmem19, "XMemMapPhysicalPages") != nullptr);
        assert(scarlett::kernelx::HLE_XMemIsToolsMemAvailable() == TRUE);

        ULONG_PTR phys_pages[2]{};
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemAllocatePhysicalPages(0x10000U, 2U, phys_pages, 0ULL)));
        assert(phys_pages[0] != 0ULL && phys_pages[1] != 0ULL);

        void* alias_a = reinterpret_cast<void*>(arena_base + 0x05000000ULL);
        void* alias_b = reinterpret_cast<void*>(arena_base + 0x05100000ULL);
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemMapPhysicalPages(alias_a, 2U, 0x10000U, phys_pages)));

        const ULONG_PTR scatter_pages[2] = { phys_pages[1], phys_pages[0] };
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemMapPhysicalPagesScatter(alias_b, 2U, 0x10000U, scatter_pages)));

        auto* ptr_a0 = reinterpret_cast<volatile uint32_t*>(alias_a);
        auto* ptr_a1 = reinterpret_cast<volatile uint32_t*>(static_cast<uint8_t*>(alias_a) + 0x10000U);
        const auto* ptr_b0 = reinterpret_cast<const volatile uint32_t*>(alias_b);
        const auto* ptr_b1 = reinterpret_cast<const volatile uint32_t*>(static_cast<uint8_t*>(alias_b) + 0x10000U);
        *ptr_a0 = 0xABCD1234U;
        *ptr_a1 = 0xFEEDFACEU;
        assert(*ptr_b1 == 0xABCD1234U && *ptr_b0 == 0xFEEDFACEU);

        uint32_t xfer_dst = 0U;
        const uint32_t xfer_src = 0x51525354U;
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemTransferMemory(&xfer_dst, &xfer_src, sizeof(xfer_dst))));
        assert(xfer_dst == 0x51525354U);

        scarlett::kernelx::GuestXMemWorkingSetStats ws_stats{};
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemGetWorkingSetStatistics(&ws_stats)));
        assert(ws_stats.TotalPhysicalMemoryBytes == 16ULL * 1024ULL * 1024ULL * 1024ULL);
        assert(SUCCEEDED(scarlett::kernelx::HLE_XMemFreePhysicalPages(0x10000U, 2U, phys_pages)));

        // 3. GetCurrentThreadStackLimits, GetSystemTime/LocalTime, GetProcessId, FreeLibrary, BCrypt
        ULONG_PTR stk_lo = 0ULL, stk_hi = 0ULL;
        scarlett::kernelx::HLE_GetCurrentThreadStackLimits(&stk_lo, &stk_hi);
        assert(stk_lo != 0ULL && stk_hi > stk_lo);
        scarlett::kernelx::GuestSystemTime sys_t{}, loc_t{};
        scarlett::kernelx::HLE_GetSystemTime(&sys_t);
        scarlett::kernelx::HLE_GetLocalTime(&loc_t);
        assert(sys_t.wYear >= 2024U && loc_t.wYear >= 2024U);
        assert(scarlett::kernelx::HLE_GetProcessId(scarlett::kernelx::HLE_GetCurrentProcess()) > 0U);
        assert(scarlett::kernelx::HLE_FreeLibrary(h_math) == TRUE);

        void* h_alg = nullptr;
        uint8_t rng_bytes[16]{};
        assert(scarlett::kernelx::HLE_BCryptOpenAlgorithmProvider(&h_alg, u"RNG", nullptr, 0U) == 0 && h_alg != nullptr);
        assert(scarlett::kernelx::HLE_BCryptGenRandom(h_alg, rng_bytes, sizeof(rng_bytes), 0U) == 0);
        assert(scarlett::kernelx::HLE_BCryptCloseAlgorithmProvider(h_alg, 0U) == 0);

        // 4. UCRT math & time
        using FnFloat1 = float (SCARLETT_MS_ABI *)(float);
        using FnFloat2 = float (SCARLETT_MS_ABI *)(float, float);
        auto* fn_sinf = reinterpret_cast<FnFloat1>(scarlett::cpu::HleMsAbi_GetProcAddress(h_math, "sinf"));
        auto* fn_cosf = reinterpret_cast<FnFloat1>(scarlett::cpu::HleMsAbi_GetProcAddress(h_math, "cosf"));
        auto* fn_powf = reinterpret_cast<FnFloat2>(scarlett::cpu::HleMsAbi_GetProcAddress(h_math, "powf"));
        assert(fn_sinf && fn_cosf && fn_powf);
        const float sin0 = fn_sinf(0.0f);
        const float cos0 = fn_cosf(0.0f);
        const float pow23 = fn_powf(2.0f, 3.0f);
        assert(sin0 > -0.001f && sin0 < 0.001f);
        assert(cos0 > 0.999f && cos0 < 1.001f);
        assert(pow23 > 7.999f && pow23 < 8.001f);
        assert(scarlett::kernelx::HLE_lroundf(41.6f) == 42);

        using FnTime64 = int64_t (SCARLETT_MS_ABI *)(int64_t*);
        auto* fn_time64 = reinterpret_cast<FnTime64>(scarlett::cpu::HleMsAbi_GetProcAddress(h_time, "_time64"));
        assert(fn_time64 != nullptr);
        const int64_t t_now = fn_time64(nullptr);
        assert(t_now > 1700000000LL);
        scarlett::kernelx::GuestTm tm_utc{};
        assert(scarlett::kernelx::HLE__gmtime64_s(&tm_utc, &t_now) == 0);
        char tm_str[32]{};
        assert(scarlett::kernelx::HLE_strftime(tm_str, sizeof(tm_str), "%Y", &tm_utc) == 4U);

        // 5. MSVCP140 _Mtx_* & perf clocks
        using FnMtxInit    = void (SCARLETT_MS_ABI *)(void*, int);
        using FnMtxLock    = int  (SCARLETT_MS_ABI *)(void*);
        using FnMtxDestroy = void (SCARLETT_MS_ABI *)(void*);
        auto* fn_mtx_init    = reinterpret_cast<FnMtxInit>(scarlett::cpu::HleMsAbi_GetProcAddress(h_msvcp, "_Mtx_init_in_situ"));
        auto* fn_mtx_lock    = reinterpret_cast<FnMtxLock>(scarlett::cpu::HleMsAbi_GetProcAddress(h_msvcp, "_Mtx_lock"));
        auto* fn_mtx_unlock  = reinterpret_cast<FnMtxLock>(scarlett::cpu::HleMsAbi_GetProcAddress(h_msvcp, "_Mtx_unlock"));
        auto* fn_mtx_destroy = reinterpret_cast<FnMtxDestroy>(scarlett::cpu::HleMsAbi_GetProcAddress(h_msvcp, "_Mtx_destroy_in_situ"));
        assert(fn_mtx_init && fn_mtx_lock && fn_mtx_unlock && fn_mtx_destroy);

        alignas(8) uint8_t msvcp_mtx_buf[80]{};
        fn_mtx_init(msvcp_mtx_buf, 2);
        assert(fn_mtx_lock(msvcp_mtx_buf) == 0);
        assert(fn_mtx_unlock(msvcp_mtx_buf) == 0);
        fn_mtx_destroy(msvcp_mtx_buf);
        assert(scarlett::kernelx::HLE__Query_perf_frequency() == 1'000'000'000LL);
        assert(scarlett::kernelx::HLE__Query_perf_counter() > 0LL);
        assert(scarlett::kernelx::HLE__Xtime_get_ticks() > 0LL);

        std::fprintf(stdout,
                     "[TEST] Stage 19 XMemPhys/D3D12VmX/Math/Time/MSVCP140 (Alias=0x%08X/0x%08X, Pow2_3=%.1f, Time=%lld, Year=%s) Verified.\n\n",
                     *ptr_b1, *ptr_b0,
                     static_cast<double>(pow23),
                     static_cast<long long>(t_now),
                     tm_str);
    }

    // =========================================================================
    // STAGE 20: CreateEventA, Thread/Affinity/Time/File HLEs, MSVCP140/UCRT & SIGTRAP
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. CreateEventA via both direct HLE and GetProcAddress("api-ms-win-core-synch-l1-1-0.dll")
        const HMODULE synch_mod = scarlett::cpu::HleMsAbi_LoadLibraryA("api-ms-win-core-synch-l1-1-0.dll");
        assert(synch_mod != nullptr);
        auto* pfn_create_event_a = reinterpret_cast<HANDLE(SCARLETT_MS_ABI*)(void*, BOOL, BOOL, LPCSTR)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch_mod, "CreateEventA"));
        assert(pfn_create_event_a != nullptr);
        HANDLE evt_a = pfn_create_event_a(nullptr, TRUE, FALSE, "Stage20EventA");
        assert(evt_a != nullptr && evt_a != INVALID_HANDLE_VALUE);
        assert(HLE_WaitForSingleObject(evt_a, 0U) == WAIT_TIMEOUT);
        assert(HLE_SetEvent(evt_a) == TRUE);
        assert(HLE_WaitForSingleObject(evt_a, 100U) == WAIT_OBJECT_0);
        assert(HLE_CloseHandle(evt_a) == TRUE);

        // 2. OpenThread, Priority, SuspendThread & ThreadGroupAffinity
        const uint32_t self_tid = static_cast<uint32_t>(::getpid());
        HANDLE self_thread = HLE_OpenThread(0x001F03FFU, FALSE, self_tid);
        assert(self_thread != nullptr);
        assert(HLE_SetThreadPriority(self_thread, 1) == TRUE);
        assert(HLE_GetThreadPriority(self_thread) == 1);
        assert(HLE_SuspendThread(self_thread) == 0U);
        GuestGroupAffinity aff_set{};
        aff_set.Mask  = 0x0FULL;
        aff_set.Group = 0U;
        GuestGroupAffinity aff_prev{};
        assert(HLE_SetThreadGroupAffinity(self_thread, &aff_set, &aff_prev) == TRUE);
        assert(aff_prev.Mask != 0ULL);
        GuestGroupAffinity aff_cur{};
        assert(HLE_GetThreadGroupAffinity(self_thread, &aff_cur) == TRUE);
        assert(aff_cur.Mask == 0x0FULL && aff_cur.Group == 0U);

        // 3. MSVCP140._Random_device / _Syserror_map / _Winerror_map
        const HMODULE msvcp_mod = scarlett::cpu::HleMsAbi_LoadLibraryA("msvcp140.dll");
        assert(msvcp_mod != nullptr);
        auto* pfn_rand_dev = reinterpret_cast<uint32_t(SCARLETT_MS_ABI*)()>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?_Random_device@std@@YAIXZ"));
        auto* pfn_syserr = reinterpret_cast<const char*(SCARLETT_MS_ABI*)(int)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?_Syserror_map@std@@YAPEBDH@Z"));
        auto* pfn_winerr = reinterpret_cast<int(SCARLETT_MS_ABI*)(int)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?_Winerror_map@std@@YAHH@Z"));
        assert(pfn_rand_dev != nullptr && pfn_syserr != nullptr && pfn_winerr != nullptr);
        const uint32_t rng0 = pfn_rand_dev();
        const uint32_t rng1 = pfn_rand_dev();
        assert(rng0 != 0U || rng1 != 0U);
        (void)rng1;
        assert(std::strcmp(pfn_syserr(2), "no such file or directory") == 0);
        assert(pfn_winerr(2) == 2); // ENOENT

        // 4. GetDiskFreeSpaceExW, FileTime<->SystemTime, MoveFileExW, DeleteFileW, FormatMessageA/LocalFree, VirtualQueryEx, RegOpenKeyW/RegCloseKey
        const std::filesystem::path stage20_pkg =
            std::filesystem::temp_directory_path() / ("scarlett_stage20_fs_" + std::to_string(::getpid()));
        std::error_code s20_ec;
        std::filesystem::create_directories(stage20_pkg, s20_ec);
        scarlett::xstorage::VirtualVolumeRouter::Initialize(stage20_pkg);

        uint64_t avail_bytes = 0, total_bytes = 0, free_bytes = 0;
        assert(HLE_GetDiskFreeSpaceExW(u"G:\\", &avail_bytes, &total_bytes, &free_bytes) == TRUE);
        assert(total_bytes > 0ULL && avail_bytes <= total_bytes && free_bytes <= total_bytes);

        GuestSystemTime sys_in{2026, 12, 2, 1, 14, 30, 45, 250};
        FILETIME ft_utc{}, ft_local{}, ft_utc_back{};
        assert(HLE_SystemTimeToFileTime(&sys_in, &ft_utc) == TRUE);
        assert(HLE_FileTimeToLocalFileTime(&ft_utc, &ft_local) == TRUE);
        assert(HLE_LocalFileTimeToFileTime(&ft_local, &ft_utc_back) == TRUE);
        assert(ft_utc_back.dwLowDateTime == ft_utc.dwLowDateTime &&
               ft_utc_back.dwHighDateTime == ft_utc.dwHighDateTime);
        GuestSystemTime sys_out{};
        assert(HLE_FileTimeToSystemTime(&ft_utc, &sys_out) == TRUE);
        assert(sys_out.wYear == 2026 && sys_out.wMonth == 12 && sys_out.wDay == 1 &&
               sys_out.wHour == 14 && sys_out.wMinute == 30 && sys_out.wSecond == 45 &&
               sys_out.wMilliseconds == 250);

        HANDLE tmp_f = scarlett::xstorage::VirtualVolumeRouter::HLE_CreateFileW(
            u"T:\\stage20_tmp.bin", GENERIC_WRITE | GENERIC_READ, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        assert(tmp_f != INVALID_HANDLE_VALUE);
        const char payload[] = "scarlett20";
        DWORD written = 0;
        assert(scarlett::xstorage::VirtualVolumeRouter::HLE_WriteFile(tmp_f, payload, 10U, &written, nullptr) == TRUE);
        assert(written == 10U);
        assert(HLE_FlushFileBuffers(tmp_f) == TRUE);
        assert(HLE_SetEndOfFile(tmp_f) == TRUE);
        FILETIME ft_c{}, ft_a{}, ft_w{};
        assert(HLE_GetFileTime(tmp_f, &ft_c, &ft_a, &ft_w) == TRUE);
        assert(HLE_SetFileTime(tmp_f, nullptr, &ft_utc, &ft_utc) == TRUE);
        assert(HLE_CloseHandle(tmp_f) == TRUE);
        (void)ft_c;
        (void)ft_a;
        (void)ft_w;
        assert(HLE_SetFileAttributesW(u"T:\\stage20_tmp.bin", FILE_ATTRIBUTE_NORMAL) == TRUE);
        assert(HLE_MoveFileExW(u"T:\\stage20_tmp.bin", u"T:\\stage20_moved.bin", 1U) == TRUE);
        assert(HLE_GetFileAttributesA("T:\\stage20_moved.bin") != INVALID_FILE_ATTRIBUTES);
        assert(HLE_DeleteFileW(u"T:\\stage20_moved.bin") == TRUE);
        std::filesystem::remove_all(stage20_pkg, s20_ec);

        char* alloc_msg = nullptr;
        const uint32_t fmt_len = HLE_FormatMessageA(0x00001100U, nullptr, 2U, 0U, reinterpret_cast<char*>(&alloc_msg), 0U, nullptr);
        assert(fmt_len > 0U && alloc_msg != nullptr);
        assert(HLE_LocalFree(alloc_msg) == nullptr);

        GuestMemoryBasicInfo mbi{};
        assert(HLE_VirtualQueryEx(HLE_GetCurrentProcess(), reinterpret_cast<const void*>(&sys_in), &mbi, sizeof(mbi)) == sizeof(mbi));
        assert(mbi.State == 0x1000U && mbi.RegionSize >= 4096ULL);

        HKEY reg_key = nullptr;
        assert(HLE_RegOpenKeyW(reinterpret_cast<HKEY>(0x80000002ULL), u"Software\\Microsoft\\GameCore", &reg_key) == 0);
        assert(reg_key != nullptr);
        assert(HLE_RegCloseKey(reg_key) == 0);
        assert(HLE_RegOpenKeyW(reinterpret_cast<HKEY>(0x80000002ULL), u"SOFTWARE\\ScarlettMissingKey", &reg_key) == ERROR_FILE_NOT_FOUND);

        // 5. UCRT conversions, tokens, locale & fp helpers
        char* end_u64 = nullptr;
        assert(HLE_strtoull("0xCAFEBABE1234", &end_u64, 0) == 0xCAFEBABE1234ULL);
        assert(end_u64 != nullptr && *end_u64 == '\0');
        assert(HLE_strtod("3.5", nullptr) == 3.5);
        char itoa_buf[32]{};
        assert(std::strcmp(HLE__itoa(-42, itoa_buf, 10), "-42") == 0);
        char tok_buf[] = "alpha,beta;gamma";
        char* tok_ctx = nullptr;
        assert(std::strcmp(HLE_strtok_s(tok_buf, ",;", &tok_ctx), "alpha") == 0);
        assert(std::strcmp(HLE_strtok_s(nullptr, ",;", &tok_ctx), "beta") == 0);
        assert(HLE__wcsnicmp(u"XboxOne", u"xboxoneX", 7U) == 0);
        assert(std::strcmp(HLE_localeconv()->decimal_point, ".") == 0);
        assert(HLE_nextafterf(1.0f, 2.0f) > 1.0f);
        float f_zero = -0.0f;
        assert(HLE__fdtest(&f_zero) == 0);
        assert(HLE__fdsign(-1.0f) == 0x8000);

        // 6. Forked SIGTRAP (int3) Guest Fault Reporter verification
        int trap_pipe[2]{-1, -1};
        assert(::pipe(trap_pipe) == 0);
        const pid_t trap_pid = ::fork();
        assert(trap_pid >= 0);
        if (trap_pid == 0) {
            ::close(trap_pipe[0]);
            ::dup2(trap_pipe[1], STDERR_FILENO);
            ::close(trap_pipe[1]);
            scarlett::cpu::InstallGuestFaultHandlers();
            scarlett::cpu::RecordRecentHleCall("kernel32.dll", "CreateEventA");
            asm volatile("int3");
            std::_Exit(0);
        }
        ::close(trap_pipe[1]);
        std::string trap_log;
        char pipe_chunk[512]{};
        for (;;) {
            const ssize_t n = ::read(trap_pipe[0], pipe_chunk, sizeof(pipe_chunk));
            if (n <= 0) break;
            trap_log.append(pipe_chunk, static_cast<size_t>(n));
        }
        ::close(trap_pipe[0]);
        int trap_status = 0;
        assert(::waitpid(trap_pid, &trap_status, 0) == trap_pid);
        assert(WIFEXITED(trap_status) && WEXITSTATUS(trap_status) == (128 + SIGTRAP));
        assert(trap_log.find("[GUEST FAULT DIAGNOSTIC]") != std::string::npos);
        assert(trap_log.find("SIGTRAP") != std::string::npos);
        assert(trap_log.find("Fault RIP") != std::string::npos);
        assert(trap_log.find("kernel32.dll!CreateEventA") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 20 CreateEventA/ThreadAffinity/FS/MSVCP140/UCRT/SIGTRAP (Rng=0x%08X, SIGTRAP exit=%d) Verified.\n\n",
                     rng0, WEXITSTATUS(trap_status));
    }

    // =========================================================================
    // STAGE 21: GDK xgameruntime.dll XGameRuntimeInitialize* & LoadLibraryExW
    // =========================================================================
    {
        const HMODULE xgr_mod = scarlett::kernelx::HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        const HMODULE xgr_sys32_w = scarlett::kernelx::HLE_LoadLibraryExW(u"C:\\Windows\\System32\\xgameruntime.dll", nullptr, 0x800U);
        const HMODULE xgr_sys32_a = scarlett::kernelx::HLE_LoadLibraryExA("System32\\xgameruntime.dll", nullptr, 0x800U);
        const HMODULE xgr_direct_sys32 = scarlett::cpu::HleMsAbi_LoadLibraryW(u"System32\\xgameruntime.dll");
        const HMODULE xgr_direct_full = scarlett::cpu::HleMsAbi_LoadLibraryW(u"C:\\Windows\\System32\\xgameruntime.dll");
        const HMODULE d3d12xs_mod = scarlett::kernelx::HLE_LoadLibraryExW(u"d3d12_xs.dll", nullptr, 0U);
        const HMODULE xmem_mod = scarlett::kernelx::HLE_LoadLibraryExW(u"xmem.dll", nullptr, 0U);
        assert(xgr_mod != nullptr && d3d12xs_mod != nullptr && xmem_mod != nullptr);
        assert(xgr_sys32_w == xgr_mod && xgr_sys32_a == xgr_mod);
        assert(xgr_direct_sys32 == xgr_mod && xgr_direct_full == xgr_mod);
        assert(scarlett::cpu::HleMsAbi_GetModuleHandleW(u"xgameruntime.dll") == xgr_mod);
        assert(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_sys32_w, "XGameRuntimeInitializeWithOptions") != nullptr);
        (void)xgr_sys32_w;
        (void)xgr_sys32_a;
        (void)xgr_direct_sys32;
        (void)xgr_direct_full;
        (void)d3d12xs_mod;
        (void)xmem_mod;

        using FnXgrInit = HRESULT(SCARLETT_MS_ABI*)();
        using FnXgrInitWithOpts = HRESULT(SCARLETT_MS_ABI*)(const scarlett::xgr::XGameRuntimeOptions*);
        using FnXgrUninit = HRESULT(SCARLETT_MS_ABI*)();

        auto* pfn_init_opts = reinterpret_cast<FnXgrInitWithOpts>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "XGameRuntimeInitializeWithOptions"));
        auto* pfn_init = reinterpret_cast<FnXgrInit>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "XGameRuntimeInitialize"));
        auto* pfn_uninit = reinterpret_cast<FnXgrUninit>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "XGameRuntimeUninitialize"));
        assert(pfn_init_opts != nullptr && pfn_init != nullptr && pfn_uninit != nullptr);

        scarlett::xgr::XTaskQueueHandle q_handle = nullptr;
        assert(scarlett::xgr::HLE_XTaskQueueCreate(
                   scarlett::xgr::XTaskQueueDispatchMode::ThreadPool,
                   scarlett::xgr::XTaskQueueDispatchMode::ThreadPool,
                   &q_handle) == S_OK);
        scarlett::xgr::XGameRuntimeOptions opts{};
        opts.defaultTaskQueue = q_handle;

        const HRESULT hr_opts = pfn_init_opts(&opts);
        const HRESULT hr_init = pfn_init();
        assert(hr_opts == S_OK && hr_init == S_OK);
        assert(scarlett::xgr::IsXGameRuntimeInitialized());
        const HRESULT hr_uninit1 = pfn_uninit();
        const HRESULT hr_uninit2 = pfn_uninit();
        assert(hr_uninit1 == S_OK && hr_uninit2 == S_OK);
        assert(!scarlett::xgr::IsXGameRuntimeInitialized());
        scarlett::xgr::HLE_XTaskQueueCloseHandle(q_handle);

        // Verify LoadLibraryExW + GetProcAddress + XGameRuntimeInitializeWithOptions work even when GetActiveLoader() is null
        scarlett::loader::PeXvcLoader* prev_active_loader = scarlett::loader::PeXvcLoader::GetActiveLoader();
        scarlett::loader::PeXvcLoader::SetActiveLoader(nullptr);
        const HMODULE xgr_no_active = scarlett::kernelx::HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        assert(xgr_no_active != nullptr);
        auto* pfn_init_opts_no_active = reinterpret_cast<FnXgrInitWithOpts>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_no_active, "XGameRuntimeInitializeWithOptions"));
        auto* pfn_uninit_no_active = reinterpret_cast<FnXgrUninit>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_no_active, "XGameRuntimeUninitialize"));
        assert(pfn_init_opts_no_active != nullptr && pfn_uninit_no_active != nullptr);
        assert(pfn_init_opts_no_active(nullptr) == S_OK);
        assert(pfn_uninit_no_active() == S_OK);
        scarlett::loader::PeXvcLoader::SetActiveLoader(prev_active_loader);

        (void)hr_opts;
        (void)hr_init;
        (void)hr_uninit1;
        (void)hr_uninit2;

        std::fprintf(stdout,
                     "[TEST] Stage 21 GDK xgameruntime.dll XGameRuntimeInitialize* (Mod=%p, InitOpts=0x%08X, Init=0x%08X, Uninit=0x%08X) Verified.\n\n",
                     xgr_mod,
                     static_cast<unsigned>(hr_opts),
                     static_cast<unsigned>(hr_init),
                     static_cast<unsigned>(hr_uninit2));
    }

    // =========================================================================
    // STAGE 22: Universal LoadLibrary/GetProcAddress, D3D12X, XCRDAPI, GameInput#1, NTUser, CRT Stdio, MSVCP140 Locale
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. Unknown/GDK DLL synthesis + GetProcAddress safe-return thunk
        const HMODULE synth_mod1 = HLE_LoadLibraryExW(u"custom_gdk_extension.dll", nullptr, 0x800U);
        const HMODULE synth_mod2 = HLE_LoadLibraryExW(u"C:\\Windows\\System32\\custom_gdk_extension.dll", nullptr, 0x800U);
        assert(synth_mod1 != nullptr && synth_mod1 == synth_mod2);
        using FnDynStub = uint64_t(SCARLETT_MS_ABI*)();
        auto* pfn_dyn = reinterpret_cast<FnDynStub>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synth_mod1, "UnknownExtensionEntry"));
        assert(pfn_dyn != nullptr);
        assert(pfn_dyn() == 0ULL);
        (void)synth_mod2;

        // 2. D3D12SerializeVersionedRootSignature -> ID3DBlob
        const HMODULE d3d12xs_mod = HLE_LoadLibraryExW(u"d3d12_xs.dll", nullptr, 0U);
        assert(d3d12xs_mod != nullptr);
        using FnSerializeRootSig = HRESULT(SCARLETT_MS_ABI*)(const void*, void**, void**);
        auto* pfn_serialize_rs = reinterpret_cast<FnSerializeRootSig>(
            scarlett::cpu::HleMsAbi_GetProcAddress(d3d12xs_mod, "D3D12SerializeVersionedRootSignature"));
        assert(pfn_serialize_rs != nullptr);
        alignas(8) uint32_t root_desc[16]{};
        root_desc[0] = 2U; // D3D_ROOT_SIGNATURE_VERSION_1_1
        root_desc[2] = 3U; // NumParameters
        root_desc[6] = 1U; // NumStaticSamplers
        scarlett::gx12::GuestD3DBlobImpl* rs_blob = nullptr;
        void* rs_err = nullptr;
        assert(pfn_serialize_rs(root_desc, reinterpret_cast<void**>(&rs_blob), &rs_err) == S_OK);
        assert(rs_blob != nullptr && rs_err == nullptr);
        assert(rs_blob->vtbl->GetBufferPointer(rs_blob) != nullptr);
        assert(rs_blob->vtbl->GetBufferSize(rs_blob) >= 24U);
        assert(rs_blob->vtbl->Release(rs_blob) == 0U);

        // 3. GameInput.dll!#1 & XCRDAPI.dll!DStorageGetFactory & FidelityFX
        const HMODULE gi_mod = HLE_LoadLibraryExW(u"GameInput.dll", nullptr, 0U);
        auto* pfn_gi_ord1 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(gi_mod, reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(1U))));
        assert(pfn_gi_ord1 != nullptr);
        void* gi_iface = nullptr;
        assert(pfn_gi_ord1(&gi_iface) == S_OK && gi_iface != nullptr);

        const HMODULE xcrd_mod = HLE_LoadLibraryExW(u"XCRDAPI.dll", nullptr, 0U);
        auto* pfn_ds_fac = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(REFIID, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xcrd_mod, "DStorageGetFactory"));
        assert(pfn_ds_fac != nullptr);
        void* ds_fac = nullptr;
        assert(pfn_ds_fac(IID_IUnknown, &ds_fac) == S_OK && ds_fac != nullptr);
        auto* ds_vtbl_words = *reinterpret_cast<uint64_t* const*>(ds_fac);
        auto* fn_ds_release = reinterpret_cast<ULONG(SCARLETT_MS_ABI*)(void*)>(ds_vtbl_words[2]);
        assert(fn_ds_release(ds_fac) == 0U);

        const HMODULE ffx_mod = HLE_LoadLibraryExW(u"amd_fidelityfx_loader_xbox.dll", nullptr, 0U);
        auto* pfn_ffx_create = reinterpret_cast<int32_t(SCARLETT_MS_ABI*)(void**, const void*, const void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ffx_mod, "ffxCreateContext"));
        auto* pfn_ffx_destroy = reinterpret_cast<int32_t(SCARLETT_MS_ABI*)(void**, const void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ffx_mod, "ffxDestroyContext"));
        assert(pfn_ffx_create != nullptr && pfn_ffx_destroy != nullptr);
        void* ffx_ctx = nullptr;
        assert(pfn_ffx_create(&ffx_ctx, nullptr, nullptr) == 0 && ffx_ctx != nullptr);
        assert(pfn_ffx_destroy(&ffx_ctx, nullptr) == 0);

        // 4. NTUser windowing & WS2_32!#115 (WSAStartup)
        const HMODULE ntuser_mod = HLE_LoadLibraryExW(u"ext-ms-win-rtcore-ntuser-window-l1-1-0.dll", nullptr, 0U);
        auto* pfn_regcls = reinterpret_cast<WORD(SCARLETT_MS_ABI*)(const void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ntuser_mod, "RegisterClassExA"));
        auto* pfn_createwin = reinterpret_cast<HWND(SCARLETT_MS_ABI*)(DWORD, LPCSTR, LPCSTR, DWORD, int, int, int, int, HWND, HMENU, HINSTANCE, LPVOID)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ntuser_mod, "CreateWindowExA"));
        auto* pfn_peekmsg = reinterpret_cast<BOOL(SCARLETT_MS_ABI*)(void*, HWND, UINT, UINT, UINT)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ntuser_mod, "PeekMessageA"));
        assert(pfn_regcls && pfn_createwin && pfn_peekmsg);
        assert(pfn_regcls(nullptr) != 0U);
        HWND wnd = pfn_createwin(0U, "ScarlettCls", "Scarlett", 0U, 0, 0, 1920, 1080, nullptr, nullptr, nullptr, nullptr);
        assert(wnd != nullptr);
        uint8_t msg_buf[48]{};
        assert(pfn_peekmsg(msg_buf, wnd, 0U, 0U, 1U) == FALSE);

        const HMODULE ws2_mod = HLE_LoadLibraryExW(u"WS2_32.dll", nullptr, 0U);
        auto* pfn_wsastartup = reinterpret_cast<int32_t(SCARLETT_MS_ABI*)(WORD, void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(ws2_mod, reinterpret_cast<LPCSTR>(static_cast<uintptr_t>(115U))));
        assert(pfn_wsastartup != nullptr);
        alignas(8) uint8_t wsa_data[408]{};
        assert(pfn_wsastartup(0x0202U, wsa_data) == 0);

        // 5. UCRT fopen/fwrite/fseek/fread/fclose + _wstat64 + vsscanf
        const std::filesystem::path stage22_pkg =
            std::filesystem::temp_directory_path() / ("scarlett_stage22_io_" + std::to_string(::getpid()));
        std::error_code s22_ec;
        std::filesystem::create_directories(stage22_pkg, s22_ec);
        scarlett::xstorage::VirtualVolumeRouter::Initialize(stage22_pkg);

        std::FILE* fp = HLE_fopen("T:\\stage22_io.txt", "wb+");
        assert(fp != nullptr);
        const char msg_text[] = "Scarlett 42";
        assert(HLE_fwrite(msg_text, 1U, 11U, fp) == 11U);
        assert(HLE_fseek(fp, 0, SEEK_SET) == 0);
        char read_back[32]{};
        assert(HLE_fread(read_back, 1U, 11U, fp) == 11U);
        assert(std::strcmp(read_back, "Scarlett 42") == 0);
        assert(HLE_ftell(fp) == 11);
        assert(HLE_fclose(fp) == 0);

        GuestStat64 st64{};
        assert(HLE__wstat64(u"T:\\stage22_io.txt", &st64) == 0);
        assert(st64.st_size == 11);
        assert(HLE_remove("T:\\stage22_io.txt") == 0);
        std::filesystem::remove_all(stage22_pkg, s22_ec);

        char scan_word[16]{};
        int32_t scan_num = 0;
        const uint64_t scan_args[2] = {
            reinterpret_cast<uint64_t>(scan_word),
            reinterpret_cast<uint64_t>(&scan_num)
        };
        assert(HLE___stdio_common_vsscanf(0ULL, read_back, 32U, "%15s %d", nullptr, scan_args) == 2);
        assert(std::strcmp(scan_word, "Scarlett") == 0 && scan_num == 42);

        // 6. MSVCP140.dll locale / _Lockit / facet _Getcat
        const HMODULE msvcp_mod = HLE_LoadLibraryExW(u"MSVCP140.dll", nullptr, 0U);
        auto* pfn_loc_init = reinterpret_cast<void*(SCARLETT_MS_ABI*)(bool)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?_Init@locale@std@@CAPEAV_Locimp@12@_N@Z"));
        auto* pfn_classic = reinterpret_cast<const void*(SCARLETT_MS_ABI*)()>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?classic@locale@std@@SAAEBV12@XZ"));
        auto* pfn_lockit_ctor = reinterpret_cast<void*(SCARLETT_MS_ABI*)(void*, int)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "??0_Lockit@std@@QEAA@H@Z"));
        auto* pfn_lockit_dtor = reinterpret_cast<void(SCARLETT_MS_ABI*)(void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "??1_Lockit@std@@QEAA@XZ"));
        auto* pfn_ctype_getcat = reinterpret_cast<size_t(SCARLETT_MS_ABI*)(const void**, const void*)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(msvcp_mod, "?_Getcat@?$ctype@_W@std@@SA_KPEAPEBVfacet@locale@2@PEBV42@@Z"));
        assert(pfn_loc_init && pfn_classic && pfn_lockit_ctor && pfn_lockit_dtor && pfn_ctype_getcat);
        assert(pfn_loc_init(true) != nullptr);
        assert(pfn_classic() != nullptr);
        uint8_t lockit_obj[16]{};
        assert(pfn_lockit_ctor(lockit_obj, 2) == lockit_obj);
        pfn_lockit_dtor(lockit_obj);
        const void* facet_ptr = nullptr;
        assert(pfn_ctype_getcat(&facet_ptr, pfn_classic()) > 0U && facet_ptr != nullptr);

        std::fprintf(stdout,
                     "[TEST] Stage 22 UniversalLoader/D3D12SerializeRS/GameInput#1/DStorage/Window/Stdio/MSVCP140 (SynthMod=%p, BlobSize=%zu, Scan='%s':%d) Verified.\n\n",
                     synth_mod1, rs_blob ? 24ULL : 0ULL, scan_word, scan_num);
    }

    // =========================================================================
    // STAGE 23: xgameruntime.dll QueryApiImpl (128-slot vtable) & Condition Variables
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. Exact disassembly flow from 0x1455de003-0x1455de03b: QueryApiImpl(&guid, &riid, &iface), vtable[29], vtable[2]
        const HMODULE xgr_mod = HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        assert(xgr_mod != nullptr);

        using FnQueryApiImpl      = HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**);
        using FnInitApiImpl       = HRESULT(SCARLETT_MS_ABI*)();
        using FnInitApiImplEx     = HRESULT(SCARLETT_MS_ABI*)(const void*);
        using FnInitApiImplEx2    = HRESULT(SCARLETT_MS_ABI*)(const void*, uint32_t);
        using FnUninitApiImpl     = HRESULT(SCARLETT_MS_ABI*)();
        using FnXErrorReport      = BOOL(SCARLETT_MS_ABI*)(uint32_t, HRESULT, LPCSTR, const void*);

        auto* pfn_query_api   = reinterpret_cast<FnQueryApiImpl>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        auto* pfn_init_api    = reinterpret_cast<FnInitApiImpl>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "InitializeApiImpl"));
        auto* pfn_init_ex     = reinterpret_cast<FnInitApiImplEx>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "InitializeApiImplEx"));
        auto* pfn_init_ex2    = reinterpret_cast<FnInitApiImplEx2>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "InitializeApiImplEx2"));
        auto* pfn_uninit_api  = reinterpret_cast<FnUninitApiImpl>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "UninitializeApiImpl"));
        auto* pfn_err_report  = reinterpret_cast<FnXErrorReport>(scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "XErrorReport"));
        assert(pfn_query_api && pfn_init_api && pfn_init_ex && pfn_init_ex2 && pfn_uninit_api && pfn_err_report);

        assert(pfn_init_api() == S_OK);
        assert(pfn_init_ex(nullptr) == S_OK);
        assert(pfn_init_ex2(nullptr, 1U) == S_OK);
        assert(pfn_err_report(0U, S_OK, "Stage23TelemetryPing", nullptr) == TRUE);

        constexpr GUID kApiGuid{0x12345678, 0x9ABC, 0x4DEF, {0x80, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77}};
        void* iface = nullptr;
        assert(pfn_query_api(&kApiGuid, &kApiGuid, &iface) == S_OK);
        assert(iface != nullptr);

        void* const* vtable = *reinterpret_cast<void* const* const*>(iface);
        assert(vtable != nullptr);
        auto* pfn_qi      = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, const GUID*, void**)>(vtable[0]);
        auto* pfn_addref  = reinterpret_cast<ULONG(SCARLETT_MS_ABI*)(void*)>(vtable[1]);
        auto* pfn_release = reinterpret_cast<ULONG(SCARLETT_MS_ABI*)(void*)>(vtable[2]);
        auto* pfn_slot29  = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, uint64_t)>(vtable[29]); // +0xE8
        auto* pfn_slot127 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*)>(vtable[127]);          // +0x3F8
        void* qi_out = nullptr;
        assert(pfn_qi(iface, &kApiGuid, &qi_out) == S_OK && qi_out == iface);
        assert(pfn_addref(iface) == 2U);
        const HRESULT hr_slot29 = pfn_slot29(iface, 0ULL);
        assert(hr_slot29 == S_OK);
        assert(pfn_slot127(iface) == S_OK);
        assert(pfn_release(iface) == 1U);

        assert(pfn_uninit_api() == S_OK);
        assert(pfn_uninit_api() == S_OK);
        assert(pfn_uninit_api() == S_OK);

        // 2. Win32 Condition Variables (InitializeConditionVariable, SleepConditionVariableCS, WakeAllConditionVariable, SleepConditionVariableSRW, WakeConditionVariable)
        const HMODULE synch2_mod = HLE_LoadLibraryExW(u"api-ms-win-core-synch-l1-2-0.dll", nullptr, 0U);
        assert(synch2_mod != nullptr);
        auto* pfn_init_cv   = reinterpret_cast<void(SCARLETT_MS_ABI*)(PCONDITION_VARIABLE)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch2_mod, "InitializeConditionVariable"));
        auto* pfn_sleep_cs  = reinterpret_cast<BOOL(SCARLETT_MS_ABI*)(PCONDITION_VARIABLE, LPCRITICAL_SECTION, DWORD)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch2_mod, "SleepConditionVariableCS"));
        auto* pfn_wake_one  = reinterpret_cast<void(SCARLETT_MS_ABI*)(PCONDITION_VARIABLE)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch2_mod, "WakeConditionVariable"));
        auto* pfn_wake_all  = reinterpret_cast<void(SCARLETT_MS_ABI*)(PCONDITION_VARIABLE)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch2_mod, "WakeAllConditionVariable"));
        auto* pfn_sleep_srw = reinterpret_cast<BOOL(SCARLETT_MS_ABI*)(PCONDITION_VARIABLE, SRWLOCK*, DWORD, ULONG)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(synch2_mod, "SleepConditionVariableSRW"));
        assert(pfn_init_cv && pfn_sleep_cs && pfn_wake_one && pfn_wake_all && pfn_sleep_srw);

        CRITICAL_SECTION cv_cs{};
        CONDITION_VARIABLE cv_obj{};
        HLE_InitializeCriticalSection(&cv_cs);
        pfn_init_cv(&cv_obj);

        bool ready_cs = false;
        std::thread cs_waker([&]() {
            HLE_EnterCriticalSection(&cv_cs);
            ready_cs = true;
            pfn_wake_all(&cv_obj);
            HLE_LeaveCriticalSection(&cv_cs);
        });

        HLE_EnterCriticalSection(&cv_cs);
        while (!ready_cs) {
            assert(pfn_sleep_cs(&cv_obj, &cv_cs, 2000U) == TRUE);
        }
        HLE_LeaveCriticalSection(&cv_cs);
        cs_waker.join();
        HLE_DeleteCriticalSection(&cv_cs);

        SRWLOCK srw{};
        CONDITION_VARIABLE cv_srw{};
        pfn_init_cv(&cv_srw);
        bool ready_srw = false;
        std::thread srw_waker([&]() {
            HLE_AcquireSRWLockExclusive(&srw);
            ready_srw = true;
            pfn_wake_one(&cv_srw);
            HLE_ReleaseSRWLockExclusive(&srw);
        });
        HLE_AcquireSRWLockExclusive(&srw);
        while (!ready_srw) {
            assert(pfn_sleep_srw(&cv_srw, &srw, 2000U, 0U) == TRUE);
        }
        HLE_ReleaseSRWLockExclusive(&srw);
        srw_waker.join();

        (void)hr_slot29;
        std::fprintf(stdout,
                     "[TEST] Stage 23 QueryApiImpl (Vtbl[29]=0x%08X, Release=1) & CondVar (CS+SRW) Verified.\n\n",
                     static_cast<unsigned>(hr_slot29));
    }

    // =========================================================================
    // STAGE 24: Lazy Demand-Paged VMEM (4 GB MEM_RESERVE) & Commit Budget Guard
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        const uint64_t commit_before = QueryHostCommittedBytes();

        // 1. Reserve 4 GB lazily via MAP_NORESERVE (zero commit budget consumed)
        constexpr size_t kFourGb = 4ULL * 1024ULL * 1024ULL * 1024ULL;
        void* reserve_4gb = HLE_XMemVirtualAlloc(nullptr, kFourGb, MEM_RESERVE, PAGE_NOACCESS);
        assert(reserve_4gb != nullptr);
        assert(QueryHostCommittedBytes() == commit_before);

        // 2. Commit a 64 KB sub-range inside the 4 GB reservation & verify read/write
        void* sub_commit = HLE_XMemVirtualAlloc(
            static_cast<uint8_t*>(reserve_4gb) + 0x100000ULL,
            0x10000U,
            MEM_COMMIT,
            PAGE_READWRITE);
        assert(sub_commit != nullptr);
        assert(QueryHostCommittedBytes() == commit_before + 0x10000ULL);
        auto* words = static_cast<volatile uint32_t*>(sub_commit);
        words[0] = 0xCAFE2026U;
        assert(words[0] == 0xCAFE2026U);
        assert(HLE_VirtualFree(reserve_4gb, 0U, MEM_RELEASE) == TRUE);

        // 3. Enforce SCARLETT_MAX_COMMIT_MB cap cleanly without Linux OOM
        assert(::setenv("SCARLETT_MAX_COMMIT_MB", "64", 1) == 0);
        assert(GetMaxCommitBudgetBytes() == 64ULL * 1024ULL * 1024ULL);
        void* rejected_va = HLE_VirtualAlloc(
            nullptr, 128ULL * 1024ULL * 1024ULL, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        assert(rejected_va == nullptr);
        assert(HLE_GetLastError() == 8U); // ERROR_NOT_ENOUGH_MEMORY
        std::vector<ULONG_PTR> rejected_phys(2048U, 0ULL);
        assert(HLE_XMemAllocatePhysicalPages(0x10000U, rejected_phys.size(), rejected_phys.data(), 0U) == E_OUTOFMEMORY);
        assert(::unsetenv("SCARLETT_MAX_COMMIT_MB") == 0);
        (void)rejected_va;
        (void)commit_before;

        std::fprintf(stdout,
                     "[TEST] Stage 24 Lazy VMEM (4GB Reserve @ %p, 64KB SubCommit, SCARLETT_MAX_COMMIT_MB=64 Reject) Verified.\n\n",
                     reserve_4gb);
    }

    // =========================================================================
    // STAGE 25: rpcrt4.dll!UuidCreate, QueryApiImpl Slot[28] Tracing & int3 RIP-1
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. rpcrt4.dll!UuidCreate via GetProcAddress
        const HMODULE rpc_mod = HLE_LoadLibraryExW(u"rpcrt4.dll", nullptr, 0U);
        assert(rpc_mod != nullptr);
        using FnUuidCreate = uint32_t(SCARLETT_MS_ABI*)(GUID*);
        auto* pfn_uuid_create = reinterpret_cast<FnUuidCreate>(
            scarlett::cpu::HleMsAbi_GetProcAddress(rpc_mod, "UuidCreate"));
        assert(pfn_uuid_create != nullptr);

        GUID uid{};
        assert(pfn_uuid_create(&uid) == 0U);
        const bool non_zero = (uid.Data1 != 0U || uid.Data2 != 0U || uid.Data3 != 0U);
        assert(non_zero);
        assert((uid.Data3 & 0xF000U) == 0x4000U);
        assert((uid.Data4[0] & 0xC0U) == 0x80U);
        (void)non_zero;

        // 2. QueryApiImpl vtable[28] (+0xE0) invocation
        const HMODULE xgr_mod = HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        auto* pfn_query_api = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        assert(pfn_query_api != nullptr);
        void* iface28 = nullptr;
        assert(pfn_query_api(&uid, &uid, &iface28) == S_OK && iface28 != nullptr);
        void* const* vt28 = *reinterpret_cast<void* const* const*>(iface28);
        auto* pfn_slot28 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, uint64_t)>(vt28[28]);
        assert(pfn_slot28(iface28, 0x11223344ULL) == S_OK);
        assert(pfn_slot28(iface28, 0x55667788ULL) == S_OK);

        // 3. Exact SIGTRAP int3 RIP-1 reporting (int3 at +0x10 inside fake image)
        void* trap_page = HLE_VirtualAlloc(nullptr, 4096U, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
        assert(trap_page != nullptr);
        auto* code = static_cast<uint8_t*>(trap_page);
        std::memset(code, 0x90, 64U); // NOP sled
        code[0x10] = 0xCCU;           // int3 at exact RVA +0x10
        code[0x11] = 0xC3U;           // ret

        int pipe_fds[2]{-1, -1};
        assert(::pipe(pipe_fds) == 0);
        const pid_t child = ::fork();
        assert(child >= 0);
        if (child == 0) {
            ::close(pipe_fds[0]);
            ::dup2(pipe_fds[1], STDERR_FILENO);
            ::close(pipe_fds[1]);
            scarlett::cpu::SetActiveGuestImageBase(reinterpret_cast<uint64_t>(trap_page), 4096U);
            scarlett::cpu::InstallGuestFaultHandlers();
            using FnTrap = void(*)();
            reinterpret_cast<FnTrap>(code + 0x10)();
            std::_Exit(0);
        }
        ::close(pipe_fds[1]);
        std::string diag;
        char buf[512]{};
        for (;;) {
            const ssize_t n = ::read(pipe_fds[0], buf, sizeof(buf));
            if (n <= 0) break;
            diag.append(buf, static_cast<size_t>(n));
        }
        ::close(pipe_fds[0]);
        int status = 0;
        assert(::waitpid(child, &status, 0) == child);
        assert(WIFEXITED(status) && WEXITSTATUS(status) == (128 + SIGTRAP));
        assert(diag.find("SIGTRAP") != std::string::npos);
        assert(diag.find("(RVA +0x0000000000000010)") != std::string::npos);
        assert(HLE_VirtualFree(trap_page, 0U, MEM_RELEASE) == TRUE);

        std::fprintf(stdout,
                     "[TEST] Stage 25 UuidCreate/QueryApiVtbl[28]/SIGTRAP-RIP-1 (UuidData1=0x%08X, RVA=+0x10) Verified.\n\n",
                     uid.Data1);
    }

    // =========================================================================
    // STAGE 26: QueryApiImpl Out-Parameter Population (XTaskQueue Slot=12 & System Slot=15)
    // =========================================================================
    {
        const HMODULE xgr_mod = scarlett::kernelx::HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        auto* pfn_query_api = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        assert(pfn_query_api != nullptr);

        // 1. GDK XTaskQueue {073B7DCB-1FCF-4030-94BE-E3C9EB623428} vtable[12] (+0x60 = XTaskQueueCreate)
        constexpr GUID kTaskQueueApiGuid{0x073B7DCB, 0x1FCF, 0x4030, {0x94, 0xBE, 0xE3, 0xC9, 0xEB, 0x62, 0x34, 0x28}};
        void* tq_iface = nullptr;
        assert(pfn_query_api(&kTaskQueueApiGuid, &kTaskQueueApiGuid, &tq_iface) == S_OK && tq_iface != nullptr);
        void* const* tq_vt = *reinterpret_cast<void* const* const*>(tq_iface);
        auto* pfn_tq_create = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, uint32_t, uint32_t, scarlett::xgr::XTaskQueueHandle*)>(
            tq_vt[12]);
        scarlett::xgr::XTaskQueueHandle q_out = nullptr;
        const HRESULT hr_tq = pfn_tq_create(tq_iface, 0U, 0U, &q_out);
        assert(hr_tq == S_OK);
        assert(q_out != nullptr && q_out->magic == 0x514B5354U);
        scarlett::xgr::HLE_XTaskQueueCloseHandle(q_out);

        // 2. GDK {37E56907-2F10-41E8-B72F-36EDB185331A} / {BF2346B2-39AF-4658-B5EA-44713C7E83B3} vtable[15] (+0x78)
        constexpr GUID kSysApiGuid{0x37E56907, 0x2F10, 0x41E8, {0xB7, 0x2F, 0x36, 0xED, 0xB1, 0x85, 0x33, 0x1A}};
        constexpr GUID kSysApiRiid{0xBF2346B2, 0x39AF, 0x4658, {0xB5, 0xEA, 0x44, 0x71, 0x3C, 0x7E, 0x83, 0xB3}};
        void* sys_iface = nullptr;
        assert(pfn_query_api(&kSysApiGuid, &kSysApiRiid, &sys_iface) == S_OK && sys_iface != nullptr);
        void* const* sys_vt = *reinterpret_cast<void* const* const*>(sys_iface);
        auto* pfn_sys_slot15 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, uint64_t*, size_t, uint64_t*)>(sys_vt[15]);
        alignas(8) uint64_t out_handle_buf[4]{};
        uint64_t& out_handle = out_handle_buf[0];
        const HRESULT hr_sys15 = pfn_sys_slot15(sys_iface, &out_handle, 0U, nullptr);
        assert(hr_sys15 == S_OK);
        assert(out_handle == 0x000000010000100FULL);
        (void)hr_tq;
        (void)hr_sys15;

        std::fprintf(stdout,
                     "[TEST] Stage 26 QueryApiImpl Out-Params (Queue=%p, SysSlot15=0x%012llX) Verified.\n\n",
                     static_cast<void*>(q_out),
                     static_cast<unsigned long long>(out_handle));
    }

    // =========================================================================
    // STAGE 27: 64 GB Default Commit Cap & String-Buffer Safe Detection in Slot=15
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. Default commit budget == 64 GB and multi-GB + 0x20003000 allocations succeed lazily
        assert(GetMaxCommitBudgetBytes() == 65536ULL * 1024ULL * 1024ULL);
        void* heap_multi_gb = HLE_XMemVirtualAlloc(
            nullptr, 5ULL * 1024ULL * 1024ULL * 1024ULL, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        assert(heap_multi_gb != nullptr);
        volatile uint32_t* p_gb = static_cast<volatile uint32_t*>(heap_multi_gb);
        *p_gb = 0x51525354U;
        assert(*p_gb == 0x51525354U);

        void* heap_xmem_flag = HLE_XMemVirtualAlloc(nullptr, 0x20003000ULL, MEM_COMMIT | MEM_RESERVE, 0x183U);
        assert(heap_xmem_flag != nullptr);
        volatile uint32_t* p_xf = static_cast<volatile uint32_t*>(heap_xmem_flag);
        *p_xf = 0x1234ABCDU;
        assert(*p_xf == 0x1234ABCDU);

        assert(HLE_VirtualFree(heap_xmem_flag, 0U, MEM_RELEASE) == TRUE);
        assert(HLE_VirtualFree(heap_multi_gb, 0U, MEM_RELEASE) == TRUE);

        // 2. Non-stack XSystem Slot=16 string buffer detection (non-stack dst + out length)
        const HMODULE xgr_mod = HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        auto* pfn_query_api = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        assert(pfn_query_api != nullptr);

        constexpr GUID kSysApiGuid{0x37E56907, 0x2F10, 0x41E8, {0xB7, 0x2F, 0x36, 0xED, 0xB1, 0x85, 0x33, 0x1A}};
        constexpr GUID kSysApiRiid{0xBF2346B2, 0x39AF, 0x4658, {0xB5, 0xEA, 0x44, 0x71, 0x3C, 0x7E, 0x83, 0xB3}};
        void* sys_iface = nullptr;
        assert(pfn_query_api(&kSysApiGuid, &kSysApiRiid, &sys_iface) == S_OK && sys_iface != nullptr);
        void* const* sys_vt = *reinterpret_cast<void* const* const*>(sys_iface);
        auto* pfn_sys_str = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, char*, size_t, size_t*)>(sys_vt[16]);

        static char id_buf[0x31]{};
        std::memset(id_buf, 0, sizeof(id_buf));
        size_t id_used = 0U;
        assert(reinterpret_cast<uintptr_t>(id_buf) < 0x700000000000ULL);
        const HRESULT hr_str = pfn_sys_str(sys_iface, id_buf, sizeof(id_buf), &id_used);
        assert(hr_str == S_OK);
        assert(id_used > 0U && id_used <= sizeof(id_buf));
        assert(std::strcmp(id_buf, "00000000.00000000.00000000.00000000.00") == 0);
        (void)hr_str;

        // 2b. {37E56907-2F10-41E8-B72F-36EDB185331A} Slot=15 out-struct / availability flag check
        auto* pfn_sys_struct = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, void*, uint64_t, uint64_t)>(sys_vt[15]);
        alignas(16) uint8_t sys_struct_buf[32]{};
        const HRESULT hr_struct = pfn_sys_struct(sys_iface, sys_struct_buf, 0ULL, 0ULL);
        assert(hr_struct == S_OK);
        uint64_t struct_qword0 = 0ULL;
        std::memcpy(&struct_qword0, sys_struct_buf, sizeof(struct_qword0));
        assert(struct_qword0 == 0x000000010000100FULL);
        assert(sys_struct_buf[0x0CU] == 1U);
        (void)hr_struct;

        // 3. Resumable SIGTRAP (int3) continuation & >64-repeat infinite-trap guard
        // Case A: int3 followed by `mov eax, 42; ret` resumes cleanly under SCARLETT_CONTINUE_ON_TRAP=1
        std::fflush(nullptr);
        int resume_pipe[2]{-1, -1};
        assert(::pipe(resume_pipe) == 0);
        const pid_t resume_pid = ::fork();
        assert(resume_pid >= 0);
        if (resume_pid == 0) {
            ::close(resume_pipe[0]);
            ::dup2(resume_pipe[1], STDERR_FILENO);
            ::close(resume_pipe[1]);
            void* stub = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (stub == MAP_FAILED) ::_exit(200);
            // int3; mov eax, 42; ret
            const uint8_t code[7] = {0xCCU, 0xB8U, 0x2AU, 0x00U, 0x00U, 0x00U, 0xC3U};
            std::memcpy(stub, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_TRAP", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const int rc = reinterpret_cast<int (*)()>(stub)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(stub, 4096U);
            ::_exit(rc);
        }
        ::close(resume_pipe[1]);
        std::string resume_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(resume_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                resume_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(resume_pipe[0]);
        int resume_status = 0;
        assert(::waitpid(resume_pid, &resume_status, 0) == resume_pid);
        assert(WIFEXITED(resume_status) && WEXITSTATUS(resume_status) == 42);
        assert(resume_log.find("[GUEST_TRAP] Resuming past int3") != std::string::npos);

        // Case B: Tight loop hitting identical RIP > 64 times aborts with 128 + SIGTRAP
        std::fflush(nullptr);
        int guard_pipe[2]{-1, -1};
        assert(::pipe(guard_pipe) == 0);
        const pid_t guard_pid = ::fork();
        assert(guard_pid >= 0);
        if (guard_pid == 0) {
            ::close(guard_pipe[0]);
            ::dup2(guard_pipe[1], STDERR_FILENO);
            ::close(guard_pipe[1]);
            void* loop_stub = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (loop_stub == MAP_FAILED) ::_exit(201);
            // int3; jmp $-3
            const uint8_t loop_code[3] = {0xCCU, 0xEBU, 0xFDU};
            std::memcpy(loop_stub, loop_code, sizeof(loop_code));
            ::setenv("SCARLETT_CONTINUE_ON_TRAP", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            reinterpret_cast<void (*)()>(loop_stub)();
            ::_exit(0);
        }
        ::close(guard_pipe[1]);
        std::string guard_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(guard_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                guard_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(guard_pipe[0]);
        int guard_status = 0;
        assert(::waitpid(guard_pid, &guard_status, 0) == guard_pid);
        assert(WIFEXITED(guard_status) && WEXITSTATUS(guard_status) == (128 + SIGTRAP));
        assert(guard_log.find("TrapGuard") != std::string::npos);

        // 4. Null-page SIGSEGV continuation, retq unwind & 64-repeat guard
        // Case C: Real CPU null-call + null-deref resume cleanly under SetGuestTrapContinuationEnabled(true)
        std::fflush(nullptr);
        int segv_ok_pipe[2]{-1, -1};
        assert(::pipe(segv_ok_pipe) == 0);
        const pid_t segv_ok_pid = ::fork();
        assert(segv_ok_pid >= 0);
        if (segv_ok_pid == 0) {
            ::close(segv_ok_pipe[0]);
            ::dup2(segv_ok_pipe[1], STDERR_FILENO);
            ::close(segv_ok_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(202);
            auto* base = static_cast<uint8_t*>(mem);
            // Stub 1 at +0: xor eax, eax; call rax; mov eax, 21; ret
            const uint8_t stub1[10] = {0x31U, 0xC0U, 0xFFU, 0xD0U, 0xB8U, 0x15U, 0x00U, 0x00U, 0x00U, 0xC3U};
            // Stub 2 at +64: xor eax, eax; mov (%rax), %eax; add eax, 34; ret
            const uint8_t stub2[8]  = {0x31U, 0xC0U, 0x8BU, 0x00U, 0x83U, 0xC0U, 0x22U, 0xC3U};
            std::memcpy(base, stub1, sizeof(stub1));
            std::memcpy(base + 64, stub2, sizeof(stub2));

            scarlett::cpu::SetGuestTrapContinuationEnabled(true);
            scarlett::cpu::InstallGuestFaultHandlers();
            const int r1 = reinterpret_cast<int (*)()>(base)();
            const int r2 = reinterpret_cast<int (*)()>(base + 64)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            scarlett::cpu::SetGuestTrapContinuationEnabled(false);
            ::munmap(mem, 4096U);
            ::_exit((r1 == 21 && r2 == 34) ? 55 : 203);
        }
        ::close(segv_ok_pipe[1]);
        std::string segv_ok_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(segv_ok_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                segv_ok_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(segv_ok_pipe[0]);
        int segv_ok_status = 0;
        assert(::waitpid(segv_ok_pid, &segv_ok_status, 0) == segv_ok_pid);
        assert(WIFEXITED(segv_ok_status) && WEXITSTATUS(segv_ok_status) == 55);
        assert(segv_ok_log.find("[GUEST_SEGV_SKIP]") != std::string::npos);

        // Case D: retq (0xC3) stack-unwind path pops [RSP] into RIP and sets RAX = 0
        std::fflush(nullptr);
        int retq_pipe[2]{-1, -1};
        assert(::pipe(retq_pipe) == 0);
        const pid_t retq_pid = ::fork();
        assert(retq_pid >= 0);
        if (retq_pid == 0) {
            ::close(retq_pipe[0]);
            ::dup2(retq_pipe[1], STDERR_FILENO);
            ::close(retq_pipe[1]);
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            struct sigaction cur_sa{};
            if (::sigaction(SIGSEGV, nullptr, &cur_sa) != 0 || !cur_sa.sa_sigaction) ::_exit(204);
            void* exec_target = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (exec_target == MAP_FAILED) ::_exit(212);
            const uint64_t expected_ret = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(exec_target));
            uint8_t retq_insn = 0xC3U;
            uint64_t fake_stack[2] = {expected_ret, 0ULL};
            siginfo_t fake_si{};
            fake_si.si_signo = SIGSEGV;
            fake_si.si_code  = SEGV_MAPERR;
            fake_si.si_addr  = nullptr;
            ucontext_t fake_uc{};
            fake_uc.uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(&retq_insn));
            fake_uc.uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(&fake_stack[0]));
            fake_uc.uc_mcontext.gregs[REG_RAX] = 99;
            cur_sa.sa_sigaction(SIGSEGV, &fake_si, &fake_uc);
            const bool ok =
                static_cast<uint64_t>(fake_uc.uc_mcontext.gregs[REG_RIP]) == expected_ret &&
                static_cast<uint64_t>(fake_uc.uc_mcontext.gregs[REG_RSP]) ==
                    reinterpret_cast<uintptr_t>(&fake_stack[1]) &&
                fake_uc.uc_mcontext.gregs[REG_RAX] == 0;
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(exec_target, 4096U);
            ::_exit(ok ? 0 : 205);
        }
        ::close(retq_pipe[1]);
        {
            char chunk[256]{};
            while (::read(retq_pipe[0], chunk, sizeof(chunk)) > 0) {}
        }
        ::close(retq_pipe[0]);
        int retq_status = 0;
        assert(::waitpid(retq_pid, &retq_status, 0) == retq_pid);
        assert(WIFEXITED(retq_status) && WEXITSTATUS(retq_status) == 0);

        // Case E: >64 SIGSEGV hits at identical RIP triggers SegvGuard and exits 128 + SIGSEGV
        std::fflush(nullptr);
        int segv_guard_pipe[2]{-1, -1};
        assert(::pipe(segv_guard_pipe) == 0);
        const pid_t segv_guard_pid = ::fork();
        assert(segv_guard_pid >= 0);
        if (segv_guard_pid == 0) {
            ::close(segv_guard_pipe[0]);
            ::dup2(segv_guard_pipe[1], STDERR_FILENO);
            ::close(segv_guard_pipe[1]);
            void* loop_mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                    MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (loop_mem == MAP_FAILED) ::_exit(206);
            // xor eax, eax; mov (%rax), %eax; jmp $-4 (loops to mov (%rax), %eax)
            const uint8_t loop_code[6] = {0x31U, 0xC0U, 0x8BU, 0x00U, 0xEBU, 0xFCU};
            std::memcpy(loop_mem, loop_code, sizeof(loop_code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            reinterpret_cast<void (*)()>(loop_mem)();
            ::_exit(0);
        }
        ::close(segv_guard_pipe[1]);
        std::string segv_guard_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(segv_guard_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                segv_guard_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(segv_guard_pipe[0]);
        int segv_guard_status = 0;
        assert(::waitpid(segv_guard_pid, &segv_guard_status, 0) == segv_guard_pid);
        assert(WIFEXITED(segv_guard_status) && WEXITSTATUS(segv_guard_status) == (128 + SIGSEGV));
        assert(segv_guard_log.find("SegvGuard") != std::string::npos);

        // Case F: Zero return address on retq (0xC3) + worker-thread SIGSEGV recovery + unmapped RSP guard
        std::fflush(nullptr);
        int zret_pipe[2]{-1, -1};
        assert(::pipe(zret_pipe) == 0);
        const pid_t zret_pid = ::fork();
        assert(zret_pid >= 0);
        if (zret_pid == 0) {
            ::close(zret_pipe[0]);
            ::dup2(zret_pipe[1], STDERR_FILENO);
            ::close(zret_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(207);
            auto* base = static_cast<uint8_t*>(mem);
            // +0: pushq $0; pushq $0; retq (pops 0 into RIP=0 while [RSP] is also 0)
            const uint8_t zret_callee[5] = {0x6AU, 0x00U, 0x6AU, 0x00U, 0xC3U};
            // +16: callq -21; mov eax, 88; ret
            const uint8_t zret_caller[11] = {
                0xE8U, 0xEBU, 0xFFU, 0xFFU, 0xFFU, 0xB8U, 0x58U, 0x00U, 0x00U, 0x00U, 0xC3U};
            std::memcpy(base, zret_callee, sizeof(zret_callee));
            std::memcpy(base + 16, zret_caller, sizeof(zret_caller));

            scarlett::cpu::SetGuestTrapContinuationEnabled(true);
            scarlett::cpu::InstallGuestFaultHandlers();

            // Verify retq (0xC3) skips leading 0 slot on stack
            struct sigaction cur_sa{};
            if (::sigaction(SIGSEGV, nullptr, &cur_sa) != 0 || !cur_sa.sa_sigaction) ::_exit(208);
            const uint64_t expected_zret_target = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(base + 16));
            uint8_t retq_insn = 0xC3U;
            uint64_t zero_ret_stack[2] = {0ULL, expected_zret_target};
            siginfo_t fake_si{};
            fake_si.si_signo = SIGSEGV;
            fake_si.si_code  = SEGV_MAPERR;
            fake_si.si_addr  = nullptr;
            ucontext_t fake_uc{};
            fake_uc.uc_mcontext.gregs[REG_RIP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(&retq_insn));
            fake_uc.uc_mcontext.gregs[REG_RSP] = static_cast<greg_t>(reinterpret_cast<uintptr_t>(&zero_ret_stack[0]));
            cur_sa.sa_sigaction(SIGSEGV, &fake_si, &fake_uc);
            const bool retq_zero_ok =
                static_cast<uint64_t>(fake_uc.uc_mcontext.gregs[REG_RIP]) == expected_zret_target &&
                static_cast<uint64_t>(fake_uc.uc_mcontext.gregs[REG_RSP]) ==
                    reinterpret_cast<uintptr_t>(&zero_ret_stack[2]);

            // Execute push 0; push 0; retq unwind on a spawned worker std::thread
            std::atomic<int> worker_rc{0};
            std::thread worker([&]() {
                worker_rc.store(reinterpret_cast<int (*)()>(base + 16)(), std::memory_order_release);
            });
            worker.join();

            scarlett::cpu::UninstallGuestFaultHandlers();
            scarlett::cpu::SetGuestTrapContinuationEnabled(false);
            ::munmap(mem, 4096U);
            ::_exit((retq_zero_ok && worker_rc.load(std::memory_order_acquire) == 88) ? 88 : 209);
        }
        ::close(zret_pipe[1]);
        std::string zret_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(zret_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                zret_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(zret_pipe[0]);
        int zret_status = 0;
        assert(::waitpid(zret_pid, &zret_status, 0) == zret_pid);
        assert(WIFEXITED(zret_status) && WEXITSTATUS(zret_status) == 88);
        assert(zret_log.find("[GUEST_SEGV_SKIP]") != std::string::npos);

        // Case G: RIP == 0 with RSP == 0 terminates cleanly with SegvRecover diagnostic
        std::fflush(nullptr);
        int unmapped_pipe[2]{-1, -1};
        assert(::pipe(unmapped_pipe) == 0);
        const pid_t unmapped_pid = ::fork();
        assert(unmapped_pid >= 0);
        if (unmapped_pid == 0) {
            ::close(unmapped_pipe[0]);
            ::dup2(unmapped_pipe[1], STDERR_FILENO);
            ::close(unmapped_pipe[1]);
            scarlett::cpu::SetGuestTrapContinuationEnabled(true);
            scarlett::cpu::InstallGuestFaultHandlers();
            struct sigaction cur_sa{};
            if (::sigaction(SIGSEGV, nullptr, &cur_sa) != 0 || !cur_sa.sa_sigaction) ::_exit(210);
            siginfo_t fake_si{};
            fake_si.si_signo = SIGSEGV;
            fake_si.si_code  = SEGV_MAPERR;
            fake_si.si_addr  = nullptr;
            ucontext_t fake_uc{};
            fake_uc.uc_mcontext.gregs[REG_RIP] = 0;
            fake_uc.uc_mcontext.gregs[REG_RSP] = 0;
            cur_sa.sa_sigaction(SIGSEGV, &fake_si, &fake_uc);
            ::_exit(0);
        }
        ::close(unmapped_pipe[1]);
        std::string unmapped_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(unmapped_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                unmapped_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(unmapped_pipe[0]);
        int unmapped_status = 0;
        assert(::waitpid(unmapped_pid, &unmapped_status, 0) == unmapped_pid);
        assert(WIFEXITED(unmapped_status) && WEXITSTATUS(unmapped_status) == (128 + SIGSEGV));
        assert(unmapped_log.find("SegvRecover:") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 27 64GB-CommitCap, QueryApiImpl StringBuf (CapMB=65536, Id='%s', Used=%zu) & SIGTRAP/SIGSEGV Resume/Guard Verified.\n\n",
                     id_buf, id_used);
    }

    // =========================================================================
    // STAGE 28: Slot=15 Stack-Safe 16B Struct Guard & SEGV_ACCERR Non-Exec Unwind
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. Slot=15 strictly writes 16 bytes even with stale R8=0x31 and preserves stack canary @ +0x18
        const HMODULE xgr_mod = HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        auto* pfn_query_api = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        assert(pfn_query_api != nullptr);

        constexpr GUID kSysApiGuid{0x37E56907, 0x2F10, 0x41E8, {0xB7, 0x2F, 0x36, 0xED, 0xB1, 0x85, 0x33, 0x1A}};
        constexpr GUID kSysApiRiid{0xBF2346B2, 0x39AF, 0x4658, {0xB5, 0xEA, 0x44, 0x71, 0x3C, 0x7E, 0x83, 0xB3}};
        void* sys_iface = nullptr;
        assert(pfn_query_api(&kSysApiGuid, &kSysApiRiid, &sys_iface) == S_OK && sys_iface != nullptr);
        void* const* sys_vt = *reinterpret_cast<void* const* const*>(sys_iface);
        auto* pfn_slot15_stale = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, void*, uint64_t, uint64_t)>(sys_vt[15]);

        alignas(16) uint8_t stack_frame[48]{};
        std::memset(stack_frame + 16, 0xA5, 32);
        const HRESULT hr15 = pfn_slot15_stale(
            sys_iface, stack_frame, 0x31ULL, reinterpret_cast<uintptr_t>(stack_frame + 24));
        assert(hr15 == S_OK);
        uint64_t v0 = 0ULL;
        std::memcpy(&v0, stack_frame, sizeof(v0));
        assert(v0 == 0x000000010000100FULL);
        assert(stack_frame[0x0CU] == 1U);
        for (size_t k = 16U; k < sizeof(stack_frame); ++k) {
            assert(stack_frame[k] == 0xA5U);
        }
        (void)hr15;

        // Audit check: another XSystem slot must NOT write >16B string onto host stack even when a2=0x31
        auto* pfn_slot16_stack = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, void*, uint64_t, void*)>(sys_vt[16]);
        alignas(16) uint8_t stack_str[48]{};
        std::memset(stack_str + 16, 0x5AU, 32);
        size_t dummy_used = 0U;
        assert(reinterpret_cast<uintptr_t>(stack_str) >= 0x700000000000ULL);
        assert(pfn_slot16_stack(sys_iface, stack_str, 0x31ULL, &dummy_used) == S_OK);
        for (size_t k = 16U; k < sizeof(stack_str); ++k) {
            assert(stack_str[k] == 0x5AU);
        }

        // 2. SEGV_ACCERR non-executable RIP recovery skips rw-p stack data ptr and unwinds to exec return
        std::fflush(nullptr);
        int accerr_pipe[2]{-1, -1};
        assert(::pipe(accerr_pipe) == 0);
        const pid_t accerr_pid = ::fork();
        assert(accerr_pid >= 0);
        if (accerr_pid == 0) {
            ::close(accerr_pipe[0]);
            ::dup2(accerr_pipe[1], STDERR_FILENO);
            ::close(accerr_pipe[1]);
            void* rwx_mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            void* nonexec_mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE,
                                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (rwx_mem == MAP_FAILED || nonexec_mem == MAP_FAILED) ::_exit(211);
            const uint64_t nonexec_addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(nonexec_mem));
            auto* base = static_cast<uint8_t*>(rwx_mem);
            // +0: movabsq nonexec_addr, %rax; pushq %rax (non-exec junk); jmpq *%rax (SEGV_ACCERR)
            base[0] = 0x48U;
            base[1] = 0xB8U;
            std::memcpy(base + 2, &nonexec_addr, sizeof(nonexec_addr));
            base[10] = 0x50U;
            base[11] = 0xFFU;
            base[12] = 0xE0U;
            // +32: callq -37; movl $91, %eax; retq
            const uint8_t caller_code[11] = {
                0xE8U, 0xDBU, 0xFFU, 0xFFU, 0xFFU, 0xB8U, 0x5BU, 0x00U, 0x00U, 0x00U, 0xC3U};
            std::memcpy(base + 32, caller_code, sizeof(caller_code));

            scarlett::cpu::SetGuestTrapContinuationEnabled(true);
            scarlett::cpu::InstallGuestFaultHandlers();
            const int rc = reinterpret_cast<int (*)()>(base + 32)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            scarlett::cpu::SetGuestTrapContinuationEnabled(false);
            ::munmap(nonexec_mem, 4096U);
            ::munmap(rwx_mem, 4096U);
            ::_exit(rc);
        }
        ::close(accerr_pipe[1]);
        std::string accerr_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(accerr_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                accerr_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(accerr_pipe[0]);
        int accerr_status = 0;
        assert(::waitpid(accerr_pid, &accerr_status, 0) == accerr_pid);
        assert(WIFEXITED(accerr_status) && WEXITSTATUS(accerr_status) == 91);
        assert(accerr_log.find("[GUEST_SEGV_SKIP]") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 28 Slot=15 16B-Struct Guard (Canary=0xA5 Intact) & SEGV_ACCERR Exec Unwind Verified.\n\n");
    }

    // =========================================================================
    // STAGE 29: 1 MB Null-Object SIGSEGV (<0x100000), Allocator Trap Heap Return & New GUIDs
    // =========================================================================
    {
        using namespace scarlett::kernelx;

        // 1. SIGSEGV recovery for Fault Addr = 0x00000000000138B0 (< 1 MB)
        std::fflush(nullptr);
        int low1mb_pipe[2]{-1, -1};
        assert(::pipe(low1mb_pipe) == 0);
        const pid_t low1mb_pid = ::fork();
        assert(low1mb_pid >= 0);
        if (low1mb_pid == 0) {
            ::close(low1mb_pipe[0]);
            ::dup2(low1mb_pipe[1], STDERR_FILENO);
            ::close(low1mb_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(214);
            // movl $0xB040, %ecx; movq $1, %r8; movq %r8, 0x8870(%rcx); movl $73, %eax; retq
            const uint8_t code[25] = {
                0xB9U, 0x40U, 0xB0U, 0x00U, 0x00U,
                0x49U, 0xC7U, 0xC0U, 0x01U, 0x00U, 0x00U, 0x00U,
                0x4CU, 0x89U, 0x81U, 0x70U, 0x88U, 0x00U, 0x00U,
                0xB8U, 0x49U, 0x00U, 0x00U, 0x00U,
                0xC3U};
            std::memcpy(mem, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const int rc = reinterpret_cast<int (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            ::_exit(rc);
        }
        ::close(low1mb_pipe[1]);
        std::string low1mb_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(low1mb_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                low1mb_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(low1mb_pipe[0]);
        int low1mb_status = 0;
        assert(::waitpid(low1mb_pid, &low1mb_status, 0) == low1mb_pid);
        assert(WIFEXITED(low1mb_status) && WEXITSTATUS(low1mb_status) == 73);
        assert(low1mb_log.find("addr=0x00000000000138B0") != std::string::npos);

        // 2. Allocator int3 trap (RCX == 0x201071C1560) returns zeroed writable buffer in RAX
        std::fflush(nullptr);
        int alloc_trap_pipe[2]{-1, -1};
        assert(::pipe(alloc_trap_pipe) == 0);
        const pid_t alloc_trap_pid = ::fork();
        assert(alloc_trap_pid >= 0);
        if (alloc_trap_pid == 0) {
            ::close(alloc_trap_pipe[0]);
            ::dup2(alloc_trap_pipe[1], STDERR_FILENO);
            ::close(alloc_trap_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(215);
            // movabsq $0x0201071C1560, %rcx; movl $0x900, %edx; int3; retq
            uint8_t code[17] = {
                0x48U, 0xB9U, 0U, 0U, 0U, 0U, 0U, 0U, 0U, 0U,
                0xBAU, 0x00U, 0x09U, 0x00U, 0x00U,
                0xCCU,
                0xC3U};
            const uint64_t rcx_magic = 0x0201071C1560ULL;
            std::memcpy(code + 2, &rcx_magic, sizeof(rcx_magic));
            std::memcpy(mem, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_TRAP", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            auto* buf = reinterpret_cast<volatile uint64_t* (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            if (!buf || buf[0] != 0ULL) ::_exit(216);
            buf[0] = 0xCAFEBABE12345678ULL;
            ::_exit(buf[0] == 0xCAFEBABE12345678ULL ? 0 : 217);
        }
        ::close(alloc_trap_pipe[1]);
        {
            char chunk[256]{};
            while (::read(alloc_trap_pipe[0], chunk, sizeof(chunk)) > 0) {}
        }
        ::close(alloc_trap_pipe[0]);
        int alloc_trap_status = 0;
        assert(::waitpid(alloc_trap_pid, &alloc_trap_status, 0) == alloc_trap_pid);
        assert(WIFEXITED(alloc_trap_status) && WEXITSTATUS(alloc_trap_status) == 0);

        // 3. QueryApiImpl handlers for {F4FAF4D4-2D04-4FCE-B3E0-474A713A3E84} Slot=4 & {01ACD177-...} Slot=33
        const HMODULE xgr_mod = HLE_LoadLibraryExW(u"xgameruntime.dll", nullptr, 0x800U);
        auto* pfn_query_api = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(const GUID*, const GUID*, void**)>(
            scarlett::cpu::HleMsAbi_GetProcAddress(xgr_mod, "QueryApiImpl"));
        assert(pfn_query_api != nullptr);

        constexpr GUID kSysIdGuid{0xF4FAF4D4, 0x2D04, 0x4FCE, {0xB3, 0xE0, 0x47, 0x4A, 0x71, 0x3A, 0x3E, 0x84}};
        void* sysid_iface = nullptr;
        assert(pfn_query_api(&kSysIdGuid, &kSysIdGuid, &sysid_iface) == S_OK && sysid_iface != nullptr);
        void* const* sysid_vt = *reinterpret_cast<void* const* const*>(sysid_iface);
        auto* pfn_slot4 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, size_t, char*, uint64_t, size_t*)>(
            sysid_vt[4]);
        char sysid_buf[0x100]{};
        size_t sysid_len = 0U;
        const HRESULT hr4 = pfn_slot4(sysid_iface, sizeof(sysid_buf), sysid_buf, 0ULL, &sysid_len);
        assert(hr4 == S_OK);
        assert(sysid_len > 1U && sysid_len <= sizeof(sysid_buf));
        assert(std::strlen(sysid_buf) + 1U == sysid_len);
        (void)hr4;

        constexpr GUID kRtObjGuid{0x01ACD177, 0x91F9, 0x4763, {0xA3, 0x8E, 0xCC, 0xBB, 0x55, 0xCE, 0x32, 0xE0}};
        void* rtobj_iface = nullptr;
        assert(pfn_query_api(&kRtObjGuid, &kRtObjGuid, &rtobj_iface) == S_OK && rtobj_iface != nullptr);
        void* const* rtobj_vt = *reinterpret_cast<void* const* const*>(rtobj_iface);
        auto* pfn_slot33 = reinterpret_cast<HRESULT(SCARLETT_MS_ABI*)(void*, uint64_t*, uint64_t, uint64_t, uint64_t*)>(
            rtobj_vt[33]);
        uint64_t rt_out1 = 0ULL;
        uint64_t rt_out4 = 0ULL;
        const HRESULT hr33 = pfn_slot33(rtobj_iface, &rt_out1, 0x1234ULL, 0x5678ULL, &rt_out4);
        assert(hr33 == S_OK);
        assert(rt_out1 != 0ULL && rt_out4 != 0ULL);
        (void)hr33;

        std::fprintf(stdout,
                     "[TEST] Stage 29 1MB-NullSegv, AllocTrap-RAX & QueryApiImpl (SysIdLen=%zu, RtOut1=0x%012llX) Verified.\n\n",
                     sysid_len, static_cast<unsigned long long>(rt_out1));
    }

    // =========================================================================
    // STAGE 30: VEX/EVEX Instruction Length Decoding, Loop Ring Guard & Log Cap
    // =========================================================================
    {
        // 1. Direct VEX/EVEX length checks via ComputeX64InsnLength
        const uint8_t vex2_vmovdqu[5] = {0xC5U, 0xFEU, 0x7FU, 0x41U, 0x20U};
        assert(scarlett::cpu::ComputeX64InsnLength(vex2_vmovdqu, sizeof(vex2_vmovdqu)) == 5U);

        const uint8_t vex3_vmovdqa[7] = {0xC4U, 0xA1U, 0x79U, 0x7FU, 0x44U, 0x11U, 0x10U};
        assert(scarlett::cpu::ComputeX64InsnLength(vex3_vmovdqa, sizeof(vex3_vmovdqa)) == 7U);

        const uint8_t evex_vmovdqu64[7] = {0x62U, 0xF1U, 0xFEU, 0x48U, 0x7FU, 0x41U, 0x01U};
        assert(scarlett::cpu::ComputeX64InsnLength(evex_vmovdqu64, sizeof(evex_vmovdqu64)) == 7U);

        const uint8_t vex3_prefixed[6] = {0x66U, 0xC4U, 0xE2U, 0x7DU, 0x58U, 0x00U};
        assert(scarlett::cpu::ComputeX64InsnLength(vex3_prefixed, sizeof(vex3_prefixed)) == 6U);

        // 2. Real 0x14489c2f..0x14489c45 loop (RCX=0x10, RDX=0x220, R10=0) completes in 2 skips
        std::fflush(nullptr);
        int vex_ok_pipe[2]{-1, -1};
        assert(::pipe(vex_ok_pipe) == 0);
        const pid_t vex_ok_pid = ::fork();
        assert(vex_ok_pid >= 0);
        if (vex_ok_pid == 0) {
            ::close(vex_ok_pipe[0]);
            ::dup2(vex_ok_pipe[1], STDERR_FILENO);
            ::close(vex_ok_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(220);
            // movl $0x10, %ecx; movl $0x220, %edx; xorl %r10d, %r10d;
            // vmovdqa %xmm0, 0x10(%rcx,%r10); addq $0x110, %r10; cmpq %r10, %rdx; jne -19;
            // movl %r10d, %eax; retq
            const uint8_t ok_code[35] = {
                0xB9U, 0x10U, 0x00U, 0x00U, 0x00U,
                0xBAU, 0x20U, 0x02U, 0x00U, 0x00U,
                0x45U, 0x31U, 0xD2U,
                0xC4U, 0xA1U, 0x79U, 0x7FU, 0x44U, 0x11U, 0x10U,
                0x49U, 0x81U, 0xC2U, 0x10U, 0x01U, 0x00U, 0x00U,
                0x4CU, 0x39U, 0xD2U,
                0x75U, 0xEDU,
                0x44U, 0x89U, 0xD0U};
            uint8_t full_code[36]{};
            std::memcpy(full_code, ok_code, sizeof(ok_code));
            full_code[35] = 0xC3U; // retq
            std::memcpy(mem, full_code, sizeof(full_code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const uint32_t final_r10 = reinterpret_cast<uint32_t (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            ::_exit(final_r10 == 0x220U ? 42 : 221);
        }
        ::close(vex_ok_pipe[1]);
        std::string vex_ok_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(vex_ok_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                vex_ok_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(vex_ok_pipe[0]);
        int vex_ok_status = 0;
        assert(::waitpid(vex_ok_pid, &vex_ok_status, 0) == vex_ok_pid);
        assert(WIFEXITED(vex_ok_status) && WEXITSTATUS(vex_ok_status) == 42);
        assert(vex_ok_log.find("[GUEST_SEGV_SKIP] Fault at RIP=") != std::string::npos);

        // 3. 4-instruction backward-branching VEX loop with zero increment stops via 16-entry ring guard (>=8 hits)
        //    and logs [GUEST_SEGV_SKIP] at most once for that unique RIP
        std::fflush(nullptr);
        int vex_loop_pipe[2]{-1, -1};
        assert(::pipe(vex_loop_pipe) == 0);
        const pid_t vex_loop_pid = ::fork();
        assert(vex_loop_pid >= 0);
        if (vex_loop_pid == 0) {
            ::close(vex_loop_pipe[0]);
            ::dup2(vex_loop_pipe[1], STDERR_FILENO);
            ::close(vex_loop_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(218);
            // +0:  xorq %rcx, %rcx
            // +3:  xorl %r10d, %r10d
            // +6:  vmovdqa %xmm0, 0x10(%rcx, %r10)   [7 bytes -> Fault Addr = 0x10]
            // +13: addq $0x0, %r10                    [4 bytes -> zero increment]
            // +17: cmpq $0x400, %r10                  [7 bytes]
            // +24: jne -20 (+6)                       [2 bytes]
            const uint8_t loop_code[26] = {
                0x48U, 0x31U, 0xC9U,
                0x45U, 0x31U, 0xD2U,
                0xC4U, 0xA1U, 0x79U, 0x7FU, 0x44U, 0x11U, 0x10U,
                0x49U, 0x83U, 0xC2U, 0x00U,
                0x49U, 0x81U, 0xFAU, 0x00U, 0x04U, 0x00U, 0x00U,
                0x75U, 0xECU};
            std::memcpy(mem, loop_code, sizeof(loop_code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            reinterpret_cast<void (*)()>(mem)();
            ::_exit(0);
        }
        ::close(vex_loop_pipe[1]);
        std::string vex_loop_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(vex_loop_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                vex_loop_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(vex_loop_pipe[0]);
        int vex_loop_status = 0;
        assert(::waitpid(vex_loop_pid, &vex_loop_status, 0) == vex_loop_pid);
        assert(WIFEXITED(vex_loop_status) && WEXITSTATUS(vex_loop_status) == (128 + SIGSEGV));
        assert(vex_loop_log.find("SegvGuard") != std::string::npos);

        size_t skip_log_count = 0U;
        size_t search_pos = 0U;
        for (;;) {
            const size_t found = vex_loop_log.find("[GUEST_SEGV_SKIP] Fault at RIP=", search_pos);
            if (found == std::string::npos) break;
            ++skip_log_count;
            search_pos = found + 1U;
        }
        assert(skip_log_count == 1U);

        // 3. >32 unique faulting RIPs emits suppression notice once
        std::fflush(nullptr);
        int sup_pipe[2]{-1, -1};
        assert(::pipe(sup_pipe) == 0);
        const pid_t sup_pid = ::fork();
        assert(sup_pid >= 0);
        if (sup_pid == 0) {
            ::close(sup_pipe[0]);
            ::dup2(sup_pipe[1], STDERR_FILENO);
            ::close(sup_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(219);
            auto* p = static_cast<uint8_t*>(mem);
            size_t pos = 0U;
            // Emit 36 distinct faulting `mov (%rax), %eax` instructions preceded by `xor eax, eax`
            for (size_t n = 0U; n < 36U; ++n) {
                p[pos++] = 0x31U; p[pos++] = 0xC0U; // xor eax, eax
                p[pos++] = 0x8BU; p[pos++] = 0x00U; // mov (%rax), %eax (unique RIP)
            }
            p[pos++] = 0xC3U; // ret
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            reinterpret_cast<void (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            ::_exit(0);
        }
        ::close(sup_pipe[1]);
        std::string sup_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(sup_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                sup_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(sup_pipe[0]);
        int sup_status = 0;
        assert(::waitpid(sup_pid, &sup_status, 0) == sup_pid);
        assert(WIFEXITED(sup_status) && WEXITSTATUS(sup_status) == 0);
        assert(sup_log.find("[GUEST_SEGV_SKIP] (further skip logs suppressed)") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 30 VEX/EVEX InsnLen, Multi-Insn Loop Guard (Logs=%zu) & Log Suppression Verified.\n\n",
                     skip_log_count);
    }

    // =========================================================================
    // STAGE 31: Negative NULL-Pointer Offset SEGV Recovery (>= 0xFFFFFFFFFFFF0000)
    // =========================================================================
    {
        const uint8_t neg_mov[7] = {0xC7U, 0x40U, 0xA0U, 0x00U, 0x00U, 0x00U, 0x00U};
        assert(scarlett::cpu::ComputeX64InsnLength(neg_mov, sizeof(neg_mov)) == 7U);

        std::fflush(nullptr);
        int neg_pipe[2]{-1, -1};
        assert(::pipe(neg_pipe) == 0);
        const pid_t neg_pid = ::fork();
        assert(neg_pid >= 0);
        if (neg_pid == 0) {
            ::close(neg_pipe[0]);
            ::dup2(neg_pipe[1], STDERR_FILENO);
            ::close(neg_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(222);
            // xor eax, eax; movl $0x0, -0x60(%rax); movl $61, %eax; retq
            const uint8_t code[15] = {
                0x31U, 0xC0U,
                0xC7U, 0x40U, 0xA0U, 0x00U, 0x00U, 0x00U, 0x00U,
                0xB8U, 0x3DU, 0x00U, 0x00U, 0x00U,
                0xC3U};
            std::memcpy(mem, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const int rc = reinterpret_cast<int (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            ::_exit(rc);
        }
        ::close(neg_pipe[1]);
        std::string neg_log;
        {
            char chunk[256]{};
            for (;;) {
                const ssize_t n = ::read(neg_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                neg_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(neg_pipe[0]);
        int neg_status = 0;
        assert(::waitpid(neg_pid, &neg_status, 0) == neg_pid);
        assert(WIFEXITED(neg_status) && WEXITSTATUS(neg_status) == 61);
        assert(neg_log.find("addr=0xFFFFFFFFFFFFFFA0") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 31 Negative-NULL SEGV Recovery (addr=0xFFFFFFFFFFFFFFA0, Len=7) Verified.\n\n");
    }

    // =========================================================================
    // STAGE 32: (RIP, FaultAddr) Pair Ring Guard & RAGE Aligned Allocator Hook
    // =========================================================================
    {
        // 1. 16-iteration strided SIMD loop (addq $0x10, %rdx; cmpq $0x100, %rdx) completes cleanly
        std::fflush(nullptr);
        int stride_pipe[2]{-1, -1};
        assert(::pipe(stride_pipe) == 0);
        const pid_t stride_pid = ::fork();
        assert(stride_pid >= 0);
        if (stride_pid == 0) {
            ::close(stride_pipe[0]);
            ::dup2(stride_pipe[1], STDERR_FILENO);
            ::close(stride_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(223);
            // movl $0x3E0, %ecx; xorl %edx, %edx;
            // vmovdqa %xmm0, 0x10(%rcx,%rdx); addq $0x10, %rdx; cmpq $0x100, %rdx; jne -20;
            // movl %edx, %eax; retq
            const uint8_t code[30] = {
                0xB9U, 0xE0U, 0x03U, 0x00U, 0x00U,
                0x31U, 0xD2U,
                0xC4U, 0xE1U, 0x79U, 0x7FU, 0x44U, 0x11U, 0x10U,
                0x48U, 0x83U, 0xC2U, 0x10U,
                0x48U, 0x81U, 0xFAU, 0x00U, 0x01U, 0x00U, 0x00U,
                0x75U, 0xECU,
                0x89U, 0xD0U,
                0xC3U};
            std::memcpy(mem, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const uint32_t final_rdx = reinterpret_cast<uint32_t (*)()>(mem)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(mem, 4096U);
            ::_exit(final_rdx == 0x100U ? 77 : 224);
        }
        ::close(stride_pipe[1]);
        {
            char chunk[256]{};
            while (::read(stride_pipe[0], chunk, sizeof(chunk)) > 0) {}
        }
        ::close(stride_pipe[0]);
        int stride_status = 0;
        assert(::waitpid(stride_pid, &stride_status, 0) == stride_pid);
        assert(WIFEXITED(stride_status) && WEXITSTATUS(stride_status) == 77);

        // 2. Zero-stride stuck loop (addq $0x0, %rdx) repeats identical (RIP, FaultAddr) and aborts at 8 hits
        std::fflush(nullptr);
        int stuck_pipe[2]{-1, -1};
        assert(::pipe(stuck_pipe) == 0);
        const pid_t stuck_pid = ::fork();
        assert(stuck_pid >= 0);
        if (stuck_pid == 0) {
            ::close(stuck_pipe[0]);
            ::dup2(stuck_pipe[1], STDERR_FILENO);
            ::close(stuck_pipe[1]);
            void* mem = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                               MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (mem == MAP_FAILED) ::_exit(225);
            const uint8_t code[30] = {
                0xB9U, 0xE0U, 0x03U, 0x00U, 0x00U,
                0x31U, 0xD2U,
                0xC4U, 0xE1U, 0x79U, 0x7FU, 0x44U, 0x11U, 0x10U,
                0x48U, 0x83U, 0xC2U, 0x00U,
                0x48U, 0x81U, 0xFAU, 0x00U, 0x01U, 0x00U, 0x00U,
                0x75U, 0xECU,
                0x89U, 0xD0U,
                0xC3U};
            std::memcpy(mem, code, sizeof(code));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            reinterpret_cast<void (*)()>(mem)();
            ::_exit(0);
        }
        ::close(stuck_pipe[1]);
        std::string stuck_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(stuck_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                stuck_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(stuck_pipe[0]);
        int stuck_status = 0;
        assert(::waitpid(stuck_pid, &stuck_status, 0) == stuck_pid);
        assert(WIFEXITED(stuck_status) && WEXITSTATUS(stuck_status) == (128 + SIGSEGV));
        assert(stuck_log.find("SegvGuard") != std::string::npos);

        // 3. Direct aligned allocator + binary-hook patching at RVA +0x04D9C140 / +0x04D9C130
        void* direct_blk = scarlett::cpu::HleMsAbi_RageAlignedAlloc(8ULL, 0x800ULL);
        assert(direct_blk != nullptr);
        assert((reinterpret_cast<uintptr_t>(direct_blk) & 0x7ULL) == 0ULL);
        for (size_t i = 0U; i < 0x800U; ++i) {
            assert(static_cast<const uint8_t*>(direct_blk)[i] == 0U);
        }
        scarlett::cpu::HleMsAbi_RageAlignedFree(direct_blk);
        scarlett::cpu::HleMsAbi_RageAlignedFree(nullptr);

        constexpr size_t kDummyImgSize = 0x04D9D000U;
        void* dummy_img = ::mmap(nullptr, kDummyImgSize, PROT_NONE,
                                 MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        assert(dummy_img != MAP_FAILED);
        const uint64_t dummy_base = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dummy_img));
        assert(::mprotect(reinterpret_cast<void*>(dummy_base + 0x04D9C000ULL),
                          4096U, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
        const uint8_t free_sig[5] = {0xE9U, 0x1BU, 0x00U, 0x00U, 0x00U};
        const uint8_t alloc_sig[14] = {
            0x48U, 0x89U, 0xC8U, 0x48U, 0x89U, 0xD1U, 0x48U, 0x89U, 0xC2U,
            0xE9U, 0x12U, 0x00U, 0x00U, 0x00U};
        std::memcpy(reinterpret_cast<void*>(dummy_base + 0x04D9C130ULL), free_sig, sizeof(free_sig));
        std::memcpy(reinterpret_cast<void*>(dummy_base + 0x04D9C140ULL), alloc_sig, sizeof(alloc_sig));

        assert(scarlett::cpu::InstallRageAllocatorHooksIfPresent(dummy_base, kDummyImgSize));
        auto* patched_alloc = reinterpret_cast<void* (SCARLETT_MS_ABI*)(uint64_t, uint64_t)>(
            dummy_base + 0x04D9C140ULL);
        auto* patched_free = reinterpret_cast<void (SCARLETT_MS_ABI*)(void*)>(
            dummy_base + 0x04D9C130ULL);
        void* hooked_blk = patched_alloc(8ULL, 0x800ULL);
        assert(hooked_blk != nullptr);
        assert((reinterpret_cast<uintptr_t>(hooked_blk) & 0x7ULL) == 0ULL);
        for (size_t i = 0U; i < 0x800U; ++i) {
            assert(static_cast<const uint8_t*>(hooked_blk)[i] == 0U);
        }
        patched_free(hooked_blk);
        ::munmap(dummy_img, kDummyImgSize);

        std::fprintf(stdout,
                     "[TEST] Stage 32 Strided-SIMD Loop (16 Iters), Stuck-Pair Guard & RAGE Allocator Hook (Size=0x800) Verified.\n\n");
    }

    // =========================================================================
    // STAGE 34: ID3D12DeviceX Slot 26 (0xD0) MSVC Struct-Return ABI, Slot 8
    //           (0x40), 98-Slot Vtable Coverage (0x240+), & Unhandled SIGSEGV
    //           Thread Diagnostics (TID / si_code)
    // =========================================================================
    {
        std::fprintf(stdout, "[STAGE 34] Verifying ID3D12DeviceX VTable Slots 8/26/72 & Worker SIGSEGV Diagnostics...\n");

        void* raw_dev = nullptr;
        assert(scarlett::gx12::HLE_D3D12XboxCreateDevice(nullptr, nullptr, IID_IUnknown, &raw_dev) == S_OK);
        assert(raw_dev != nullptr);

        auto* dev_impl = static_cast<scarlett::gx12::XboxDeviceImpl*>(raw_dev);
        assert(dev_impl->vtbl != nullptr);
        void* const* vtbl_slots = *reinterpret_cast<void* const* const*>(raw_dev);

        // Ensure all 98 vtable slots (0..97, offsets 0x00..0x308) are populated non-null.
        for (size_t s = 0U; s < 98U; ++s) {
            assert(vtbl_slots[s] != nullptr);
        }

        // Slot 26 (offset 0xD0): GetCustomHeapProperties with MSVC x64 struct-return ABI (RCX=RetVal, RDX=This).
        using Slot26Fn = D3D12_HEAP_PROPERTIES* (SCARLETT_MS_ABI*)(
            D3D12_HEAP_PROPERTIES* RetVal, void* This, UINT nodeMask, D3D12_HEAP_TYPE heapType);
        auto slot26_fn = reinterpret_cast<Slot26Fn>(vtbl_slots[26]);
        for (uint32_t heap_type = 1U; heap_type <= 3U; ++heap_type) {
            D3D12_HEAP_PROPERTIES props{};
            std::memset(&props, 0xCC, sizeof(props));
            D3D12_HEAP_PROPERTIES* ret = slot26_fn(
                &props, raw_dev, 1U, static_cast<D3D12_HEAP_TYPE>(heap_type));
            assert(ret == &props);
            assert(props.Type == static_cast<D3D12_HEAP_TYPE>(heap_type));
            assert(props.CPUPageProperty == D3D12_CPU_PAGE_PROPERTY_UNKNOWN);
            assert(props.MemoryPoolPreference == D3D12_MEMORY_POOL_UNKNOWN);
            assert(props.CreationNodeMask == 1U);
            assert(props.VisibleNodeMask == 1U);
        }

        // Slot 8 (offset 0x40): CreateCommandQueue.
        using Slot8Fn = HRESULT (SCARLETT_MS_ABI*)(
            void* This, const D3D12_COMMAND_QUEUE_DESC* pDesc, REFIID riid, void** ppCommandQueue);
        auto slot8_fn = reinterpret_cast<Slot8Fn>(vtbl_slots[8]);
        D3D12_COMMAND_QUEUE_DESC qdesc{};
        qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        void* raw_queue = nullptr;
        assert(slot8_fn(raw_dev, &qdesc, IID_IUnknown, &raw_queue) == S_OK);
        assert(raw_queue != nullptr);
        static_cast<ID3D12CommandQueue*>(raw_queue)->Release();

        // High unimplemented Slot 72 (offset 0x240) safe fallback -> S_OK.
        using UnimplSlotFn = HRESULT (SCARLETT_MS_ABI*)(void* This);
        auto slot72_fn = reinterpret_cast<UnimplSlotFn>(vtbl_slots[72]);
        assert(slot72_fn(raw_dev) == S_OK);
        // Slot 95 (offset 0x2F8) safe fallback -> S_OK.
        auto slot95_fn = reinterpret_cast<UnimplSlotFn>(vtbl_slots[95]);
        assert(slot95_fn(raw_dev) == S_OK);

        assert(dev_impl->vtbl->Release(dev_impl) == 0UL);

        // Verify unhandled SIGSEGV on a std::thread worker prints TID and si_code and exits 139.
        int segv_pipe[2]{-1, -1};
        assert(::pipe(segv_pipe) == 0);
        const pid_t segv_pid = ::fork();
        assert(segv_pid >= 0);
        if (segv_pid == 0) {
            ::close(segv_pipe[0]);
            ::dup2(segv_pipe[1], STDERR_FILENO);
            ::close(segv_pipe[1]);
            scarlett::cpu::InstallGuestFaultHandlers();
            std::thread worker([]() {
                volatile uint64_t* unmapped_ptr = reinterpret_cast<volatile uint64_t*>(0x00007F0000DEAD00ULL);
                const uint64_t v = *unmapped_ptr;
                (void)v;
            });
            worker.join();
            ::_exit(0);
        }
        ::close(segv_pipe[1]);
        std::string segv_log;
        {
            char chunk[512]{};
            for (;;) {
                const ssize_t n = ::read(segv_pipe[0], chunk, sizeof(chunk));
                if (n <= 0) break;
                segv_log.append(chunk, static_cast<size_t>(n));
            }
        }
        ::close(segv_pipe[0]);
        int segv_status = 0;
        assert(::waitpid(segv_pid, &segv_status, 0) == segv_pid);
        assert(WIFEXITED(segv_status) && WEXITSTATUS(segv_status) == 139);
        assert(segv_log.find("[GUEST FAULT DIAGNOSTIC]") != std::string::npos);
        assert(segv_log.find("Signal     : SIGSEGV") != std::string::npos);
        assert(segv_log.find("TID        :") != std::string::npos);
        assert(segv_log.find("si_code :") != std::string::npos);

        std::fprintf(stdout,
                     "[TEST] Stage 34 ID3D12DeviceX Slots 8/26/72/95 & Worker SIGSEGV Diagnostics Verified.\n\n");
    }

    // =========================================================================
    // STAGE 35: UCRT Memory/String HLE Mapped-Range Guards (Safe No-Op on
    //           Unmapped / Null-Offset Pointers & Normal Behavior on Valid)
    // =========================================================================
    {
        std::fprintf(stdout, "[STAGE 35] Verifying UCRT Memory/String HLE Mapped-Range Validation...\n");

        alignas(16) char buf[64]{};
        std::memcpy(buf, "seed_data", 10U);
        char16_t wbuf[32]{u'A', u'B', u'\0'};

        void* const bad_ptr = reinterpret_cast<void*>(0x20ULL);
        void* const high_bad_ptr = reinterpret_cast<void*>(0xFFFFFFFFFFFFFFE0ULL);

        assert(scarlett::kernelx::HLE_memcpy(buf, bad_ptr, 0x2660U) == buf);
        assert(std::strcmp(buf, "seed_data") == 0);
        assert(scarlett::kernelx::HLE_memcpy(bad_ptr, buf, 0x2660U) == bad_ptr);
        assert(scarlett::kernelx::HLE_memcpy(buf, high_bad_ptr, 16U) == buf);
        assert(scarlett::kernelx::HLE_memmove(buf, bad_ptr, 0x2660U) == buf);
        assert(std::strcmp(buf, "seed_data") == 0);
        assert(scarlett::kernelx::HLE_memset(bad_ptr, 0, 0x2660U) == bad_ptr);
        assert(scarlett::kernelx::HLE_memcmp(buf, bad_ptr, 0x2660U) == 0);
        assert(scarlett::kernelx::HLE_strlen(static_cast<const char*>(bad_ptr)) == 0U);
        assert(scarlett::kernelx::HLE_strcpy(buf, static_cast<const char*>(bad_ptr)) == buf);
        assert(std::strcmp(buf, "seed_data") == 0);
        assert(scarlett::kernelx::HLE_strncpy(buf, static_cast<const char*>(bad_ptr), 16U) == buf);
        assert(std::strcmp(buf, "seed_data") == 0);
        assert(scarlett::kernelx::HLE_strcat(buf, static_cast<const char*>(bad_ptr)) == buf);
        assert(std::strcmp(buf, "seed_data") == 0);
        assert(scarlett::kernelx::HLE_strcpy_s(buf, sizeof(buf), static_cast<const char*>(bad_ptr)) == 22);
        assert(scarlett::kernelx::HLE_wcscat_s(wbuf, 32U, static_cast<const char16_t*>(bad_ptr)) == 22);
        assert(scarlett::kernelx::HLE_XMemTransferMemory(buf, bad_ptr, 0x2660U) == E_INVALIDARG);

        // Cross-page boundary: page 0 mapped, page 1 unmapped -> span [page0+4092, page0+4108) must no-op.
        void* two_pages = ::mmap(nullptr, 8192U, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        assert(two_pages != MAP_FAILED);
        assert(::munmap(static_cast<uint8_t*>(two_pages) + 4096U, 4096U) == 0);
        std::memcpy(static_cast<uint8_t*>(two_pages) + 4092U, "XYZ", 4U);
        std::memcpy(buf, "keep_me", 8U);
        assert(scarlett::kernelx::HLE_memcpy(buf, static_cast<uint8_t*>(two_pages) + 4092U, 16U) == buf);
        assert(std::strcmp(buf, "keep_me") == 0);
        assert(scarlett::kernelx::HLE_strlen(reinterpret_cast<const char*>(static_cast<uint8_t*>(two_pages) + 4092U)) == 3U);
        ::munmap(two_pages, 4096U);

        // Valid mapped buffer operations continue working normally.
        alignas(16) char src_valid[32] = "ScarlettValidPayload";
        assert(scarlett::kernelx::HLE_memset(buf, 0, sizeof(buf)) == buf);
        assert(scarlett::kernelx::HLE_memcpy(buf, src_valid, 21U) == buf);
        assert(scarlett::kernelx::HLE_memcmp(buf, src_valid, 21U) == 0);
        assert(scarlett::kernelx::HLE_strlen(buf) == 20U);
        assert(scarlett::kernelx::HLE_memmove(buf + 4, buf, 8U) == buf + 4);
        assert(scarlett::kernelx::HLE_strcpy(buf, "Hello") == buf);
        assert(scarlett::kernelx::HLE_strcat(buf, "World") == buf);
        assert(std::strcmp(buf, "HelloWorld") == 0);
        assert(scarlett::kernelx::HLE_strcpy_s(buf, sizeof(buf), "SafeCopy") == 0);
        assert(std::strcmp(buf, "SafeCopy") == 0);
        assert(scarlett::kernelx::HLE_strncpy(buf, "Trim", 5U) == buf);
        assert(std::strcmp(buf, "Trim") == 0);
        wbuf[0] = u'A';
        wbuf[1] = u'B';
        wbuf[2] = u'\0';
        assert(scarlett::kernelx::HLE_wcscat_s(wbuf, 32U, u"CD") == 0);
        assert(wbuf[0] == u'A' && wbuf[1] == u'B' && wbuf[2] == u'C' && wbuf[3] == u'D' && wbuf[4] == u'\0');

        std::fprintf(stdout,
                     "[TEST] Stage 35 UCRT Memory/String HLE Mapped-Range Validation Verified.\n\n");
    }

    // =========================================================================
    // STAGE 36: PE .tls Template & _Init_thread_epoch (0x80000000), Core RAGE
    //           Allocator Hook (+0x04D9C170/+0x04D9C150), & GPR Load-Zeroing
    // =========================================================================
    {
        std::fprintf(stdout, "[STAGE 36] Verifying PE .tls Template, +0x04D9C170 Allocator Hook & GPR Load Zeroing...\n");

        // 1. Default _Init_thread_epoch (INT32_MIN = 0x80000000) + .tls template propagation
        alignas(16) uint8_t mock_tls[0x1480]{};
        const uint32_t epoch_init = 0x80000000U;
        const uint64_t singleton_ptr = 0x020109DF8F50ULL;
        std::memcpy(mock_tls + 0x04, &epoch_init, sizeof(epoch_init));
        std::memcpy(mock_tls + 0x11D0, &singleton_ptr, sizeof(singleton_ptr));

        scarlett::cpu::SetActiveGuestTlsTemplate(
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(mock_tls)),
            static_cast<uint32_t>(sizeof(mock_tls)),
            0U,
            0ULL);

        scarlett::cpu::GuestThreadContext tls_ctx(arena_base + 0x0B000000ULL, &gx12_ctx);
        assert(tls_ctx.InitializeThreadEnvironment());
        const uint64_t tls_ptr_va = arena_base + 0x0B004000ULL;
        const uint64_t tls_slot0 = *reinterpret_cast<const uint64_t*>(tls_ptr_va);
        assert(tls_slot0 == arena_base + 0x0B005000ULL);
        assert(*reinterpret_cast<const uint32_t*>(tls_slot0 + 0x04ULL) == 0x80000000U);
        assert(*reinterpret_cast<const uint64_t*>(tls_slot0 + 0x11D0ULL) == 0x020109DF8F50ULL);
        scarlett::cpu::SetActiveGuestTlsTemplate(0ULL, 0U, 0U, 0ULL);

        // 2. RAGE Core Size-First Allocator (+0x04D9C170) & Free (+0x04D9C150) Hooks
        constexpr size_t kImgSize = 0x04D9D000U;
        void* img = ::mmap(nullptr, kImgSize, PROT_NONE,
                           MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        assert(img != MAP_FAILED);
        const uint64_t base = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(img));
        assert(::mprotect(reinterpret_cast<void*>(base + 0x04D9C000ULL),
                          4096U, PROT_READ | PROT_WRITE | PROT_EXEC) == 0);
        const uint8_t free_sig[5]       = {0xE9U, 0x1BU, 0x00U, 0x00U, 0x00U};
        const uint8_t alloc_sig[14]     = {
            0x48U, 0x89U, 0xC8U, 0x48U, 0x89U, 0xD1U, 0x48U, 0x89U, 0xC2U,
            0xE9U, 0x12U, 0x00U, 0x00U, 0x00U};
        const uint8_t free_core_sig[5]  = {0xE9U, 0x5BU, 0x79U, 0x26U, 0xFBU};
        const uint8_t alloc_core_sig[5] = {0xE9U, 0x9BU, 0x78U, 0x26U, 0xFBU};
        std::memcpy(reinterpret_cast<void*>(base + 0x04D9C130ULL), free_sig, sizeof(free_sig));
        std::memcpy(reinterpret_cast<void*>(base + 0x04D9C140ULL), alloc_sig, sizeof(alloc_sig));
        std::memcpy(reinterpret_cast<void*>(base + 0x04D9C150ULL), free_core_sig, sizeof(free_core_sig));
        std::memcpy(reinterpret_cast<void*>(base + 0x04D9C170ULL), alloc_core_sig, sizeof(alloc_core_sig));

        assert(scarlett::cpu::InstallRageAllocatorHooksIfPresent(base, kImgSize));
        auto* core_alloc = reinterpret_cast<void* (SCARLETT_MS_ABI*)(uint64_t size, uint64_t align)>(
            base + 0x04D9C170ULL);
        auto* core_free  = reinterpret_cast<void (SCARLETT_MS_ABI*)(void*)>(
            base + 0x04D9C150ULL);
        void* core_blk = core_alloc(0x100ULL, 0x10ULL);
        assert(core_blk != nullptr);
        assert((reinterpret_cast<uintptr_t>(core_blk) & 0xFULL) == 0ULL);
        core_free(core_blk);
        ::munmap(img, kImgSize);

        // 3. Skipped null-page GPR load zeroes actual destination GPR (RBX, R14) without clobbering RAX
        std::fflush(nullptr);
        int gpr_pipe[2]{-1, -1};
        assert(::pipe(gpr_pipe) == 0);
        const pid_t gpr_pid = ::fork();
        assert(gpr_pid >= 0);
        if (gpr_pid == 0) {
            ::close(gpr_pipe[0]);
            ::dup2(gpr_pipe[1], STDERR_FILENO);
            ::close(gpr_pipe[1]);
            void* code = ::mmap(nullptr, 4096U, PROT_READ | PROT_WRITE | PROT_EXEC,
                                MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
            if (code == MAP_FAILED) ::_exit(220);
            // Push callee-saved rbx/r14; set rcx=0, rax=0x12345678, rbx=0xDEAD, r14=0xBEEF;
            // movq 0x20(%rcx), %rbx  (48 8b 59 20)
            // movzwl 0x28(%rcx), %r14d (44 0f b7 71 28)
            // testq %rbx, %rbx; jnz fail; testq %r14, %r14; jnz fail; pop r14; pop rbx; retq
            const uint8_t insns[] = {
                0x53U, 0x41U, 0x56U,                                     // push rbx; push r14
                0x31U, 0xC9U,                                            // xor ecx, ecx
                0xB8U, 0x78U, 0x56U, 0x34U, 0x12U,                       // mov eax, 0x12345678
                0xBBU, 0xADU, 0xDEU, 0x00U, 0x00U,                       // mov ebx, 0xDEAD
                0x41U, 0xBEU, 0xEFU, 0xBEU, 0x00U, 0x00U,                // mov r14d, 0xBEEF
                0x48U, 0x8BU, 0x59U, 0x20U,                              // mov rbx, [rcx+0x20] (SEGV)
                0x44U, 0x0FU, 0xB7U, 0x71U, 0x28U,                       // movzx r14d, word ptr [rcx+0x28] (SEGV)
                0x48U, 0x85U, 0xDBU, 0x75U, 0x0BU,                       // test rbx, rbx; jnz +11
                0x4DU, 0x85U, 0xF6U, 0x75U, 0x06U,                       // test r14, r14; jnz +6
                0x41U, 0x5EU, 0x5BU, 0xC3U,                              // pop r14; pop rbx; ret
                0x31U, 0xC0U, 0x41U, 0x5EU, 0x5BU, 0xC3U                 // fail: xor eax, eax; pop r14; pop rbx; ret
            };
            std::memcpy(code, insns, sizeof(insns));
            ::setenv("SCARLETT_CONTINUE_ON_SEGV", "1", 1);
            scarlett::cpu::InstallGuestFaultHandlers();
            const uint32_t res = reinterpret_cast<uint32_t (*)()>(code)();
            scarlett::cpu::UninstallGuestFaultHandlers();
            ::munmap(code, 4096U);
            ::_exit(res == 0x12345678U ? 0 : 221);
        }
        ::close(gpr_pipe[1]);
        {
            char chunk[256]{};
            while (::read(gpr_pipe[0], chunk, sizeof(chunk)) > 0) {}
        }
        ::close(gpr_pipe[0]);
        int gpr_status = 0;
        assert(::waitpid(gpr_pid, &gpr_status, 0) == gpr_pid);
        assert(WIFEXITED(gpr_status) && WEXITSTATUS(gpr_status) == 0);

        std::fprintf(stdout,
                     "[TEST] Stage 36 PE .tls Template, +0x04D9C170 Allocator Hook & GPR Load Zeroing Verified.\n\n");
    }

    // =========================================================================
    // STAGE 37: ID3D12DeviceX Slot 73 (0x248, CreateFence & CreateCommandListX),
    //           ID3D12Fence VTable, & Slot 9 (0x48, CreateCommandAllocator)
    // =========================================================================
    {
        std::fprintf(stdout, "[STAGE 37] Verifying ID3D12DeviceX Slot 73 (CreateFence/CmdList) & Slot 9 (Allocator)...\n");

        void* raw_dev = nullptr;
        assert(scarlett::gx12::HLE_D3D12XboxCreateDevice(nullptr, nullptr, IID_IUnknown, &raw_dev) == S_OK);
        assert(raw_dev != nullptr);
        auto* dev_impl = static_cast<scarlett::gx12::XboxDeviceImpl*>(raw_dev);
        void* const* dev_vtbl = *reinterpret_cast<void* const* const*>(raw_dev);

        // 1. Slot 9 (0x48): CreateCommandAllocator + Reset at Slot 8 (0x40)
        using CreateAllocFn = HRESULT (SCARLETT_MS_ABI*)(
            void* This, D3D12_COMMAND_LIST_TYPE type, REFIID riid, void** ppAllocator);
        auto create_alloc_fn = reinterpret_cast<CreateAllocFn>(dev_vtbl[9]);
        void* raw_alloc = nullptr;
        assert(create_alloc_fn(raw_dev, D3D12_COMMAND_LIST_TYPE_DIRECT, IID_IUnknown, &raw_alloc) == S_OK);
        assert(raw_alloc != nullptr);
        void* const* alloc_vtbl = *reinterpret_cast<void* const* const*>(raw_alloc);
        using AllocResetFn = HRESULT (SCARLETT_MS_ABI*)(void* This);
        using ComReleaseFn = ULONG (SCARLETT_MS_ABI*)(void* This);
        assert(reinterpret_cast<AllocResetFn>(alloc_vtbl[8])(raw_alloc) == S_OK);
        assert(reinterpret_cast<ComReleaseFn>(alloc_vtbl[2])(raw_alloc) == 0UL);

        // 2. Slot 73 (0x248) 5-arg CreateFence: InitialValue=42, Signal(99), SetEventOnCompletion(0x48)
        using CreateFenceFn = HRESULT (SCARLETT_MS_ABI*)(
            void* This, uint64_t initialValue, uint32_t flags, REFIID riid, void** ppFence);
        auto create_fence_fn = reinterpret_cast<CreateFenceFn>(dev_vtbl[73]);
        void* raw_fence = nullptr;
        assert(create_fence_fn(raw_dev, 42ULL, 0U, IID_IUnknown, &raw_fence) == S_OK);
        assert(raw_fence != nullptr);
        void* const* fence_vtbl = *reinterpret_cast<void* const* const*>(raw_fence);
        using FenceGetValFn = uint64_t (SCARLETT_MS_ABI*)(void* This);
        using FenceSetEvtFn = HRESULT (SCARLETT_MS_ABI*)(void* This, uint64_t val, HANDLE hEvent);
        using FenceSignalFn = HRESULT (SCARLETT_MS_ABI*)(void* This, uint64_t val);
        using FenceFlagsFn  = UINT (SCARLETT_MS_ABI*)(void* This);
        assert(reinterpret_cast<FenceGetValFn>(fence_vtbl[8])(raw_fence) == 42ULL);
        assert(reinterpret_cast<FenceSignalFn>(fence_vtbl[10])(raw_fence, 99ULL) == S_OK);
        assert(reinterpret_cast<FenceGetValFn>(fence_vtbl[8])(raw_fence) == 99ULL);
        assert(reinterpret_cast<FenceFlagsFn>(fence_vtbl[11])(raw_fence) == 0U);

        HANDLE fence_ev = scarlett::kernelx::HLE_CreateEventW(nullptr, TRUE, FALSE, nullptr);
        assert(fence_ev != nullptr);
        assert(reinterpret_cast<FenceSetEvtFn>(fence_vtbl[9])(raw_fence, 100ULL, fence_ev) == S_OK);
        assert(scarlett::kernelx::HLE_WaitForSingleObject(fence_ev, 0U) == 0U);
        assert(scarlett::kernelx::HLE_CloseHandle(fence_ev));
        assert(reinterpret_cast<ComReleaseFn>(fence_vtbl[2])(raw_fence) == 0UL);

        // 3. Slot 73 (0x248) 6-arg CreateCommandListX (Xbox command list path at +0x017F6D34/+0x02478B71)
        static constexpr GUID kIidGraphicsCmdList{
            0x5B160D0FU, 0xAC1BU, 0x4185U, {0x8BU, 0xA8U, 0xB3U, 0xAEU, 0x42U, 0xA5U, 0xA4U, 0x55U}};
        using CreateCmdListXFn = HRESULT (SCARLETT_MS_ABI*)(
            void* This, const void* pDesc, void* pAlloc, void* pInitState, REFIID riid, void** ppCmdList);
        auto create_cl_fn = reinterpret_cast<CreateCmdListXFn>(dev_vtbl[73]);
        const uint32_t cl_desc[4] = {0U, 6U, 1U, 0U};
        void* raw_cl = nullptr;
        assert(create_cl_fn(raw_dev, cl_desc, nullptr, nullptr, kIidGraphicsCmdList, &raw_cl) == S_OK);
        assert(raw_cl != nullptr);
        void* const* cl_vtbl = *reinterpret_cast<void* const* const*>(raw_cl);
        for (size_t s = 0U; s < 144U; ++s) {
            assert(cl_vtbl[s] != nullptr);
        }
        using CmdOkFn = HRESULT (SCARLETT_MS_ABI*)(void* This);
        assert(reinterpret_cast<CmdOkFn>(cl_vtbl[9])(raw_cl) == S_OK);   // Close() (0x48)
        assert(reinterpret_cast<CmdOkFn>(cl_vtbl[131])(raw_cl) == S_OK); // 0x418
        assert(reinterpret_cast<CmdOkFn>(cl_vtbl[132])(raw_cl) == S_OK); // 0x420
        assert(reinterpret_cast<ComReleaseFn>(cl_vtbl[2])(raw_cl) == 0UL);

        assert(dev_impl->vtbl->Release(dev_impl) == 0UL);
        std::fprintf(stdout,
                     "[TEST] Stage 37 ID3D12DeviceX Slot 73 (CreateFence/CmdList) & Slot 9 (Allocator) Verified.\n\n");
    }

    // -------------------------------------------------------------------------
    // STAGE 38: Xbox XMem Physical Page 3-Arg ABI, DescriptorHeap Slots 9/10 & Device Slot 133
    // -------------------------------------------------------------------------
    {
        using namespace scarlett::kernelx;
        std::fprintf(stdout, "[TEST] Stage 38: Verifying Xbox XMem 3-arg ABI & D3D12X Heap/Slot 133...\n");

        // Guard checks: unmapped/NULL pointers (like R9=0x20 or addr=0xF53C) must fail safely without SEGV.
        const auto* bad_pages = reinterpret_cast<const ULONG_PTR*>(0x20ULL);
        auto* bad_va = reinterpret_cast<void*>(0xF53CULL);
        assert(HLE_XMemMapPhysicalPages(bad_va, 2U, 0x10000U, bad_pages) == E_INVALIDARG);
        assert(HLE_XMemMapPhysicalPagesXbox(bad_va, 2U, bad_pages) == nullptr);

        using XboxAllocFn = ULONG(SCARLETT_MS_ABI*)(UINT64, SIZE_T*, ULONG_PTR*);
        using XboxFreeFn = ULONG(SCARLETT_MS_ABI*)(SIZE_T, const ULONG_PTR*);
        using VoidFn = void (*)();

        auto xbox_alloc = reinterpret_cast<XboxAllocFn>(reinterpret_cast<VoidFn>(&HLE_XMemAllocatePhysicalPages));
        auto xbox_map = &HLE_XMemMapPhysicalPagesXbox;
        auto xbox_free = reinterpret_cast<XboxFreeFn>(reinterpret_cast<VoidFn>(&HLE_XMemFreePhysicalPages));

        SIZE_T bad_num = 2U;
        assert(xbox_alloc(0x280ULL, &bad_num, reinterpret_cast<ULONG_PTR*>(0x20ULL)) == 0U);
        assert(xbox_free(2U, bad_pages) == 0U);

        // Allocate and map 2 physical pages using Xbox 3-arg XMem ABI.
        SIZE_T num_pages = 2U;
        ULONG_PTR page_array[2] = {0U, 0U};
        assert(xbox_alloc(0x280ULL, &num_pages, page_array) == 1U);
        assert(num_pages == 2U);
        assert(page_array[0] != 0U && page_array[1] != 0U);

        void* reserved_va = HLE_XMemVirtualAlloc(nullptr, 0x20000ULL, 0x2000U /* MEM_RESERVE */, 0x04U);
        if (reserved_va == nullptr) {
            reserved_va = HLE_XMemVirtualAlloc(nullptr, 0x20000ULL, 0x3000U /* MEM_RESERVE|MEM_COMMIT */, 0x04U);
        }
        assert(reserved_va != nullptr);
        assert(xbox_map(reserved_va, num_pages, page_array) == reserved_va);

        auto* mapped_words = reinterpret_cast<uint64_t*>(reserved_va);
        mapped_words[0] = 0x1122334455667788ULL;
        mapped_words[1] = 0xCAFEBABEDEADBEEFULL;
        assert(mapped_words[0] == 0x1122334455667788ULL);
        assert(mapped_words[1] == 0xCAFEBABEDEADBEEFULL);

        assert(xbox_free(num_pages, page_array) == 1U);

        // Verify D3D12.X DescriptorHeap Slot 9 (0x48) / Slot 10 (0x50) and Device Slot 133 (0x428) + 162 vtable slots.
        void* raw_dev = nullptr;
        const uint8_t dummy_iid[16] = {};
        assert(scarlett::gx12::HLE_D3D12XboxCreateDevice(
                   nullptr, nullptr, *reinterpret_cast<const IID*>(dummy_iid), &raw_dev) == S_OK);
        assert(raw_dev != nullptr);

        auto** dev_vtbl = *reinterpret_cast<void***>(raw_dev);
        for (size_t s = 0U; s < 162U; ++s) {
            assert(dev_vtbl[s] != nullptr);
        }

        // Slot 14: CreateDescriptorHeap(This, pDesc, riid, ppHeap)
        struct TestDescHeapDesc {
            uint32_t Type;
            uint32_t NumDescriptors;
            uint32_t Flags;
            uint32_t NodeMask;
        } heap_desc{0U, 64U, 1U, 0U};

        using CreateHeapFn = HRESULT(SCARLETT_MS_ABI*)(void*, const TestDescHeapDesc*, const IID*, void**);
        auto create_heap = reinterpret_cast<CreateHeapFn>(dev_vtbl[14]);
        void* raw_heap = nullptr;
        assert(create_heap(raw_dev, &heap_desc, reinterpret_cast<const IID*>(dummy_iid), &raw_heap) == S_OK);
        assert(raw_heap != nullptr);

        auto** heap_vtbl = *reinterpret_cast<void***>(raw_heap);
        using GetHandleStartFn = uint64_t(SCARLETT_MS_ABI*)(void*);
        auto get_cpu_start = reinterpret_cast<GetHandleStartFn>(heap_vtbl[9]);
        auto get_gpu_start = reinterpret_cast<GetHandleStartFn>(heap_vtbl[10]);
        const uint64_t cpu_start = get_cpu_start(raw_heap);
        const uint64_t gpu_start = get_gpu_start(raw_heap);
        assert(cpu_start >= 0x100000ULL);
        assert(gpu_start == cpu_start);

        using ReleaseFn = ULONG(SCARLETT_MS_ABI*)(void*);
        reinterpret_cast<ReleaseFn>(heap_vtbl[2])(raw_heap);

        // Slot 133 (0x428): CreatePlacedResourceX / CreateResourceX
        using Slot133Fn = HRESULT(SCARLETT_MS_ABI*)(void*, uint64_t, uint64_t, uint64_t, uint64_t, uint64_t, void**);
        auto slot133 = reinterpret_cast<Slot133Fn>(dev_vtbl[133]);
        void* raw_res = nullptr;
        assert(slot133(raw_dev, cpu_start, 0ULL, 0ULL, 0ULL, 0ULL, &raw_res) == S_OK);
        assert(raw_res != nullptr);
        auto** res_vtbl = *reinterpret_cast<void***>(raw_res);
        reinterpret_cast<ReleaseFn>(res_vtbl[2])(raw_res);

        assert(reinterpret_cast<ReleaseFn>(dev_vtbl[2])(raw_dev) == 0UL);
        std::fprintf(stdout,
                     "[TEST] Stage 38 Xbox XMem 3-Arg ABI, DescriptorHeap Slots 9/10 & Device Slot 133 Verified.\n\n");
    }

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}
