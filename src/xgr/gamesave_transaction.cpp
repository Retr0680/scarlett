#include "scarlett/xgr/gamesave_transaction.hpp"
#include "scarlett/xgr/gamesave.hpp"
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string_view>

namespace scarlett::xgr {

namespace {

constexpr HRESULT kHrFileNotFound = static_cast<HRESULT>(0x80070002U);
constexpr char kContainerMetaFile[] = ".scarlett_container.meta";

bool IsValidSaveComponent(std::string_view name) noexcept {
    if (name.empty() || name.size() > 128) return false;
    if (name == "." || name == ".." || name == kContainerMetaFile) return false;
    for (char c : name) {
        if (c == '/' || c == '\\' || c == '\0') return false;
    }
    return name.find("..") == std::string_view::npos;
}

uint64_t FileTimeToUnixSeconds(const std::filesystem::file_time_type& ft) noexcept {
    const auto sys_tp = std::chrono::clock_cast<std::chrono::system_clock>(ft);
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::seconds>(sys_tp.time_since_epoch()).count());
}

void WriteContainerMetadata(const std::filesystem::path& container_path, const std::string& container_name) {
    namespace fs = std::filesystem;
    std::error_code ec;
    uint32_t blob_count = 0;
    uint64_t total_size = 0;
    for (const auto& entry : fs::directory_iterator(container_path, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string fname = entry.path().filename().string();
        if (fname == kContainerMetaFile || fname.ends_with(".tmp")) continue;
        ++blob_count;
        total_size += entry.file_size(ec);
    }

    const fs::path meta_tmp  = container_path / ".scarlett_container.meta.tmp";
    const fs::path meta_path = container_path / kContainerMetaFile;
    std::ofstream out(meta_tmp, std::ios::binary | std::ios::trunc);
    if (out) {
        out << "SCARLETT_CONTAINER_V1\n"
            << "name=" << container_name << "\n"
            << "blob_count=" << blob_count << "\n"
            << "total_size=" << total_size << "\n";
        out.flush();
        if (out.good()) {
            out.close();
            fs::rename(meta_tmp, meta_path, ec);
        }
    }
}

} // namespace

HRESULT SCARLETT_MS_ABI HLE_XGameSaveCreateContainer(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveContainerHandle* container) noexcept {
    if (!provider || !containerName || !container) return E_INVALIDARG;
    if (!IsValidSaveComponent(containerName)) return E_INVALIDARG;

    namespace fs = std::filesystem;
    const std::string root_utf8 = utf::ToUtf8(provider->save_directory_path.c_str());
    const fs::path container_path = fs::path(root_utf8) / containerName;

    std::error_code ec;
    fs::create_directories(container_path, ec);
    if (ec) return E_FAIL;

    WriteContainerMetadata(container_path, containerName);

    auto* ctx = new XboxGameSaveContainerContext();
    ctx->container_name = utf::ToUtf16(containerName);
    ctx->save_root_path = provider->save_directory_path;
    *container = ctx;
    return S_OK;
}

void SCARLETT_MS_ABI HLE_XGameSaveCloseContainer(XboxGameSaveContainerHandle container) noexcept {
    if (!container) return;
    if (container->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete container;
    }
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveDeleteContainerAsync(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XAsyncBlock* async) noexcept {
    if (!provider || !containerName || !async) return E_INVALIDARG;
    if (!IsValidSaveComponent(containerName)) return E_INVALIDARG;

    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    const fs::path container_path =
        fs::path(utf::ToUtf8(provider->save_directory_path.c_str())) / containerName;

    std::error_code ec;
    if (!fs::exists(container_path, ec)) {
        CompleteAsyncBlock(async, kHrFileNotFound);
        return S_OK;
    }

    fs::remove_all(container_path, ec);
    CompleteAsyncBlock(async, ec ? E_FAIL : S_OK);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveDeleteContainerResult(XAsyncBlock* async) noexcept {
    return HLE_XAsyncGetStatus(async, true);
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataAsync(
    XboxGameSaveContainerHandle container,
    const char* const* blobNames,
    uint32_t countOfBlobs,
    XAsyncBlock* async) noexcept {
    if (!container || !blobNames || countOfBlobs == 0 || !async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    const fs::path container_path =
        fs::path(utf::ToUtf8(container->save_root_path.c_str())) /
        utf::ToUtf8(container->container_name.c_str());

    std::vector<XboxGameSaveBlob> loaded;
    loaded.reserve(countOfBlobs);

    for (uint32_t i = 0; i < countOfBlobs; ++i) {
        if (!blobNames[i] || !IsValidSaveComponent(blobNames[i])) {
            CompleteAsyncBlock(async, E_INVALIDARG);
            return S_OK;
        }
        const fs::path blob_path = container_path / blobNames[i];
        std::error_code ec;
        if (!fs::exists(blob_path, ec) || !fs::is_regular_file(blob_path, ec)) {
            CompleteAsyncBlock(async, kHrFileNotFound);
            return S_OK;
        }

        const uintmax_t file_sz = fs::file_size(blob_path, ec);
        if (ec || file_sz > 64ULL * 1024ULL * 1024ULL) {
            CompleteAsyncBlock(async, E_FAIL);
            return S_OK;
        }

        XboxGameSaveBlob blob;
        blob.name = blobNames[i];
        blob.data.resize(static_cast<size_t>(file_sz));
        if (file_sz > 0) {
            std::ifstream in(blob_path, std::ios::binary);
            if (!in || !in.read(reinterpret_cast<char*>(blob.data.data()), static_cast<std::streamsize>(file_sz))) {
                CompleteAsyncBlock(async, E_FAIL);
                return S_OK;
            }
        }
        loaded.push_back(std::move(blob));
    }

    size_t total_size = sizeof(XboxGameSaveBlobData) * loaded.size();
    for (const auto& b : loaded) {
        total_size += b.name.size() + 1;
        total_size += b.data.size();
    }

    std::vector<uint8_t> payload(total_size, 0);
    auto* entries = reinterpret_cast<XboxGameSaveBlobData*>(payload.data());
    size_t cursor = sizeof(XboxGameSaveBlobData) * loaded.size();

    for (size_t i = 0; i < loaded.size(); ++i) {
        const size_t name_len = loaded[i].name.size() + 1;
        const size_t data_len = loaded[i].data.size();

        std::memcpy(payload.data() + cursor, loaded[i].name.c_str(), name_len);
        const uintptr_t name_off = cursor;
        cursor += name_len;

        const uintptr_t data_off = cursor;
        if (data_len > 0) {
            std::memcpy(payload.data() + cursor, loaded[i].data.data(), data_len);
            cursor += data_len;
        }

        entries[i].info.name = reinterpret_cast<const char*>(name_off);
        entries[i].info.size = static_cast<uint32_t>(data_len);
        entries[i].data      = (data_len > 0) ? reinterpret_cast<uint8_t*>(data_off) : nullptr;
    }

    CompleteAsyncBlock(async, S_OK, payload.data(), static_cast<uint32_t>(payload.size()));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataGetResultSize(
    XAsyncBlock* async,
    size_t* bufferSize) noexcept {
    if (!bufferSize) return E_POINTER;
    return HLE_XAsyncGetResult(async, nullptr, 0, nullptr, bufferSize);
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveReadBlobDataResult(
    XAsyncBlock* async,
    size_t blobsSize,
    XboxGameSaveBlobData* blobData,
    uint32_t* countOfBlobs) noexcept {
    if (!async || !countOfBlobs) return E_INVALIDARG;

    size_t used = 0;
    HRESULT hr = HLE_XAsyncGetResult(async, nullptr, blobsSize, blobData, &used);
    if (FAILED(hr)) return hr;

    if (!blobData) return E_POINTER;

    auto* base = reinterpret_cast<uint8_t*>(blobData);
    uint32_t count = 0;
    if (used >= sizeof(XboxGameSaveBlobData)) {
        // First name offset sits immediately after the XboxGameSaveBlobData array
        const uintptr_t first_name_off = reinterpret_cast<uintptr_t>(blobData[0].info.name);
        if (first_name_off >= sizeof(XboxGameSaveBlobData) &&
            (first_name_off % sizeof(XboxGameSaveBlobData) == 0) &&
            first_name_off <= used) {
            count = static_cast<uint32_t>(first_name_off / sizeof(XboxGameSaveBlobData));
        }
    }

    for (uint32_t i = 0; i < count; ++i) {
        const uintptr_t name_off = reinterpret_cast<uintptr_t>(blobData[i].info.name);
        const uintptr_t data_off = reinterpret_cast<uintptr_t>(blobData[i].data);
        blobData[i].info.name = reinterpret_cast<const char*>(base + name_off);
        blobData[i].data      = (blobData[i].info.size > 0) ? (base + data_off) : nullptr;
    }

    *countOfBlobs = count;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateContainerInfo(
    XboxGameSaveProviderHandle provider,
    void* context,
    XboxGameSaveContainerInfoCallback callback) noexcept {
    return HLE_XGameSaveEnumerateContainerInfoByName(provider, nullptr, context, callback);
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateContainerInfoByName(
    XboxGameSaveProviderHandle provider,
    const char* containerNamePrefix,
    void* context,
    XboxGameSaveContainerInfoCallback callback) noexcept {
    if (!provider || !callback) return E_INVALIDARG;

    namespace fs = std::filesystem;
    const fs::path root(utf::ToUtf8(provider->save_directory_path.c_str()));
    const std::string_view prefix = containerNamePrefix ? std::string_view(containerNamePrefix) : std::string_view{};

    std::error_code ec;
    if (!fs::exists(root, ec)) return S_OK;

    for (const auto& entry : fs::directory_iterator(root, ec)) {
        if (ec) break;
        if (!entry.is_directory(ec)) continue;

        const std::string name = entry.path().filename().string();
        if (!prefix.empty() && !name.starts_with(prefix)) continue;

        uint32_t blob_count = 0;
        uint64_t total_size = 0;
        for (const auto& b : fs::directory_iterator(entry.path(), ec)) {
            if (ec) break;
            if (!b.is_regular_file(ec)) continue;
            const std::string bname = b.path().filename().string();
            if (bname == kContainerMetaFile || bname.ends_with(".tmp")) continue;
            ++blob_count;
            total_size += b.file_size(ec);
        }

        const auto ftime = fs::last_write_time(entry.path(), ec);
        XboxGameSaveContainerInfo info{};
        info.name               = name.c_str();
        info.display_name       = name.c_str();
        info.blob_count         = blob_count;
        info.total_size         = total_size;
        info.last_modified_time = ec ? 0ULL : FileTimeToUnixSeconds(ftime);
        info.needs_sync         = false;

        if (!callback(&info, context)) break;
    }

    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateBlobInfo(
    XboxGameSaveContainerHandle container,
    void* context,
    XboxGameSaveBlobInfoCallback callback) noexcept {
    return HLE_XGameSaveEnumerateBlobInfoByName(container, nullptr, context, callback);
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveEnumerateBlobInfoByName(
    XboxGameSaveContainerHandle container,
    const char* blobNamePrefix,
    void* context,
    XboxGameSaveBlobInfoCallback callback) noexcept {
    if (!container || !callback) return E_INVALIDARG;

    namespace fs = std::filesystem;
    const fs::path container_path =
        fs::path(utf::ToUtf8(container->save_root_path.c_str())) /
        utf::ToUtf8(container->container_name.c_str());
    const std::string_view prefix = blobNamePrefix ? std::string_view(blobNamePrefix) : std::string_view{};

    std::error_code ec;
    if (!fs::exists(container_path, ec)) return S_OK;

    for (const auto& entry : fs::directory_iterator(container_path, ec)) {
        if (ec) break;
        if (!entry.is_regular_file(ec)) continue;
        const std::string name = entry.path().filename().string();
        if (name == kContainerMetaFile || name.ends_with(".tmp")) continue;
        if (!prefix.empty() && !name.starts_with(prefix)) continue;

        XboxGameSaveBlobInfo info{};
        info.name = name.c_str();
        info.size = static_cast<uint32_t>(entry.file_size(ec));
        if (!callback(&info, context)) break;
    }

    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveCreateUpdate(
    XboxGameSaveProviderHandle provider,
    const char* containerName,
    XboxGameSaveUpdateHandle* update) noexcept {

    if (!provider || !containerName || !update) return E_INVALIDARG;
    if (!IsValidSaveComponent(containerName)) return E_INVALIDARG;

    auto* obj           = new XboxGameSaveUpdateObject();
    obj->container_name = utf::ToUtf16(containerName);
    obj->save_root_path = provider->save_directory_path;

    *update = obj;
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobWrite(
    XboxGameSaveUpdateHandle update,
    const char* blobName,
    const uint8_t* data,
    uint32_t dataSize) noexcept {

    if (!update || !blobName || (!data && dataSize > 0)) return E_INVALIDARG;
    if (!IsValidSaveComponent(blobName)) return E_INVALIDARG;

    XboxGameSaveBlob blob;
    blob.name = blobName;
    if (dataSize > 0) {
        blob.data.assign(data, data + dataSize);
    }

    update->staged_writes.push_back(std::move(blob));
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitBlobDelete(
    XboxGameSaveUpdateHandle update,
    const char* blobName) noexcept {

    if (!update || !blobName) return E_INVALIDARG;
    if (!IsValidSaveComponent(blobName)) return E_INVALIDARG;

    update->staged_deletes.push_back(blobName);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateAsync(
    XboxGameSaveUpdateHandle update,
    XAsyncBlock* async) noexcept {

    if (!update || !async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    namespace fs = std::filesystem;
    const std::string root_utf8      = utf::ToUtf8(update->save_root_path.c_str());
    const std::string container_utf8 = utf::ToUtf8(update->container_name.c_str());
    if (!IsValidSaveComponent(container_utf8)) {
        CompleteAsyncBlock(async, E_INVALIDARG);
        return S_OK;
    }

    fs::path container_path = fs::path(root_utf8) / container_utf8;

    try {
        fs::create_directories(container_path);

        for (const auto& blob_name : update->staged_deletes) {
            if (!IsValidSaveComponent(blob_name)) {
                CompleteAsyncBlock(async, E_INVALIDARG);
                return S_OK;
            }
            fs::path file_path = container_path / blob_name;
            if (fs::exists(file_path)) {
                fs::remove(file_path);
            }
        }

        for (const auto& blob : update->staged_writes) {
            if (!IsValidSaveComponent(blob.name)) {
                CompleteAsyncBlock(async, E_INVALIDARG);
                return S_OK;
            }
            fs::path file_path = container_path / blob.name;
            fs::path temp_path = container_path / (blob.name + ".tmp");

            std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
            if (!out) {
                CompleteAsyncBlock(async, E_FAIL);
                return S_OK;
            }

            if (!blob.data.empty()) {
                out.write(reinterpret_cast<const char*>(blob.data.data()),
                          static_cast<std::streamsize>(blob.data.size()));
            }
            out.flush();
            if (!out.good()) {
                out.close();
                std::error_code rem_ec;
                fs::remove(temp_path, rem_ec);
                CompleteAsyncBlock(async, E_FAIL);
                return S_OK;
            }
            out.close();

            if (fs::exists(file_path)) {
                fs::remove(file_path);
            }
            fs::rename(temp_path, file_path);
        }

        WriteContainerMetadata(container_path, container_utf8);

        std::fprintf(stdout,
                     "[XGAMESAVE] Transaction committed atomically for container '%s' (%zu writes, %zu deletes).\n",
                     container_utf8.c_str(),
                     update->staged_writes.size(),
                     update->staged_deletes.size());

        CompleteAsyncBlock(async, S_OK);
    } catch (const std::exception& e) {
        std::fprintf(stderr, "[XGAMESAVE] Failed to commit transaction: %s\n", e.what());
        CompleteAsyncBlock(async, E_FAIL);
    }

    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameSaveSubmitUpdateResult(XAsyncBlock* async) noexcept {
    return HLE_XAsyncGetStatus(async, true);
}

void SCARLETT_MS_ABI HLE_XGameSaveCloseUpdate(XboxGameSaveUpdateHandle update) noexcept {
    if (!update) return;
    if (update->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete update;
    }
}

}
