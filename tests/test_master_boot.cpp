#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

void TestShaderLifterCFG() {
    std::fprintf(stdout, "\n=== TESTING RDNA2 MACHINE CODE CFG RECONSTRUCTION ===\n");

    // Correctly structured GFX10.3 SOP1 / SOP2 binary sequences:
    // PC 0x00: 0xBEA40005 -> s_and_saveexec_b64 (SOP1, Opcode 0x24, dest: s[4:5])
    // PC 0x04: 0xBF820003 -> s_cbranch_vccnz to relative offset (splits the block)
    // PC 0x08: 0xBF800002 -> s_branch to target PC 0x14
    // PC 0x0C: 0x801F0004 -> s_andn2_b64 (emulates Else-path active join)
    // PC 0x10: 0xBF8C000C -> s_endpgm
    static const uint8_t mock_rdna2_shader[] = {
        0x05, 0x00, 0xA4, 0xBE, 
        0x03, 0x00, 0x82, 0xBF, 
        0x02, 0x00, 0x80, 0xBF, 
        0x04, 0x00, 0x1F, 0x80, 
        0x0C, 0x00, 0x8C, 0xBF  
    };

    scarlett::shader_lifter::Xs2CfgParser parser;
    auto blocks = parser.BuildControlFlowGraph(mock_rdna2_shader, sizeof(mock_rdna2_shader));
    parser.DumpCfg(blocks);
    
    assert(!blocks.empty());
    std::fprintf(stdout, "[TEST] Shader CFG parser successfully built %zu Basic Blocks.\n", blocks.size());

    // Run the divergence emulator pass over the CFG
    std::fprintf(stdout, "\n=== RUNNING GFX10 DIVERGENCE MASK EMULATOR PASS ===\n");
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

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}