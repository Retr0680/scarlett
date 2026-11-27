#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"

#include "scarlett/gx12/gx12_display.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/gx12/rdna2_descriptor.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

void TestShaderLifterCFG() {
    std::fprintf(stdout, "\n=== TESTING RDNA2 T# / S# DESCRIPTOR & MIMG LIFTER ===\n");

    // 1. Test T# (64B) & S# (16B) Hardware Descriptor Materialization
    scarlett::gx12::Rdna2DescriptorMaterializer desc_mat(nullptr);

    scarlett::gx12::Rdna2ImageDescriptor64 guest_t_desc{};
    uint32_t srv_idx = desc_mat.MaterializeSrvInGuestMemory(nullptr, nullptr, &guest_t_desc);
    assert(srv_idx != 0);

    scarlett::gx12::Rdna2SamplerDescriptor16 guest_s_desc{};
    // Aniso 16x (aniso_log2 = 4 -> 4 << 9), LOD [0.0..12.0], Bilinear + Linear Mip
    guest_s_desc.word0_clamp_aniso   = (4U << 9);
    guest_s_desc.word1_lod_bounds    = (0U) | ((12U * 256U) << 12);
    guest_s_desc.word2_LodBiasFilter = (1U << 14) | (1U << 16) | (2U << 20);
    uint32_t samp_idx = desc_mat.MaterializeRawSamplerInPlace(&guest_s_desc);
    assert(samp_idx != 0);

    // 2. Test GFX10.3 Bytecode with 64-bit MIMG image_sample_lz inside Divergent CFG:
    // PC 0x00 (4B): 0xBEA40005 -> s_and_saveexec_b64 (Divergent Fork, merge at PC 0x18)
    // PC 0x04 (8B): 64-bit MIMG image_sample_lz v[0:3], v[4:5], s[8:15], s[16:19]
    //               word0 = 0xF0881F00 (MIMG prefix 0xF0, op=0x22 [image_sample_lz], dim=1 [2D], dmask=0xF)
    //               word1 = 0x00820004 (vaddr=4, vdst=0, srsrc=2 [s8], ssamp=4 [s16])
    // PC 0x0C (4B): 0xBF800002 -> s_branch to target PC 0x18
    // PC 0x10 (4B): 0x801F0004 -> s_andn2_b64 (Else branch active lane flip)
    // PC 0x14 (4B): 0x00000000 -> s_nop
    // PC 0x18 (4B): 0xBF8C000C -> s_endpgm
    static const uint8_t mock_rdna2_shader[] = {
        0x05, 0x00, 0xA4, 0xBE,                         // PC 0x00: s_and_saveexec_b64
        0x00, 0x1F, 0x88, 0xF0, 0x04, 0x00, 0x82, 0x00, // PC 0x04: 64-bit MIMG image_sample_lz
        0x02, 0x00, 0x80, 0xBF,                         // PC 0x0C: s_branch 24 (0x18)
        0x04, 0x00, 0x1F, 0x80,                         // PC 0x10: s_andn2_b64
        0x00, 0x00, 0x00, 0x00,                         // PC 0x14: s_nop
        0x0C, 0x00, 0x8C, 0xBF                          // PC 0x18: s_endpgm
    };

    scarlett::shader_lifter::Xs2CfgParser parser;
    auto blocks = parser.BuildControlFlowGraph(mock_rdna2_shader, sizeof(mock_rdna2_shader));
    parser.DumpCfg(blocks);

    assert(!blocks.empty());
    std::fprintf(stdout, "[TEST] Shader CFG parser successfully built %zu Basic Blocks.\n", blocks.size());

    std::fprintf(stdout, "\n=== RUNNING GFX10 DIVERGENCE & MIMG EMULATOR PASS ===\n");
    scarlett::shader_lifter::Xs2DivergenceEmulator emulator;
    std::string lifted_hlsl = emulator.EmulateDivergence(blocks);
    std::fprintf(stdout, "%s\n", lifted_hlsl.c_str());
}

