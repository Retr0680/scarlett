#pragma once
#include "scarlett/diag/thunk_tracer.hpp"
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>

namespace scarlett::loader {

enum class LoadError : uint32_t {
    FileNotFound,
    InvalidPeSignature,
    Not64BitExecutable,
    VirtualAllocFailed,
    RelocationFailed,
    ImportResolutionFailed,
    SehRegistrationFailed,
    TlsInitializationFailed
};

struct LoadedModule {
    uint8_t*    image_base     = nullptr;
    size_t      image_size     = 0;
    void*       entry_point    = nullptr;
    uint32_t    tls_slot       = 0xFFFFFFFF;
    const void* tls_raw_start  = nullptr;
    size_t      tls_raw_size   = 0;
    size_t      tls_zero_size  = 0;
};

using ExportLookupFn = std::function<void*(std::string_view dll_name, std::string_view func_name)>;

class PeMapper {
public:
    explicit PeMapper(diag::SyscallTracer& tracer, ExportLookupFn hle_resolver)
        : tracer_(tracer), hle_resolver_(std::move(hle_resolver)) {}

    std::expected<LoadedModule, LoadError> MapImage(const std::filesystem::path& exe_path);

    // Must be called on the main thread and every newly spawned Title worker thread
    static void InitializeThreadTls(const LoadedModule& mod);

private:
    diag::SyscallTracer& tracer_;
    ExportLookupFn       hle_resolver_;
};

}