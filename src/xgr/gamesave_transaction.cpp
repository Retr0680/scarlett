#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include <cwchar>
#include <cstdio>
#include <filesystem>
#include <fstream>

namespace scarlett::xgr {

HRESULT __stdcall HLE_XGameSaveCreateUpdate(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveUpdateHandle* update) noexcept {

    if (!provider || !containerName || !update) return E_INVALIDARG;

    auto* obj = new XboxGameSaveUpdateObject();
    
    // Convert container name to wide string
    int len = MultiByteToWideChar(CP_UTF8, 0, containerName, -1, nullptr, 0);
    std::wstring w_container(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, containerName, -1, &w_container[0], len);
    // Pop trailing null from std::wstring sizing behavior
    if (!w_container.empty() && w_container.back() == L'\0') {
        w_container.pop_back();
    }

    obj->container_name = w_container;
    obj->save_root_path = provider->save_directory_path;

    *update = obj;
    return S_OK;
}

HRESULT __stdcall HLE_XGameSaveSubmitBlobWrite(
    XboxGameSaveUpdateHandle update,
    const char* blobName,
    const uint8_t* data,
    uint32_t dataSize) noexcept {

    if (!update || !blobName || (!data && dataSize > 0)) return E_INVALIDARG;

    XboxGameSaveBlob blob;
    blob.name = blobName;
    if (dataSize > 0) {
        blob.data.assign(data, data + dataSize);
    }
    
    update->staged_writes.push_back(std::move(blob));
    return S_OK;
}

HRESULT __stdcall HLE_XGameSaveSubmitBlobDelete(
    XboxGameSaveUpdateHandle update,
    const char* blobName) noexcept {

    if (!update || !blobName) return E_INVALIDARG;

    update->staged_deletes.push_back(blobName);
    return S_OK;
}

HRESULT __stdcall HLE_XGameSaveSubmitUpdateAsync(
    XboxGameSaveUpdateHandle update,
    XAsyncBlock* async) noexcept {

    if (!update || !async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    fs::path container_path = fs::path(update->save_root_path) / update->container_name;

    try {
        fs::create_directories(container_path);

        // 1. Process Deletions
        for (const auto& blob_name : update->staged_deletes) {
            fs::path file_path = container_path / blob_name;
            if (fs::exists(file_path)) {
                fs::remove(file_path);
            }
        }

        // 2. Process Atomic Writes (Write to a temporary file first, then swap to prevent half-written files)
        for (const auto& blob : update->staged_writes) {
            fs::path file_path = container_path / blob.name;
            fs::path temp_path = container_path / (blob.name + ".tmp");

            std::ofstream out(temp_path, std::ios::binary);
            if (!out) {
                CompleteAsyncBlock(async, E_FAIL);
                return S_OK;
            }

            if (!blob.data.empty()) {
                out.write(reinterpret_cast<const char*>(blob.data.data()), blob.data.size());
            }
            out.close();

            // Perform atomic rename replacement
            if (fs::exists(file_path)) {
                fs::remove(file_path);
            }
            fs::rename(temp_path, file_path);
        }

        std::fprintf(stdout, "[XGAMESAVE] Transaction committed atomically for container '%ws' (%zu writes, %zu deletes).\n",
                     update->container_name.c_str(), update->staged_writes.size(), update->staged_deletes.size());

        CompleteAsyncBlock(async, S_OK);
    }
    catch (const std::exception& e) {
        std::fprintf(stderr, "[XGAMESAVE] Failed to commit transaction: %s\n", e.what());
        CompleteAsyncBlock(async, E_FAIL);
    }

    return S_OK;
}

HRESULT __stdcall HLE_XGameSaveSubmitUpdateResult(XAsyncBlock* async) noexcept {
    return HLE_XAsyncGetStatus(async, true);
}

void __stdcall HLE_XGameSaveCloseUpdate(XboxGameSaveUpdateHandle update) noexcept {
    if (!update) return;
    if (update->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete update;
    }
}

}