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
    uint64_t                         mapped_base      = 0;
    uint64_t                         entry_point_va   = 0;
    uint32_t                         size_of_image    = 0;
    bool                             from_xvc_package = false;
    uint32_t                         relocs_applied   = 0;
    uint32_t                         imports_resolved = 0;
    std::vector<MappedSectionInfo> sections;
};

class PeXvcLoader {
public:
    PeXvcLoader();

    void RegisterHleThunk(const std::string& module_name, const std::string& symbol_name, uint64_t host_thunk_addr);

    [[nodiscard]] bool LoadFromMemory(
        std::span<const uint8_t> image_bytes,
        uint64_t target_guest_base,
        LoadedImage& out_image) const;

    [[nodiscard]] bool LoadFromFile(
        const std::string& host_path,
        uint64_t target_guest_base,
        LoadedImage& out_image) const;

    [[nodiscard]] static bool ResolvePackageTarget(
        const std::filesystem::path& input_path,
        ResolvedPackageTarget& out_target);

private:
    std::unordered_map<std::string, uint64_t> thunk_table_;
};

} // namespace scarlett::loader
