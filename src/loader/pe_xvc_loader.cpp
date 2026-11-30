#include "scarlett/loader/pe_xvc_loader.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sys/mman.h>

namespace scarlett::loader {

namespace {

#pragma pack(push, 1)
struct DosHeader {
    uint16_t e_magic;
    uint8_t  pad[58];
    uint32_t e_lfanew;
};

struct CoffHeader {
    uint16_t machine;
    uint16_t number_of_sections;
    uint32_t time_date_stamp;
    uint32_t pointer_to_symbol_table;
    uint32_t number_of_symbols;
    uint16_t size_of_optional_header;
    uint16_t characteristics;
};

struct DataDirectory {
    uint32_t virtual_address;
    uint32_t size;
};

struct OptionalHeader64 {
    uint16_t      magic;
    uint8_t       major_linker;
    uint8_t       minor_linker;
    uint32_t      size_of_code;
    uint32_t      size_of_initialized_data;
    uint32_t      size_of_uninitialized_data;
    uint32_t      address_of_entry_point;
    uint32_t      base_of_code;
    uint64_t      image_base;
    uint32_t      section_alignment;
    uint32_t      file_alignment;
    uint16_t      os_major, os_minor, img_major, img_minor, sub_major, sub_minor;
    uint32_t      win32_version;
    uint32_t      size_of_image;
    uint32_t      size_of_headers;
    uint32_t      checksum;
    uint16_t      subsystem;
    uint16_t      dll_characteristics;
    uint64_t      stack_reserve, stack_commit, heap_reserve, heap_commit;
    uint32_t      loader_flags;
    uint32_t      number_of_rva_and_sizes;
    DataDirectory data_directories[16];
};

struct SectionHeader {
    char     name[8];
    uint32_t virtual_size;
    uint32_t virtual_address;
    uint32_t size_of_raw_data;
    uint32_t pointer_to_raw_data;
    uint32_t pointer_to_relocations;
    uint32_t pointer_to_linenumbers;
    uint16_t number_of_relocations;
    uint16_t number_of_linenumbers;
    uint32_t characteristics;
};

struct ImportDescriptor {
    uint32_t original_first_thunk;
    uint32_t time_date_stamp;
    uint32_t forwarder_chain;
    uint32_t name_rva;
    uint32_t first_thunk;
};

struct BaseRelocBlock {
    uint32_t page_rva;
    uint32_t block_size;
};
#pragma pack(pop)

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

uint64_t DefaultHleStubEntry() {
    return 0;
}

} // namespace

PeXvcLoader::PeXvcLoader() {
    const uint64_t stub_addr = reinterpret_cast<uint64_t>(&DefaultHleStubEntry);
    RegisterHleThunk("kernelx.dll", "VirtualAlloc", stub_addr + 0x10);
    RegisterHleThunk("kernelx.dll", "CreateThread", stub_addr + 0x20);
    RegisterHleThunk("kernelx.dll", "QueryPerformanceCounter", stub_addr + 0x30);
    RegisterHleThunk("d3d12_x.dll", "D3D12XboxCreateDevice", stub_addr + 0x40);
    RegisterHleThunk("d3d12.dll",   "D3D12CreateDevice", stub_addr + 0x40);
    RegisterHleThunk("xg_x.dll",    "XGCreateTexture2DComputer", stub_addr + 0x50);
}

void PeXvcLoader::RegisterHleThunk(const std::string& module_name, const std::string& symbol_name, uint64_t host_thunk_addr) {
    thunk_table_[ToLowerAscii(module_name) + "!" + symbol_name] = host_thunk_addr;
}

bool PeXvcLoader::LoadFromMemory(
    std::span<const uint8_t> image_bytes,
    uint64_t target_guest_base,
    LoadedImage& out_image) const {
    out_image = LoadedImage{};
    size_t pe_offset = 0;

    // Detect XVC/XVD container header ("msft-xvd" signature at offset 0x200)
    if (image_bytes.size() >= 0x1040 && std::memcmp(image_bytes.data() + 0x200, "msft-xvd", 8) == 0) {
        out_image.from_xvc_package = true;
        pe_offset = 0x1000;
        // Fallback scan for page-aligned embedded PE32+ executable inside larger XVC containers
        auto has_pe32_plus_at = [&](size_t off) -> bool {
            if (off + sizeof(DosHeader) > image_bytes.size()) return false;
            const auto* d = reinterpret_cast<const DosHeader*>(image_bytes.data() + off);
            if (d->e_magic != 0x5A4DU || d->e_lfanew < sizeof(DosHeader)) return false;
            if (off + d->e_lfanew + 4 + sizeof(CoffHeader) + sizeof(OptionalHeader64) > image_bytes.size()) return false;
            const uint8_t* nt = image_bytes.data() + off + d->e_lfanew;
            if (std::memcmp(nt, "PE\0\0", 4) != 0) return false;
            const auto* cf = reinterpret_cast<const CoffHeader*>(nt + 4);
            const auto* op = reinterpret_cast<const OptionalHeader64*>(nt + 4 + sizeof(CoffHeader));
            return cf->machine == 0x8664U && op->magic == 0x020BU;
        };
        if (!has_pe32_plus_at(pe_offset)) {
            for (size_t scan = 0x1000; scan + sizeof(DosHeader) <= image_bytes.size(); scan += 0x1000) {
                if (has_pe32_plus_at(scan)) {
                    pe_offset = scan;
                    break;
                }
            }
        }
    }

    if (image_bytes.size() < pe_offset + sizeof(DosHeader)) return false;
    const uint8_t* base_ptr = image_bytes.data() + pe_offset;
    const size_t   avail    = image_bytes.size() - pe_offset;

    const auto* dos = reinterpret_cast<const DosHeader*>(base_ptr);
    if (dos->e_magic != 0x5A4DU) return false; // "MZ"
    if (avail < dos->e_lfanew + 4 + sizeof(CoffHeader) + sizeof(OptionalHeader64)) return false;

    const uint8_t* nt_ptr = base_ptr + dos->e_lfanew;
    if (std::memcmp(nt_ptr, "PE\0\0", 4) != 0) return false;

    const auto* coff = reinterpret_cast<const CoffHeader*>(nt_ptr + 4);
    if (coff->machine != 0x8664U) return false; // AMD64 (Zen 2)

    const auto* opt = reinterpret_cast<const OptionalHeader64*>(nt_ptr + 4 + sizeof(CoffHeader));
    if (opt->magic != 0x020BU || opt->size_of_image == 0) return false; // PE32+

    const size_t aligned_image_size = (static_cast<size_t>(opt->size_of_image) + 0xFFFULL) & ~0xFFFULL;
    if (mprotect(reinterpret_cast<void*>(target_guest_base), aligned_image_size, PROT_READ | PROT_WRITE) != 0) {
        return false;
    }
    std::memset(reinterpret_cast<void*>(target_guest_base), 0, aligned_image_size);

    // Copy PE headers
    const size_t hdr_copy = std::min<size_t>(opt->size_of_headers, avail);
    std::memcpy(reinterpret_cast<void*>(target_guest_base), base_ptr, hdr_copy);

    // Map sections (.text, .rdata, .data, etc.) into the 64 GB guest virtual arena
    const auto* sec_table = reinterpret_cast<const SectionHeader*>(
        nt_ptr + 4 + sizeof(CoffHeader) + coff->size_of_optional_header);
    for (uint16_t i = 0; i < coff->number_of_sections; ++i) {
        const SectionHeader& sh = sec_table[i];
        if (sh.virtual_address + sh.virtual_size > aligned_image_size) return false;
        uint8_t* dst = reinterpret_cast<uint8_t*>(target_guest_base + sh.virtual_address);
        const size_t raw_copy = std::min<size_t>(sh.size_of_raw_data, sh.virtual_size);
        if (raw_copy > 0 && sh.pointer_to_raw_data + raw_copy <= avail) {
            std::memcpy(dst, base_ptr + sh.pointer_to_raw_data, raw_copy);
        }
        char sec_name[9]{};
        std::memcpy(sec_name, sh.name, 8);
        out_image.sections.push_back(MappedSectionInfo{
            .name = sec_name,
            .guest_va = target_guest_base + sh.virtual_address,
            .virtual_size = sh.virtual_size,
            .characteristics = sh.characteristics
        });
    }

    // Apply 64-bit base relocations (DIR64)
    const int64_t delta = static_cast<int64_t>(target_guest_base) - static_cast<int64_t>(opt->image_base);
    const DataDirectory reloc_dir = opt->data_directories[5];
    if (delta != 0 && reloc_dir.virtual_address != 0 && reloc_dir.size >= sizeof(BaseRelocBlock)) {
        size_t offset = 0;
        while (offset + sizeof(BaseRelocBlock) <= reloc_dir.size) {
            const auto* blk = reinterpret_cast<const BaseRelocBlock*>(
                target_guest_base + reloc_dir.virtual_address + offset);
            if (blk->block_size < sizeof(BaseRelocBlock)) break;
            const size_t entry_cnt = (blk->block_size - sizeof(BaseRelocBlock)) / sizeof(uint16_t);
            const auto* entries = reinterpret_cast<const uint16_t*>(blk + 1);
            for (size_t e = 0; e < entry_cnt; ++e) {
                const uint16_t type = entries[e] >> 12;
                const uint16_t off  = entries[e] & 0x0FFFU;
                if (type == 10U) { // IMAGE_REL_BASED_DIR64
                    auto* patch_va = reinterpret_cast<uint64_t*>(target_guest_base + blk->page_rva + off);
                    *patch_va = static_cast<uint64_t>(static_cast<int64_t>(*patch_va) + delta);
                    ++out_image.relocs_applied;
                }
            }
            offset += blk->block_size;
        }
    }

    // Resolve kernel / D3D12X import thunks into the Import Address Table (IAT)
    const DataDirectory imp_dir = opt->data_directories[1];
    if (imp_dir.virtual_address != 0 && imp_dir.size >= sizeof(ImportDescriptor)) {
        const auto* desc = reinterpret_cast<const ImportDescriptor*>(target_guest_base + imp_dir.virtual_address);
        while (desc->name_rva != 0 && desc->first_thunk != 0) {
            const char* mod_raw = reinterpret_cast<const char*>(target_guest_base + desc->name_rva);
            const std::string mod_lower = ToLowerAscii(mod_raw);
            const uint32_t lookup_rva = desc->original_first_thunk ? desc->original_first_thunk : desc->first_thunk;
            const auto* lookup = reinterpret_cast<const uint64_t*>(target_guest_base + lookup_rva);
            auto* iat = reinterpret_cast<uint64_t*>(target_guest_base + desc->first_thunk);

            for (size_t idx = 0; lookup[idx] != 0; ++idx) {
                const uint64_t thunk_val = lookup[idx];
                std::string sym_name;
                if ((thunk_val & (1ULL << 63)) != 0) {
                    sym_name = "#" + std::to_string(thunk_val & 0xFFFFULL);
                } else {
                    const uint32_t hint_name_rva = static_cast<uint32_t>(thunk_val & 0x7FFFFFFFULL);
                    sym_name = reinterpret_cast<const char*>(target_guest_base + hint_name_rva + 2);
                }
                const std::string key = mod_lower + "!" + sym_name;
                const auto it = thunk_table_.find(key);
                const uint64_t resolved = (it != thunk_table_.end())
                    ? it->second
                    : reinterpret_cast<uint64_t>(&DefaultHleStubEntry);
                iat[idx] = resolved;
                ++out_image.imports_resolved;
                std::fprintf(stdout, "[PE_XVC] Resolved Import %s!%s -> 0x%012llX\n",
                             mod_raw, sym_name.c_str(), static_cast<unsigned long long>(resolved));
            }
            ++desc;
        }
    }

    // Apply final page protections (.text -> RX, .rdata -> R)
    for (const auto& sec : out_image.sections) {
        const size_t sec_aligned = (static_cast<size_t>(sec.virtual_size) + 0xFFFULL) & ~0xFFFULL;
        if (sec_aligned == 0) continue;
        int prot = PROT_READ;
        if ((sec.characteristics & 0x20000000U) != 0) prot |= PROT_EXEC;
        if ((sec.characteristics & 0x80000000U) != 0) prot |= PROT_WRITE;
        mprotect(reinterpret_cast<void*>(sec.guest_va), sec_aligned, prot);
    }

    out_image.mapped_base    = target_guest_base;
    out_image.entry_point_va = target_guest_base + opt->address_of_entry_point;
    out_image.size_of_image  = opt->size_of_image;
    std::fprintf(stdout, "[PE_XVC] Mapped %s Image @ 0x%012llX (Entry=0x%012llX, Sections=%zu, Relocs=%u, Imports=%u)\n",
                 out_image.from_xvc_package ? "XVC+PE32+" : "PE32+",
                 static_cast<unsigned long long>(out_image.mapped_base),
                 static_cast<unsigned long long>(out_image.entry_point_va),
                 out_image.sections.size(),
                 out_image.relocs_applied,
                 out_image.imports_resolved);
    return true;
}

bool PeXvcLoader::LoadFromFile(
    const std::string& host_path,
    uint64_t target_guest_base,
    LoadedImage& out_image) const {
    std::ifstream file(host_path, std::ios::binary | std::ios::ate);
    if (!file) return false;
    const std::streamsize size = file.tellg();
    if (size <= 0) return false;
    file.seekg(0, std::ios::beg);
    std::vector<uint8_t> buf(static_cast<size_t>(size));
    if (!file.read(reinterpret_cast<char*>(buf.data()), size)) return false;
    return LoadFromMemory(buf, target_guest_base, out_image);
}

bool PeXvcLoader::ResolvePackageTarget(
    const std::filesystem::path& input_path,
    ResolvedPackageTarget& out_target) {
    std::error_code ec;
    const std::filesystem::path abs_input = std::filesystem::absolute(input_path, ec);
    if (ec || !std::filesystem::exists(abs_input, ec)) {
        return false;
    }

    auto resolve_content_dir = [](const std::filesystem::path& pkg_root) -> std::filesystem::path {
        std::error_code cec;
        const auto c1 = pkg_root / "Content";
        if (std::filesystem::is_directory(c1, cec)) return c1;
        const auto c2 = pkg_root / "content";
        if (std::filesystem::is_directory(c2, cec)) return c2;
        return pkg_root;
    };

    out_target = ResolvedPackageTarget{};
    if (std::filesystem::is_directory(abs_input, ec)) {
        out_target.is_directory_package = true;
        out_target.package_root         = abs_input;
        out_target.content_root         = resolve_content_dir(abs_input);
        out_target.title_storage_root   = abs_input / "_title_scratch";
        out_target.scratch_root         = abs_input / "_system_shared";

        // 1. Inspect MicrosoftGame.config for <Executable Name="..."/>
        const auto cfg_path = abs_input / "MicrosoftGame.config";
        if (std::filesystem::exists(cfg_path, ec)) {
            std::ifstream cfg(cfg_path);
            std::string xml((std::istreambuf_iterator<char>(cfg)), std::istreambuf_iterator<char>());
            const std::string lower_xml = ToLowerAscii(xml);
            const size_t exe_tag = lower_xml.find("<executable");
            if (exe_tag != std::string::npos) {
                const size_t name_attr = lower_xml.find("name=", exe_tag);
                if (name_attr != std::string::npos) {
                    const size_t q1 = xml.find_first_of("\"'", name_attr + 5);
                    const size_t q2 = (q1 != std::string::npos) ? xml.find_first_of("\"'", q1 + 1) : std::string::npos;
                    if (q1 != std::string::npos && q2 != std::string::npos && q2 > q1 + 1) {
                        std::string exe_rel = xml.substr(q1 + 1, q2 - q1 - 1);
                        std::replace(exe_rel.begin(), exe_rel.end(), '\\', '/');
                        const auto candidate = abs_input / exe_rel;
                        if (std::filesystem::is_regular_file(candidate, ec)) {
                            out_target.executable_path = candidate;
                        } else if (std::filesystem::is_regular_file(out_target.content_root / exe_rel, ec)) {
                            out_target.executable_path = out_target.content_root / exe_rel;
                        }
                    }
                }
            }
        }

        // 2. Fallback scan: default.exe, any .exe, or any .xvc in package_root / content_root
        if (out_target.executable_path.empty()) {
            std::vector<std::filesystem::path> exe_candidates;
            std::vector<std::filesystem::path> xvc_candidates;
            for (const auto& search_dir : {abs_input, out_target.content_root}) {
                if (!std::filesystem::is_directory(search_dir, ec)) continue;
                for (const auto& entry : std::filesystem::directory_iterator(search_dir, ec)) {
                    if (!entry.is_regular_file(ec)) continue;
                    const std::string ext = ToLowerAscii(entry.path().extension().string());
                    if (ext == ".exe") {
                        exe_candidates.push_back(entry.path());
                    } else if (ext == ".xvc") {
                        xvc_candidates.push_back(entry.path());
                    }
                }
            }
            std::sort(exe_candidates.begin(), exe_candidates.end());
            std::sort(xvc_candidates.begin(), xvc_candidates.end());
            for (const auto& c : exe_candidates) {
                if (ToLowerAscii(c.filename().string()) == "default.exe") {
                    out_target.executable_path = c;
                    break;
                }
            }
            if (out_target.executable_path.empty() && !exe_candidates.empty()) {
                out_target.executable_path = exe_candidates.front();
            } else if (out_target.executable_path.empty() && !xvc_candidates.empty()) {
                out_target.executable_path = xvc_candidates.front();
                out_target.is_xvc_package  = true;
            }
        }

        return !out_target.executable_path.empty();
    }

    const std::string ext = ToLowerAscii(abs_input.extension().string());
    out_target.executable_path = abs_input;
    out_target.package_root    = abs_input.parent_path();
    out_target.content_root    = resolve_content_dir(out_target.package_root);
    out_target.title_storage_root = out_target.package_root / "_title_scratch";
    out_target.scratch_root    = out_target.package_root / "_system_shared";
    out_target.is_xvc_package  = (ext == ".xvc" || ext == ".xvd");
    return true;
}

} // namespace scarlett::loader
