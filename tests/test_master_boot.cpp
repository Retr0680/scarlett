#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include "scarlett/shader_lifter/xs2_cfg_parser.hpp"
#include "scarlett/shader_lifter/xs2_divergence_emulator.hpp" // <--- ADD THIS INCLUDE
#include <cassert>
#include <cstdio>
#include <vector>

void TestShaderLifterCFG() {
    std::fprintf(stdout, "\n=== TESTING RDNA2 MACHINE CODE CFG RECONSTRUCTION ===\n");

    // Simulated RDNA2 hardware bytecode stream:
    // PC 0x00: s_and_saveexec_b64 s[4:5], s[4:5] -> Divergent Fork
    // PC 0x04: s_cbranch_vccnz relative offset to target PC 0x14
    // PC 0x08: s_branch relative offset to target PC 0x14
    // PC 0x0C: s_nop (generic)
    // PC 0x10: s_endpgm
    static const uint8_t mock_rdna2_shader[] = {
        0x00, 0x00, 0x80, 0xBE, 
        0x03, 0x00, 0x82, 0xBF, 
        0x01, 0x00, 0x80, 0xBF, 
        0x00, 0x00, 0x00, 0x00, 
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

    // 1. Mount virtual filesystem drives G:\ (Read-Only package) and T:\ (Writable persistent cache)
    scarlett::xstorage::VirtualVolumeRouter::Initialize(std::filesystem::current_path());

    // 2. Initialize contiguous MEM_GRAPHICS Virtual Address Management Space
    scarlett::vmem::UnifiedMemoryManager vmem;
    auto init_res = vmem.Initialize();
    assert(init_res.has_value());
    std::fprintf(stdout, "[TEST] 64 GB Virtual Arena reserved at base %p\n", vmem.GetArenaBase());

    // 3. Initialize Master Asynchronous Work Task Dispatcher (XTaskQueue)
    scarlett::xgr::XTaskQueueHandle queue = nullptr;
    HRESULT hr = scarlett::xgr::HLE_XTaskQueueCreate(
        scarlett::xgr::XTaskQueueDispatchMode::Manual,
        scarlett::xgr::XTaskQueueDispatchMode::Manual,
        &queue);
    assert(SUCCEEDED(hr));

    // 4. Simulate a user requesting a GDK Secure authentication token (2-byte UTF-16 u"...")
    scarlett::xgr::XAsyncBlock token_async{};
    token_async.queue = queue;

    hr = scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Async(
        1, u"https://title.auth.xboxlive.com", u"POST", u"", 0, nullptr, &token_async);
    assert(SUCCEEDED(hr));

    // Dispatch the task work queue to resolve the async callback
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Work, 0);
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Completion, 0);

    // Retrieve and verify payload
    std::vector<uint8_t> buffer(512);
    scarlett::xgr::XboxTokenAndSignature* token_data = nullptr;
    size_t used_bytes = 0;
    hr = scarlett::xgr::HLE_XUserGetTokenAndSignatureUtf16Result(
        &token_async, buffer.size(), buffer.data(), &token_data, &used_bytes);
    assert(SUCCEEDED(hr));
    std::fprintf(stdout, "[TEST] Successfully Brokered Token (%zu bytes): %s\n",
                 used_bytes, scarlett::utf::ToUtf8(token_data->token).c_str());

    // 5. Initialize transactional Save Game Providers
    scarlett::xgr::XAsyncBlock save_async{};
    save_async.queue = queue;

    hr = scarlett::xgr::HLE_XGameSaveInitializeProviderAsync("SCID_RETAIL_123", "SCID", 0x1, &save_async);
    assert(SUCCEEDED(hr));

    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Work, 0);
    scarlett::xgr::HLE_XTaskQueueDispatch(queue, scarlett::xgr::XTaskQueuePort::Completion, 0);

    scarlett::xgr::XboxGameSaveProviderHandle provider = nullptr;
    hr = scarlett::xgr::HLE_XGameSaveInitializeProviderResult(&save_async, &provider);
    assert(SUCCEEDED(hr));

    // 6. Submit a transactional file update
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

    // 7. Exercise GFX10.3 RDNA2 Machine Code Parser
    TestShaderLifterCFG();

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}