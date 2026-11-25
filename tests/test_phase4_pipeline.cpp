#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/gx12/rdna2_descriptor.hpp"
#include "scarlett/shader_lifter/rdna2_ssa_compiler.hpp"
#include <cassert>
#include <cstdio>

int main() {
    // 1. Initialize 64 GB Unified Memory Arena
    scarlett::vmem::UnifiedMemoryManager vmem;
    auto init_res = vmem.Initialize();
    assert(init_res.has_value());

    // 2. Initialize Host D3D12Device10 + 1M SM 6.6 Bindless Heap
    scarlett::gx12::Gx12Context gx12;
    HRESULT hr = gx12.Initialize(reinterpret_cast<uintptr_t>(vmem.GetArenaBase()), nullptr);
    assert(SUCCEEDED(hr));

    // 3. Allocate 64 KB MEM_GRAPHICS page for Guest RDNA2 Descriptor Ring
    auto guest_va = vmem.ReserveVirtualRange(nullptr, 64 * 1024, 64 * 1024);
    auto phys_id  = vmem.AllocatePhysicalPages(64 * 1024, 64 * 1024, scarlett::vmem::kPageGraphics);
    auto mapped   = vmem.MapVirtualPages(*guest_va, 64 * 1024, *phys_id, 0,
                                         scarlett::vmem::kPageReadWrite | scarlett::vmem::kPageGraphics);
    assert(mapped.has_value());

    // Register with D3D12 OpenExistingHeapFromAddress for zero-copy CPU/GPU VA sharing
    hr = gx12.RegisterGraphicsMemoryRange(*mapped, 64 * 1024);
    assert(SUCCEEDED(hr));

    // 4. Write a synthetic 4K BC7_UNORM_SRGB RDNA2 Image Descriptor into MEM_GRAPHICS
    auto* guest_img_desc = static_cast<scarlett::gx12::Rdna2ImageDescriptor*>(*mapped);
    *guest_img_desc = {};
    guest_img_desc->base_address_256b = reinterpret_cast<uintptr_t>(*mapped) >> 8;
    guest_img_desc->data_format       = 0x29; // RDNA2 IMG_DATA_FORMAT_BC7
    guest_img_desc->num_format        = 0x09; // RDNA2 IMG_NUM_FORMAT_SRGB
    guest_img_desc->width_hi          = (3840 - 1) >> 2;
    guest_img_desc->width_lo          = (3840 - 1) & 3;
    guest_img_desc->height            = (2160 - 1);
    guest_img_desc->rsrc_type         = 9;    // 2D Texture

    scarlett::gx12::Rdna2DescriptorMaterializer materializer(&gx12);
    uint32_t srv_idx = materializer.MaterializeImageSrvInPlace(guest_img_desc);
    std::fprintf(stdout, "[TEST] Stamped SM 6.6 Bindless SRV Index #%u at Guest Descriptor +0x24\n", srv_idx);

    // 5. Decode and Lift a 4-instruction RDNA2 Pixel Shader (SMEM -> MIMG -> EXP -> S_ENDPGM)
    const uint32_t sample_rdna2_isa[] = {
        0xF40C0201, 0x00000000, // s_load_dwordx8 s[8:15], s[2:3], 0x0
        0xF0800F00, 0x00820400, // image_sample v[4:7], v[0:1], s[8:15], s[16:19]
        0xF800080F, 0x07060504, // exp mrt0 v4, v5, v6, v7 done vm
        0xBF810000              // s_endpgm
    };

    scarlett::shader_lifter::Xs2ShaderHeader xs2_hdr{};
    xs2_hdr.magic             = 0x20325358; // 'XS2 '
    xs2_hdr.shader_stage      = 0;          // Pixel Shader
    xs2_hdr.wave_size_log2    = 6;          // Wave64
    xs2_hdr.code_size_dwords  = 7;
    xs2_hdr.num_sgprs         = 24;
    xs2_hdr.num_vgprs         = 12;

    auto decoded = scarlett::shader_lifter::Xs2ShaderLifter::DecodeRdna2Stream(sample_rdna2_isa);
    assert(decoded.has_value());

    auto hlsl = scarlett::shader_lifter::Rdna2ToSm66Recompiler::EmitSm66Hlsl(xs2_hdr, *decoded);
    assert(hlsl.has_value());

    std::fprintf(stdout, "\n--- Lifted SM 6.6 HLSL Output ---\n%s\n", hlsl->c_str());
    return 0;
}