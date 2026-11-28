#include "scarlett/win32_compat.hpp"
#include "scarlett/d3d12_compat.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

namespace {

// Explicit 16-byte COM IID GUIDs for strict ABI verification
constexpr GUID kIID_IUnknown       = {0x00000000, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};
constexpr GUID kIID_IDXGIFactory1  = {0x770AAE78, 0xF26F, 0x4DBA, {0xA8, 0x29, 0x25, 0x3C, 0x83, 0xD1, 0xB3, 0x87}};
constexpr GUID kIID_ID3D12Device   = {0x189819F1, 0x1DB6, 0x4B57, {0xBE, 0x54, 0x18, 0x21, 0x33, 0x9B, 0x85, 0xF7}};
constexpr GUID kIID_IDXGISwapChain = {0x310D36A0, 0xD2E7, 0x4C0A, {0xAA, 0x04, 0x6A, 0x9D, 0x23, 0xB8, 0x88, 0x6A}};

// Minimal synthetic PE32+ image builder with an Import Directory for PeXvcLoader testing
std::vector<uint8_t> BuildSyntheticPe64WithImports() {
    std::vector<uint8_t> img(0x4000, 0);

    // DOS Header
    img[0] = 'M';
    img = 'Z';
    const uint32_t e_lfanew = 0x80;
    std::memcpy(&img[0x3C], &e_lfanew, sizeof(e_lfanew));

    // NT Headers ("PE\0\0")
    uint8_t* nt = &img[e_lfanew];
    nt[0] = 'P'; nt = 'E'; nt = 0; nt = 0;

    // COFF File Header (x86-64 = 0x8664, 1 section, OptionalHeaderSize = 0xF0)
    const uint16_t machine = 0x8664;
    const uint16_t num_sections = 1;
    const uint16_t opt_hdr_size = 0xF0;
    const uint16_t characteristics = 0x0022;
    std::memcpy(&nt[4],  &machine, 2);
    std::memcpy(&nt[6],  &num_sections, 2);
    std::memcpy(&nt[20], &opt_hdr_size, 2);
    std::memcpy(&nt[22], &characteristics, 2);

    // Optional Header PE32+ (Magic = 0x020B)
    uint8_t* opt = &nt[24];
    const uint16_t pe32_plus_magic = 0x020B;
    const uint32_t entry_rva       = 0x1000;
    const uint64_t image_base      = 0x140000000ULL;
    const uint32_t section_align   = 0x1000;
    const uint32_t file_align      = 0x1000;
    const uint32_t size_of_image   = 0x4000;
    const uint32_t size_of_headers = 0x1000;
    const uint32_t num_rva_sizes   = 16;

    std::memcpy(&opt[0],   &pe32_plus_magic, 2);
    std::memcpy(&opt[16],  &entry_rva, 4);
    std::memcpy(&opt[24],  &image_base, 8);
    std::memcpy(&opt[32],  &section_align, 4);
    std::memcpy(&opt[36],  &file_align, 4);
    std::memcpy(&opt[56],  &size_of_image, 4);
    std::memcpy(&opt[60],  &size_of_headers, 4);
    std::memcpy(&opt[108], &num_rva_sizes, 4);

    // DataDirectory = Import Directory at RVA 0x2000
    const uint32_t import_dir_rva  = 0x2000;
    const uint32_t import_dir_size = 0x100;
    std::memcpy(&opt[112 + 8],  &import_dir_rva, 4);
    std::memcpy(&opt[112 + 12], &import_dir_size, 4);

    // Single Section Header covering RVA 0x1000..0x4000
    uint8_t* sec = opt + opt_hdr_size;
    std::memcpy(&sec[0], ".text\0\0\0", 8);
    const uint32_t virt_size = 0x3000;
    const uint32_t virt_addr = 0x1000;
    const uint32_t raw_size  = 0x3000;
    const uint32_t raw_ptr   = 0x1000;
    const uint32_t sec_flags = 0xE0000020U;
    std::memcpy(&sec[8],  &virt_size, 4);
    std::memcpy(&sec[12], &virt_addr, 4);
    std::memcpy(&sec[16], &raw_size, 4);
    std::memcpy(&sec[20], &raw_ptr, 4);
    std::memcpy(&sec[36], &sec_flags, 4);

    // Populate Import Descriptor at RVA 0x2000 for "d3d12.dll" -> "D3D12CreateDevice"
    const uint32_t ilt_rva  = 0x2100;
    const uint32_t name_rva = 0x2200;
    const uint32_t iat_rva  = 0x2300;
    const uint32_t hint_rva = 0x2400;

    std::memcpy(&img[0x2000 + 0],  &ilt_rva, 4);
    std::memcpy(&img[0x2000 + 12], &name_rva, 4);
    std::memcpy(&img[0x2000 + 16], &iat_rva, 4);

    std::strcpy(reinterpret_cast<char*>(&img[name_rva]), "d3d12.dll");
    const uint64_t thunk_val = hint_rva;
    std::memcpy(&img[ilt_rva], &thunk_val, 8);
    std::memcpy(&img[iat_rva], &thunk_val, 8);
    std::strcpy(reinterpret_cast<char*>(&img[hint_rva + 2]), "D3D12CreateDevice");

    return img;
}

} // namespace

