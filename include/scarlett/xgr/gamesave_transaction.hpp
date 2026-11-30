#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include <cstdint>
#include <string>
#include <vector>

namespace scarlett::xgr {

struct XboxGameSaveBlob {
    std::string          name;
    std::vector<uint8_t> data;
};

struct XboxGameSaveBlobInfo {
    const char* name;
    uint32_t    size;
};

struct XboxGameSaveBlobData {
    XboxGameSaveBlobInfo info;
    uint8_t*             data;
};

struct XboxGameSaveContainerInfo {
    const char* name;
    const char* display_name;
    uint32_t    blob_count;
    uint64_t    total_size;
    uint64_t    last_modified_time;
    bool        needs_sync;
};

using XboxGameSaveContainerInfoCallback =
    bool(SCARLETT_MS_ABI *)(const XboxGameSaveContainerInfo* container, void* context);
using XboxGameSaveBlobInfoCallback =
    bool(SCARLETT_MS_ABI *)(const XboxGameSaveBlobInfo* blob, void* context);

struct XboxGameSaveUpdateObject {
    uint32_t                      magic = 0x53555044; // 'SUPD'
    std::atomic<uint32_t>         ref_count{1};
    std::u16string                container_name;
    std::u16string                save_root_path;
    std::vector<XboxGameSaveBlob> staged_writes;
    std::vector<std::string>      staged_deletes;
};
using XboxGameSaveUpdateHandle = XboxGameSaveUpdateObject*;

struct XboxGameSaveContainerContext {
    uint32_t              magic = 0x53434F4E; // 'SCON'
    std::atomic<uint32_t> ref_count{1};
    std::u16string        container_name;
    std::u16string        save_root_path;
};
using XboxGameSaveContainerHandle = XboxGameSaveContainerContext*;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveCreateContainer(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveContainerHandle* container) noexcept;

void SCARLETT_MS_ABI HLE_XGameSaveCloseContainer(
    XboxGameSaveContainerHandle container) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveDeleteContainerAsync(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveDeleteContainerResult(
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataAsync(
    XboxGameSaveContainerHandle container,
    const char* const* blobNames,
    uint32_t countOfBlobs,
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataGetResultSize(
    XAsyncBlock* async,
    size_t* bufferSize) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataResult(
    XAsyncBlock* async,
    size_t blobsSize,
    XboxGameSaveBlobData* blobData,
    uint32_t* countOfBlobs) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateContainerInfo(
    XboxGameSaveProviderHandle provider,
    void* context,
    XboxGameSaveContainerInfoCallback callback) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateContainerInfoByName(
    XboxGameSaveProviderHandle provider,
    const char* containerNamePrefix,
    void* context,
    XboxGameSaveContainerInfoCallback callback) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateBlobInfo(
    XboxGameSaveContainerHandle container,
    void* context,
    XboxGameSaveBlobInfoCallback callback) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateBlobInfoByName(
    XboxGameSaveContainerHandle container,
    const char* blobNamePrefix,
    void* context,
    XboxGameSaveBlobInfoCallback callback) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveCreateUpdate(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveUpdateHandle* update) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobWrite(
    XboxGameSaveUpdateHandle update,
    const char* blobName,
    const uint8_t* data,
    uint32_t dataSize) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobDelete(
    XboxGameSaveUpdateHandle update,
    const char* blobName) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateAsync(
    XboxGameSaveUpdateHandle update,
    XAsyncBlock* async) noexcept;

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateResult(
    XAsyncBlock* async) noexcept;

void SCARLETT_MS_ABI HLE_XGameSaveCloseUpdate(
    XboxGameSaveUpdateHandle update) noexcept;

}
