#pragma once
#include "scarlett/xgr/xtaskqueue.hpp"
#include <string>
#include <vector>
#include <mutex>
#include <expected>

namespace scarlett::xgr {

struct XboxGameSaveBlob {
    std::string name;
    std::vector<uint8_t> data;
};

struct XboxGameSaveUpdateObject {
    uint32_t              magic = 0x53555044; // 'SUPD' (Save Update)
    std::atomic<uint32_t> ref_count{1};
    std::wstring          container_name;
    std::wstring          save_root_path;
    std::vector<XboxGameSaveBlob> staged_writes;
    std::vector<std::string> staged_deletes;
};
using XboxGameSaveUpdateHandle = XboxGameSaveUpdateObject*;

struct XboxGameSaveContainerContext {
    uint32_t              magic = 0x53434F4E; // 'SCON' (Save Container)
    std::atomic<uint32_t> ref_count{1};
    std::wstring          container_name;
    std::wstring          save_root_path;
};
using XboxGameSaveContainerHandle = XboxGameSaveContainerContext*;

// Transactional Game Core save APIs
HRESULT __stdcall HLE_XGameSaveCreateUpdate(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveUpdateHandle* update) noexcept;

HRESULT __stdcall HLE_XGameSaveSubmitBlobWrite(
    XboxGameSaveUpdateHandle update,
    const char* blobName,
    const uint8_t* data,
    uint32_t dataSize) noexcept;

HRESULT __stdcall HLE_XGameSaveSubmitBlobDelete(
    XboxGameSaveUpdateHandle update,
    const char* blobName) noexcept;

HRESULT __stdcall HLE_XGameSaveSubmitUpdateAsync(
    XboxGameSaveUpdateHandle update,
    XAsyncBlock* async) noexcept;

HRESULT __stdcall HLE_XGameSaveSubmitUpdateResult(
    XAsyncBlock* async) noexcept;

void __stdcall HLE_XGameSaveCloseUpdate(
    XboxGameSaveUpdateHandle update) noexcept;

}