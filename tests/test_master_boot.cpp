#include "scarlett/vmem/unified_memory.hpp"
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/token_broker.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <cassert>
#include <cstdio>
#include <vector>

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

    // Retrieve and verify payload (now 340 bytes with true 2-byte char16_t!)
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

    std::fprintf(stdout, "=== ALL MASTER RUNTIME INTEGRATION CHECKS PASSED ===\n");
    return 0;
}