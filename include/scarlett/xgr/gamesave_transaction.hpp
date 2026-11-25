#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include <string>
#include <vector>
#include <mutex>
#include <expected>

namespace scarlett::xgr {

struct XboxGameSaveBlob {
    std::string          name;
    std::vector<uint8_t> data;
};

struct XboxGameSaveUpdateObject {
    uint32_t                      magic = 0x53555044; // 'SUPD'
    std::atomic<uint32_t>         ref_count{1};
    std::wstring                  container_name;
    std::wstring                  save_root_path;
    std::vector<XboxGameSaveBlob> staged_writes;
    std::vector<std::string>      staged_deletes;
};
using XboxGameSaveUpdateHandle = XboxGameSaveUpdateObject*;

struct XboxGameSaveContainerContext {
    uint32_t              magic = 0x53434F4E; // 'SCON'
    std::atomic<uint32_t> ref_count{1};
    std::wstring          container_name;
    std::wstring          save_root_path;
};
using XboxGameSaveContainerHandle = XboxGameSaveContainerContext*;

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