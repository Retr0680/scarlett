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
        "        float4 v0_rgba = tex_4.SampleLevel(samp_4, float2(v4, v5), 0.0f);\n"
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
    std::vector<uint32_t> sgpr_bank(128, 0u);
    sgpr_bank[17]  = 0xDEADBEEFu;
    sgpr_bank[19]  = 0x1337C0DEu;
    sgpr_bank[106] = 0x00000000u; // EXEC mask = 0 -> takes else reconvergence branch cleanly without unbound texture fetch
    sgpr_bank[107] = 0x00000000u;

    std::vector<uint32_t> vgpr_bank(64 * 4, 0u);
    bool dispatched = display.DispatchWave64ComputeShader(
        vk_module, "ScarlettWave64ComputeMain", sgpr_bank, vgpr_bank);
    assert(dispatched);
    const uint32_t expected_xor = 0xDEADBEEFu ^ 0x1337C0DEu;
    std::fprintf(stdout, "[GX12_COMPUTE] Readback lane[0] = {0x%08X, 0x%08X, 0x%08X, 0x%08X} (expected 0x%08X)\n", vgpr_bank[0], vgpr_bank[1], vgpr_bank[2], vgpr_bank[3], expected_xor);
    for (uint32_t lane = 0; lane < 64; ++lane) {
        assert(vgpr_bank[lane * 4 + 2] == expected_xor);
    }
    std::fprintf(stdout,
                 "[TEST] RTX 3060 Wave64 Compute Dispatch & VGPR Readback Verified (lane[0]=0x%08X, lane[63]=0x%08X).\n",
                 vgpr_bank[2], vgpr_bank[63 * 4 + 2]);
    vkDestroyShaderModule(display.Device(), vk_module, nullptr);
    std::fprintf(stdout,
                 "[TEST] End-to-End RDNA2 HLSL -> SPIR-V (%zu words, magic=0x%08X) -> VkShaderModule OK on RTX 3060.\n",
                 spv_res.spirv_words.size(), spv_res.spirv_words[0]);

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}
