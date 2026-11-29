#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/vmem/unified_memory.hpp"

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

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

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}