int main() {
    std::fprintf(stdout, "=== STARTING SCARLETT MASTER BOOT & COM/XVC INTEGRATION TEST ===\n");

    // 1. Initialize 64 GB Unified Memory Virtual Arena
    scarlett::vmem::UnifiedMemoryManager vmem;
    auto vmem_res = vmem.Initialize();
    assert(vmem_res.has_value());
    const auto arena_base = reinterpret_cast<uintptr_t>(vmem.GetArenaBase());
    assert(arena_base != 0);

    // 2. Initialize Gx12Context with Linux COM Compatibility Layer
    scarlett::gx12::Gx12Context gx12;
    scarlett::gx12::D3D12XBOX_CREATE_DEVICE_PARAMETERS dev_params{};
    dev_params.Version = 1;
    dev_params.GraphicsCommandQueueRingSizeBytes = 2 * 1024 * 1024;
    dev_params.GraphicsScratchMemorySizeBytes    = 4 * 1024 * 1024;

    HRESULT hr = gx12.Initialize(arena_base, &dev_params);
    assert(SUCCEEDED(hr));

    // 3. Verify GuestThreadContext & Direct ms_abi HLE Calls with Explicit 16-Byte GUIDs
    scarlett::cpu::GuestThreadContext guest_ctx{};
    bool ctx_ok = guest_ctx.Initialize(arena_base, &gx12);
    assert(ctx_ok);

    void* factory1 = nullptr;
    hr = scarlett::cpu::Hle_CreateDXGIFactory1(&kIID_IDXGIFactory1, &factory1);
    assert(SUCCEEDED(hr) && factory1 != nullptr);

    void* factory2 = nullptr;
    hr = scarlett::cpu::Hle_CreateDXGIFactory2(0, &kIID_IDXGIFactory1, &factory2);
    assert(SUCCEEDED(hr) && factory2 != nullptr);

    void* d3d12_dev = nullptr;
    hr = scarlett::cpu::Hle_D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_12_0, &kIID_ID3D12Device, &d3d12_dev);
    assert(SUCCEEDED(hr) && d3d12_dev != nullptr);

    // 4. Verify IDXGIFactory::CreateSwapChain (vtbl[10]) & IDXGISwapChain::Present (vtbl[8]) + COM RefCounting
    auto** factory_vtbl = *reinterpret_cast<void***>(factory1);
    using CreateSwapChainFn = HRESULT(SCARLETT_MS_ABI*)(void*, void*, void*, void**);
    using QueryInterfaceFn  = HRESULT(SCARLETT_MS_ABI*)(void*, const GUID*, void**);
    using AddRefFn          = ULONG(SCARLETT_MS_ABI*)(void*);
    using ReleaseFn         = ULONG(SCARLETT_MS_ABI*)(void*);
    using PresentFn         = HRESULT(SCARLETT_MS_ABI*)(void*, UINT, UINT);

    auto fn_create_sc = reinterpret_cast<CreateSwapChainFn>(factory_vtbl[10]);
    void* swapchain = nullptr;
    uint64_t dummy_sc_desc[16] = {};
    hr = fn_create_sc(factory1, d3d12_dev, dummy_sc_desc, &swapchain);
    assert(SUCCEEDED(hr) && swapchain != nullptr);

    auto** sc_vtbl = *reinterpret_cast<void***>(swapchain);
    auto fn_qi      = reinterpret_cast<QueryInterfaceFn>(sc_vtbl[0]);
    auto fn_addref  = reinterpret_cast<AddRefFn>(sc_vtbl);
    auto fn_release = reinterpret_cast<ReleaseFn>(sc_vtbl);
    auto fn_present = reinterpret_cast<PresentFn>(sc_vtbl[8]);

    void* queried_sc = nullptr;
    hr = fn_qi(swapchain, &kIID_IDXGISwapChain, &queried_sc);
    assert(SUCCEEDED(hr) && queried_sc == swapchain);

    ULONG rc_after_add = fn_addref(swapchain);
    assert(rc_after_add >= 2);
    ULONG rc_after_rel = fn_release(swapchain);
    assert(rc_after_rel == rc_after_add - 1);

    hr = fn_present(swapchain, 1, 0);
    assert(SUCCEEDED(hr));
    assert(gx12.GetPresentCount() >= 1);

    // Clean up extra QI ref
    fn_release(swapchain);

    // 5. Verify PeXvcLoader on Raw PE32+ Image & XVC-Wrapped ("msft-xvd") Image
    auto raw_pe = BuildSyntheticPe64WithImports();
    scarlett::loader::PeXvcLoader loader;

    auto pe_info = loader.LoadImageFromMemory(raw_pe.data(), raw_pe.size(), arena_base + 0x10000000ULL);
    assert(pe_info.loaded && !pe_info.from_xvc_package);

    // Build XVC package ("msft-xvd" at offset 0x200, PE32+ payload at offset 0x1000)
    std::vector<uint8_t> xvc_img(0x1000 + raw_pe.size(), 0);
    std::memcpy(&xvc_img[0x200], "msft-xvd", 8);
    std::memcpy(&xvc_img[0x1000], raw_pe.data(), raw_pe.size());

    auto xvc_info = loader.LoadImageFromMemory(xvc_img.data(), xvc_img.size(), arena_base + 0x20000000ULL);
    assert(xvc_info.loaded && xvc_info.from_xvc_package);

    std::fprintf(stdout, "=== ALL SCARLETT MASTER BOOT & COM/XVC CHECKS PASSED ===\n");
    return 0;
}