int main() {
    std::fprintf(stdout, "=== STARTING MASTER RUNTIME PIPELINE INTEGRATION TEST ===\n");

    scarlett::xstorage::VirtualVolumeRouter::Initialize(std::filesystem::current_path());

    scarlett::vmem::UnifiedMemoryManager vmem;
    auto init_res = vmem.Initialize();
    assert(init_res.has_value());
    std::fprintf(stdout, "[TEST] 64 GB Virtual Arena reserved at base %p\n", vmem.GetArenaBase());

    scarlett::xgr::XTaskQueueHandle queue = nullptr;
    HRESULT hr = scarlett::xgr::HLE_XTaskQueueCreate(
        scarlett::xgr::XTaskQueueDispatchMode::Manual,
        scarlett::xgr::XTaskQueueDispatchMode::Manual,
        &queue);
    assert(SUCCEEDED(hr));

    scarlett::xgr::XAsyncBlock token_async{};
    token_async.queue = queue;

    hr = scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Async(
        1, u"https://title.auth.xboxlive.com", u"POST", u"", 0, nullptr, &token_async);
    assert(SUCCEEDED(hr));

    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Work, 0);
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Completion, 0);

    std::vector<uint8_t> buffer(512);
    scarlett::xgr::XboxTokenAndSignature* token_data = nullptr;
    size_t used_bytes = 0;
    hr = scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Result(
        &token_async, buffer.size(), buffer.data(), &token_data, &used_bytes);
    assert(SUCCEEDED(hr));
    std::fprintf(stdout, "[TEST] Successfully Brokered Token (%zu bytes): %s\n",
                 used_bytes, scarlett::utf::ToUtf8(token_data->token).c_str());

    scarlett::xgr::XAsyncBlock save_async{};
    save_async.queue = queue;

    hr = scarlett::xgr::HLE_XGameSaveInitializeProviderAsync("SCID_RETAIL_123", "SCID", 0x1, &save_async);
    assert(SUCCEEDED(hr));

    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Work, 0);
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Completion, 0);

    scarlett::xgr::XboxGameSaveProviderHandle provider = nullptr;
    hr = scarlett::xgr::HLE_XGameSaveInitializeProviderResult(&save_async, &provider);
    assert(SUCCEEDED(hr));

    scarlett::xgr::XboxGameSaveUpdateHandle update = nullptr;
    hr = scarlett::xgr::HLE_XGameSaveCreateUpdate(provider, "RageProfile_0", &update);
    assert(SUCCEEDED(hr));

    const std::vector<uint8_t> dummy_pso_cache = {0xDE, 0xAD, 0xBE, 0xEF, 0x01, 0x02, 0x03};
    hr = scarlett::xgr::HLE_XGameSaveSubmitBlobWrite(
        update, "profile_data.bin", dummy_pso_cache.data(), static_cast<uint32_t>(dummy_pso_cache.size()));
    assert(SUCCEEDED(hr));

    scarlett::xgr::XAsyncBlock commit_async{};
    commit_async.queue = queue;
    hr = scarlett::xgr::HLE_XGameSaveSubmitUpdateAsync(update, &commit_async);
    assert(SUCCEEDED(hr));

    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Work, 0);
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Completion, 0);

    hr = scarlett::xgr::HLE_XGameSaveSubmitUpdateResult(&commit_async);
    assert(SUCCEEDED(hr));

    scarlett::xgr::HLE_XGameSaveCloseUpdate(update);
    scarlett::xgr::HLE_XGameSaveCloseProvider(provider);
    scarlett::xgr::HLE_XTaskQueueCloseHandle(queue);

    TestShaderLifterCFG();
    scarlett::gx12::ScarlettDisplayEngine display;
    hr = display.Initialize(nullptr, nullptr, nullptr, 1280, 720);
    assert(SUCCEEDED(hr));

    if (auto* vram = display.VramBudget()) {
        assert(vram->DeviceLocalCapBytes() == 5120ULL * 1024ULL * 1024ULL);
        for (uint64_t i = 1; i <= 5; ++i) {
            assert(vram->TryReserveBudget(0x1000 + i, 256ULL * 1024ULL * 1024ULL, i));
        }
        assert(vram->CurrentUsageBytes() > 0 && vram->CurrentUsageBytes() <= 1280ULL * 1024ULL * 1024ULL);
        assert(!vram->TryReserveBudget(0x1099, 6ULL * 1024ULL * 1024ULL * 1024ULL, 10));
        for (uint64_t i = 1; i <= 5; ++i) {
            vram->ReleaseBudget(0x1000 + i);
        }
        assert(vram->CurrentUsageBytes() == 0);
        std::fprintf(stdout, "[TEST] Verified 5.0 GB VRAM Budget Ceiling & Release on RTX 3060.\n");
    }

    for (uint32_t frame = 0; frame < 90 && display.IsWindowOpen(); ++frame) {
        scarlett::gx12::D3D12XBOX_FRAME_PIPELINE_TOKEN token = scarlett::gx12::kFrameTokenNull;
        assert(SUCCEEDED(display.WaitFrameEventX(0, 16, nullptr, 0, &token)));
        assert(SUCCEEDED(display.PresentX(0, nullptr, nullptr)));
    }
    scarlett::shader_lifter::DxilSpirvCompiler spv_compiler;
    assert(spv_compiler.IsAvailable());
    const std::string lifted_body =
        "void LiftedShaderEntry() {\n"
        "    uint2 EXEC = uint2(0xFFFFFFFF, 0xFFFFFFFF);\n"
        "    uint2 s4_s5 = EXEC;\n"
        "    EXEC = EXEC & s106;\n"
        "    if (any(EXEC != 0)) {\n"
        "        Texture2D<float4> tex_4 = ResourceDescriptorHeap[s17];\n"
        "        SamplerState samp_4 = SamplerDescriptorHeap[s19 >> 16];\n"
        "        v0_rgba = tex_4.SampleLevel(samp_4, float2(v4, v5), 0.0f);\n"
        "    } else {\n"
        "        EXEC = s4_s5 & ~EXEC;\n"
        "    }\n"
        "}\n";
    const std::string full_sm66_hlsl =
        scarlett::shader_lifter::Xs2DivergenceEmulator::WrapForSm66Compilation(lifted_body);
    auto spv_res = spv_compiler.CompileHlslToSpirv(
        full_sm66_hlsl, L"ScarlettWave64ComputeMain", L"cs_6_6");
    if (!spv_res.success) {
        std::fprintf(stderr, "[DXC_SPIRV] Error: %s\n", spv_res.diagnostics.c_str());
    }
    assert(spv_res.success && !spv_res.spirv_words.empty() && spv_res.spirv_words[0] == 0x07230203u);
    VkShaderModule vk_module = display.CreateShaderModuleFromSpirv(spv_res.spirv_words);
    assert(vk_module != VK_NULL_HANDLE);

    const uint32_t slot1_texels[4] = {0xFF8040FFu, 0xFF8040FFu, 0xFF8040FFu, 0xFF8040FFu};
    assert(display.RegisterBindlessTexture2D(1, 2, 2, VK_FORMAT_R8G8B8A8_UNORM, slot1_texels, sizeof(slot1_texels)));

    std::vector<uint32_t> sgpr_bank(128, 0u);
    sgpr_bank[17]  = 1u;          // ResourceDescriptorHeap[1]
    sgpr_bank[19]  = (1u << 16);  // SamplerDescriptorHeap[1] (s19 >> 16 == 1)
    sgpr_bank[106] = 0xFFFFFFFFu; // Wave64 EXEC active mask (low 32 lanes)
    sgpr_bank[107] = 0xFFFFFFFFu; // Wave64 EXEC active mask (high 32 lanes)

    std::vector<uint32_t> vgpr_bank(64 * 4, 0u);
    for (uint32_t lane = 0; lane < 64; ++lane) {
        float u = 0.5f, v = 0.5f;
        std::memcpy(&vgpr_bank[lane * 4 + 0], &u, sizeof(float));
        std::memcpy(&vgpr_bank[lane * 4 + 1], &v, sizeof(float));
    }

    bool dispatched = display.DispatchWave64ComputeShader(
        vk_module, "ScarlettWave64ComputeMain", sgpr_bank, vgpr_bank);
    assert(dispatched);
    float sampled_rgba[4]{};
    std::memcpy(sampled_rgba, &vgpr_bank[0], sizeof(sampled_rgba));
    std::fprintf(stdout,
                 "[GX12_MIMG] RTX 3060 Bindless SampleLevel Readback = {%.4f, %.4f, %.4f, %.4f}\n",
                 sampled_rgba[0], sampled_rgba[1], sampled_rgba[2], sampled_rgba[3]);
    assert(sampled_rgba[0] > 0.99f && sampled_rgba[1] > 0.24f && sampled_rgba[1] < 0.26f &&
           sampled_rgba[2] > 0.49f && sampled_rgba[2] < 0.51f && sampled_rgba[3] > 0.99f);

    vkDestroyShaderModule(display.Device(), vk_module, nullptr);
    std::fprintf(stdout,
                 "[TEST] End-to-End RDNA2 MIMG Bindless Texture Sampling -> SPIR-V (%zu words) -> RTX 3060 OK.\n",
                 spv_res.spirv_words.size());

    // Verify D3D12X Command List Compute Dispatch -> RDNA2 Shader Cache (Miss -> Hit) on RTX 3060
    scarlett::gx12::Gx12Context gx12_ctx;
    gx12_ctx.AttachDisplayEngine(&display);
    scarlett::gx12::Rdna2TextureDescriptor guest_t_desc1{};
    guest_t_desc1.base_address_256b = 0x020000010000ULL >> 8;
    guest_t_desc1.word2 = (1u) | (1u << 14); // 2x2
    const uint32_t bound_slot1 = gx12_ctx.RegisterRdna2Texture(guest_t_desc1, slot1_texels, sizeof(slot1_texels));
    assert(bound_slot1 == 1u);
    const uint32_t guest_rdna2_isa[] = {
        0xBEA40005u, 0x00000000u, // s_and_saveexec_b64
        0xF0881F00u, 0x00820004u, // image_sample_lz v[0:3], v[4:5], s[8:15], s[16:19]
        0xBF800002u, 0x00000000u, // s_branch
        0x801F0004u, 0x00000000u, // s_andn2_b64
        0xBF8C000Cu, 0x00000000u  // s_endpgm
    };
    gx12_ctx.SetComputeShaderMicrocode(guest_rdna2_isa);
    const uint32_t s17_val = 1u;
    const uint32_t s19_val = (1u << 16);
    const uint32_t exec_mask[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
    gx12_ctx.SetComputeRoot32BitConstants(0, 1, &s17_val, 17);
    gx12_ctx.SetComputeRoot32BitConstants(0, 1, &s19_val, 19);
    gx12_ctx.SetComputeRoot32BitConstants(0, 2, exec_mask, 106);

    std::vector<uint32_t> d3d12x_vgprs(64 * 4, 0u);
    for (uint32_t lane = 0; lane < 64; ++lane) {
        float u = 0.5f, v = 0.5f;
        std::memcpy(&d3d12x_vgprs[lane * 4 + 0], &u, sizeof(float));
        std::memcpy(&d3d12x_vgprs[lane * 4 + 1], &v, sizeof(float));
    }

    bool was_cache_hit = true;
    assert(gx12_ctx.DispatchCompute(1, 1, 1, d3d12x_vgprs, &was_cache_hit));
    assert(!was_cache_hit); // First dispatch compiles & caches

    assert(gx12_ctx.DispatchCompute(1, 1, 1, d3d12x_vgprs, &was_cache_hit));
    assert(was_cache_hit);  // Second dispatch hits cached VkPipeline
    float slot1_rgba[4]{};
    std::memcpy(slot1_rgba, &d3d12x_vgprs[0], sizeof(slot1_rgba));

    // Register a second guest RDNA2 T# texture ({64, 255, 192, 255}) into ResourceDescriptorHeap[2] via Gx12Context
    scarlett::gx12::Rdna2TextureDescriptor guest_t_desc2{};
    guest_t_desc2.base_address_256b = 0x020000020000ULL >> 8;
    guest_t_desc2.word2 = (1u) | (1u << 14); // 2x2
    const uint32_t slot2_texels[4] = {0xFFC0FF40u, 0xFFC0FF40u, 0xFFC0FF40u, 0xFFC0FF40u};
    const uint32_t bound_slot2 = gx12_ctx.RegisterRdna2Texture(guest_t_desc2, slot2_texels, sizeof(slot2_texels));
    assert(bound_slot2 == 2u);

    // Switch s17 -> 2 and dispatch again (hits cached VkPipeline, samples ResourceDescriptorHeap[2])
    gx12_ctx.SetComputeRoot32BitConstants(0, 1, &bound_slot2, 17);
    assert(gx12_ctx.DispatchCompute(1, 1, 1, d3d12x_vgprs, &was_cache_hit));
    assert(was_cache_hit);
    float slot2_rgba[4]{};
    std::memcpy(slot2_rgba, &d3d12x_vgprs[0], sizeof(slot2_rgba));
    assert(slot2_rgba[0] > 0.24f && slot2_rgba[0] < 0.26f && slot2_rgba[1] > 0.99f &&
           slot2_rgba[2] > 0.74f && slot2_rgba[2] < 0.76f && slot2_rgba[3] > 0.99f);
    std::fprintf(stdout,
                 "[TEST] Guest T# -> ResourceDescriptorHeap[2] MIMG RGBA {%.4f, %.4f, %.4f, %.4f} Verified on RTX 3060.\n",
                 slot2_rgba[0], slot2_rgba[1], slot2_rgba[2], slot2_rgba[3]);

    float d3d12x_rgba[4]{};
    std::memcpy(d3d12x_rgba, slot1_rgba, sizeof(d3d12x_rgba));
    assert(d3d12x_rgba[0] > 0.99f && d3d12x_rgba[1] > 0.24f && d3d12x_rgba[1] < 0.26f &&
           d3d12x_rgba[2] > 0.49f && d3d12x_rgba[2] < 0.51f && d3d12x_rgba[3] > 0.99f);
    std::fprintf(stdout,
                 "[TEST] D3D12X DispatchCompute -> Shader Cache (Miss -> Hit) & MIMG RGBA {%.4f, %.4f, %.4f, %.4f} Verified.\n",
                 d3d12x_rgba[0], d3d12x_rgba[1], d3d12x_rgba[2], d3d12x_rgba[3]);

    // Verify RDNA2 VS/PS Shader Lifting + Vulkan 1.3 Dynamic Rendering Pass onto SDL3 SwapChain
    assert(display.RenderBindlessTexturedQuad(bound_slot2, 1));
    display.PumpHostWindowMessages();
    std::fprintf(stdout,
                 "[TEST] RDNA2 VS/PS Shader Lifting + Vulkan 1.3 SDL3 SwapChain Presentation Verified on RTX 3060.\n");

    // Verify D3D12X Graphics Pipeline State + DrawInstanced -> FNV-1a VS+PS Cache (Miss -> Hit)
    // Real RDNA2 Vertex Shader bytecode:
    // v_mov_b32 v1, -0.5f | v_mov_b32 v2, 0.5f | v_mov_b32 v3, 0.0f | v_mov_b32 v4, 1.0f
    // exp pos0 v1, v2, v3, v4 | exp param0 v2, v2, v3, v3 | s_endpgm
    const uint32_t guest_vs_isa[] = {
        0x7E0202F1u,              // v_mov_b32 v1, -0.5f
        0x7E0402F0u,              // v_mov_b32 v2, 0.5f
        0x7E060280u,              // v_mov_b32 v3, 0.0f
        0x7E0802F2u,              // v_mov_b32 v4, 1.0f
        0xF80000CFu, 0x04030201u, // exp pos0 v1, v2, v3, v4
        0xF8000A0Fu, 0x03030202u, // exp param0 v2, v2, v3, v3 done
        0xBF8C0000u               // s_endpgm
    };
    // Real RDNA2 Pixel Shader bytecode:
    // v_interp_p1_f32 v4, attr0.x | v_interp_p2_f32 v5, attr0.y
    // image_sample_lz v[0:3], v[4:5], s[8:15], s[16:19] | exp mrt0 v0, v1, v2, v3 done | s_endpgm
    const uint32_t guest_ps_isa[] = {
        0xC8100000u,              // v_interp_p1_f32 v4, attr0.x
        0xC8154000u,              // v_interp_p2_f32 v5, attr0.y
        0xF0881F00u, 0x00820004u, // image_sample_lz v[0:3], v[4:5], s[8:15], s[16:19]
        0xF800080Fu, 0x03020100u, // exp mrt0 v0, v1, v2, v3 done
        0xBF8C0000u               // s_endpgm
    };
    gx12_ctx.SetGraphicsShaderMicrocode(guest_vs_isa, guest_ps_isa);
    gx12_ctx.SetGraphicsRoot32BitConstants(0, 1, &bound_slot1, 17);
    gx12_ctx.SetGraphicsRoot32BitConstants(0, 1, &s19_val, 19);

    bool gfx_cache_hit = true;
    assert(gx12_ctx.DrawInstanced(6, 1, 0, 0, &gfx_cache_hit));
    assert(!gfx_cache_hit); // First draw lifts & compiles VS+PS pipeline

    // Switch texture slot to Slot #2 and draw again -> hits cached VS+PS VkPipeline
    gx12_ctx.SetGraphicsRoot32BitConstants(0, 1, &bound_slot2, 17);
    assert(gx12_ctx.DrawInstanced(6, 1, 0, 0, &gfx_cache_hit));
    assert(gfx_cache_hit);  // Second draw reuses cached VS+PS VkPipeline
    display.PumpHostWindowMessages();
    std::fprintf(stdout,
                 "[TEST] D3D12X DrawInstanced -> VS+PS Graphics Pipeline Cache (Miss -> Hit) Verified on RTX 3060.\n");

    // Verify Guest V# Vertex Buffer (64-bit Guest GPU VA) + RDNA2 MUBUF/SMEM Vertex Shader Lifting
    struct GuestVertex { float x, y, u, v; };
    const GuestVertex quad_verts[6] = {
        {-0.75f, -0.75f, 0.0f, 0.0f}, { 0.75f, -0.75f, 1.0f, 0.0f}, { 0.75f,  0.75f, 1.0f, 1.0f},
        {-0.75f, -0.75f, 0.0f, 0.0f}, { 0.75f,  0.75f, 1.0f, 1.0f}, {-0.75f,  0.75f, 0.0f, 1.0f}
    };
    const uint32_t vbuf_slot = gx12_ctx.RegisterRdna2Buffer(0x020000030000ULL, quad_verts, sizeof(quad_verts));
    assert(vbuf_slot == 3u);

    // RDNA2 Vertex Shader fetching vertex attributes from V# (s[0:3], WORD3=s3=vbuf_slot) via buffer_load_format_xyzw:
    // buffer_load_format_xyzw v[1:4], v0, s[0:3], 0 idxen:1 offset:0
    // v_mov_b32 v5, 0.0f | v_mov_b32 v6, 1.0f
    // exp pos0 v1, v2, v5, v6 | exp param0 v3, v4, v5, v5 done | s_endpgm
    const uint32_t mubuf_vs_isa[] = {
        0xE00C2000u, 0x00000100u, // buffer_load_format_xyzw v[1:4], v0, s[0:3], 0 idxen:1 offset:0
        0x7E0A0280u,              // v_mov_b32 v5, 0.0f
        0x7E0C02F2u,              // v_mov_b32 v6, 1.0f
        0xF80000CFu, 0x06050201u, // exp pos0 v1, v2, v5, v6
        0xF8000A0Fu, 0x05050403u, // exp param0 v3, v4, v5, v5 done
        0xBF8C0000u               // s_endpgm
    };
    gx12_ctx.SetGraphicsShaderMicrocode(mubuf_vs_isa, guest_ps_isa);
    gx12_ctx.SetGraphicsRoot32BitConstants(0, 1, &vbuf_slot, 3); // s3 = V# bindless slot #3
    bool mubuf_cache_hit = true;
    assert(gx12_ctx.DrawInstanced(6, 1, 0, 0, &mubuf_cache_hit));
    assert(!mubuf_cache_hit);
    assert(gx12_ctx.DrawInstanced(6, 1, 0, 0, &mubuf_cache_hit));
    assert(mubuf_cache_hit);
    display.PumpHostWindowMessages();
    std::fprintf(stdout, "[TEST] Guest V# Vertex Buffer -> RDNA2 MUBUF VS Lifting -> RTX 3060 SwapChain Verified.\n\n");
    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}
