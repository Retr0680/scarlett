#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace scarlett::loader {

struct ResolvedPackageTarget {
    std::filesystem::path executable_path;
    std::filesystem::path package_root;       // Bound to G:
    std::filesystem::path content_root;       // Bound to D:
    std::filesystem::path title_storage_root; // Bound to T:
    std::filesystem::path scratch_root;       // Bound to S:
    bool                  is_directory_package = false;
    bool                  is_xvc_package       = false;
};

struct MappedSectionInfo {
    std::string name;
    uint64_t    guest_va      = 0;
    uint32_t    virtual_size  = 0;
    uint32_t    characteristics = 0;
};

struct LoadedImage {
    std::string                      module_name;
    uint64_t                         mapped_base      = 0;
    uint64_t                         entry_point_va   = 0;
    uint32_t                         size_of_image    = 0;
    bool                             from_xvc_package = false;
    uint32_t                         relocs_applied   = 0;
    uint32_t                         imports_resolved = 0;
    uint32_t                         unresolved_count = 0;
    uint64_t                         tls_template_va  = 0;
    uint32_t                         tls_template_size = 0;
    uint32_t                         tls_zero_fill    = 0;
    uint64_t                         tls_callbacks_va = 0;
    std::vector<MappedSectionInfo>   sections;
    std::vector<std::string>         unresolved_imports;
    std::unordered_map<std::string, uint64_t> exports;
};

struct UnresolvedImportDiagnostic {
    std::string module_name;
    std::string symbol_name;
    uint64_t    call_count = 0;
};

class PeXvcLoader {
public:
    PeXvcLoader();
    ~PeXvcLoader();

    void RegisterHleThunk(const std::string& module_name, const std::string& symbol_name, uint64_t host_thunk_addr);

    void SetAllowUnresolvedImports(bool allow) noexcept { allow_unresolved_imports_ = allow; }
    [[nodiscard]] bool AllowUnresolvedImports() const noexcept { return allow_unresolved_imports_; }

    [[nodiscard]] bool LoadFromMemory(
        std::span<const uint8_t> image_bytes,
        uint64_t target_guest_base,
        LoadedImage& out_image,
        const std::string& module_name = "main.exe") const;

    [[nodiscard]] bool LoadFromFile(
        const std::string& host_path,
        uint64_t target_guest_base,
        LoadedImage& out_image) const;

    [[nodiscard]] static bool ResolvePackageTarget(
        const std::filesystem::path& input_path,
        ResolvedPackageTarget& out_target);

    // Dynamic module / export lookup helpers backed by loaded PE32+ images & HLE thunks
    [[nodiscard]] uint64_t FindThunkAddress(std::string_view module_name, std::string_view symbol_name) const;
    [[nodiscard]] void* GetLoadedModuleHandle(std::string_view module_name) const;
    [[nodiscard]] void* LoadDynamicModule(std::string_view module_name);
    [[nodiscard]] uint64_t LookupModuleExport(void* hmodule, std::string_view symbol_or_ordinal) const;

    [[nodiscard]] std::vector<UnresolvedImportDiagnostic> GetUnresolvedImportDiagnostics() const;
    void ClearDiagnostics() const;

    static void SetActiveLoader(PeXvcLoader* loader) noexcept;
    static PeXvcLoader* GetActiveLoader() noexcept;

private:
    std::unordered_map<std::string, uint64_t> thunk_table_;
    bool allow_unresolved_imports_ = true;
    uint64_t next_dynamic_image_base_ = 0x020004800000ULL;
};

} // namespace scarlett::loader
