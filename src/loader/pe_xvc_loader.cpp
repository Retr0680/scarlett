#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <mutex>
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

struct ExportDirectory {
    uint32_t characteristics;
    uint32_t time_date_stamp;
    uint16_t major_version;
    uint16_t minor_version;
    uint32_t name_rva;
    uint32_t base_ordinal;
    uint32_t number_of_functions;
    uint32_t number_of_names;
    uint32_t address_of_functions_rva;
    uint32_t address_of_names_rva;
    uint32_t address_of_name_ordinals_rva;
};
#pragma pack(pop)

std::string ToLowerAscii(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return s;
}

std::string NormalizeModuleName(std::string_view name) {
    std::string raw(name);
    for (char& c : raw) {
        if (c == '\\') c = '/';
    }
    const size_t slash = raw.find_last_of('/');
    std::string base = (slash != std::string::npos) ? raw.substr(slash + 1) : raw;
    return ToLowerAscii(std::move(base));
}

struct RegisteredModule {
    std::string module_name;
    void*       handle      = nullptr;
    uint64_t    base_va     = 0;
    uint32_t    image_size  = 0;
    bool        is_main_exe = false;
    bool        is_hle_only = false;
    std::unordered_map<std::string, uint64_t> exports;
};

struct StubSlot {
    std::string module_name;
    std::string symbol_name;
    uint64_t    stub_va    = 0;
    uint64_t    call_count = 0;
};

struct LoaderGlobalState {
    std::mutex                        mtx;
    PeXvcLoader*                      active_loader = nullptr;
    std::vector<RegisteredModule>     modules;
    uint64_t                          next_hle_handle = 0x7FF000010000ULL;
    uint8_t*                          stub_page       = nullptr;
    size_t                            stub_page_used  = 0;
    std::vector<StubSlot>             unresolved;
};

LoaderGlobalState& GetLoaderState() {
    static LoaderGlobalState state;
    return state;
}

extern "C" uint64_t SCARLETT_MS_ABI UnresolvedImportBridge(uint32_t idx) {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    if (idx < st.unresolved.size()) {
        auto& rec = st.unresolved[idx];
        ++rec.call_count;
        scarlett::cpu::RecordRecentHleCall(rec.module_name, rec.symbol_name, true);
        if (rec.call_count <= 5ULL) {
            std::fprintf(stderr,
                         "[UNRESOLVED_IMPORT_CALL #%llu] %s!%s -> Safe-return 0 (S_OK).\n",
                         static_cast<unsigned long long>(rec.call_count),
                         rec.module_name.c_str(),
                         rec.symbol_name.c_str());
        }
    }
    return 0ULL;
}

uint64_t AllocateUnresolvedStubLocked(LoaderGlobalState& st, const std::string& mod_name, const std::string& sym_name) {
    const std::string lower_mod = NormalizeModuleName(mod_name);
    for (const auto& existing : st.unresolved) {
        if (existing.module_name == lower_mod && existing.symbol_name == sym_name) {
            return existing.stub_va;
        }
    }

    if (!st.stub_page) {
        void* p = mmap(nullptr, 64U * 1024U, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            st.stub_page = static_cast<uint8_t*>(p);
            std::memset(st.stub_page, 0xCC, 64U * 1024U);
        }
    }

    if (!st.stub_page || st.stub_page_used + 32U > 64U * 1024U) {
        return reinterpret_cast<uint64_t>(&UnresolvedImportBridge);
    }

    const uint32_t idx = static_cast<uint32_t>(st.unresolved.size());
    uint8_t* code = st.stub_page + st.stub_page_used;
    st.stub_page_used += 32U;

    // Tiny x86-64 ms_abi thunk: mov ecx, idx; movabs rax, &UnresolvedImportBridge; sub rsp, 0x28; call rax; add rsp, 0x28; ret
    uint8_t tmpl[26] = {
        0xB9, 0x00, 0x00, 0x00, 0x00,                               // mov ecx, idx (+1)
        0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // movabs rax, addr (+7)
        0x48, 0x83, 0xEC, 0x28,                                     // sub rsp, 0x28
        0xFF, 0xD0,                                                 // call rax
        0x48, 0x83, 0xC4, 0x28,                                     // add rsp, 0x28
        0xC3                                                        // ret
    };
    const uint64_t fn_addr = reinterpret_cast<uint64_t>(&UnresolvedImportBridge);
    std::memcpy(&tmpl[1], &idx, sizeof(idx));
    std::memcpy(&tmpl[7], &fn_addr, sizeof(fn_addr));
    std::memcpy(code, tmpl, sizeof(tmpl));
    __builtin___clear_cache(reinterpret_cast<char*>(code), reinterpret_cast<char*>(code + sizeof(tmpl)));

    const uint64_t stub_va = reinterpret_cast<uint64_t>(code);
    st.unresolved.push_back(StubSlot{
        .module_name = lower_mod,
        .symbol_name = sym_name,
        .stub_va     = stub_va,
        .call_count  = 0ULL
    });
    return stub_va;
}

void RegisterModuleLocked(
    LoaderGlobalState& st,
    const std::string& mod_name,
    uint64_t base_va,
    uint32_t size,
    bool is_main_exe,
    bool is_hle_only,
    const std::unordered_map<std::string, uint64_t>* exports = nullptr) {
    const std::string norm = NormalizeModuleName(mod_name);
    if (is_main_exe) {
        for (auto& existing : st.modules) {
            existing.is_main_exe = false;
        }
    }
    for (auto& m : st.modules) {
        if (m.module_name == norm) {
            if (base_va != 0ULL) {
                m.base_va    = base_va;
                m.handle     = reinterpret_cast<void*>(base_va);
                m.image_size = size;
                m.is_hle_only = is_hle_only;
            }
            if (is_main_exe) m.is_main_exe = true;
            if (exports) {
                for (const auto& [k, v] : *exports) {
                    m.exports[k] = v;
                }
            }
            return;
        }
    }
    if (base_va == 0ULL) {
        base_va = st.next_hle_handle;
        st.next_hle_handle += 0x10000ULL;
    }
    RegisteredModule rec{};
    rec.module_name = norm;
    rec.handle      = reinterpret_cast<void*>(base_va);
    rec.base_va     = base_va;
    rec.image_size  = size;
    rec.is_main_exe = is_main_exe;
    rec.is_hle_only = is_hle_only;
    if (exports) rec.exports = *exports;
    st.modules.push_back(std::move(rec));
}

void EnsureBuiltinHleModulesRegisteredLocked(LoaderGlobalState& st, const std::unordered_map<std::string, uint64_t>& thunk_table) {
    static constexpr const char* kBuiltinDlls[] = {
        "kernelx.dll",
        "kernel32.dll",
        "kernelbase.dll",
        "api-ms-win-core-libraryloader-l1-2-0.dll",
        "api-ms-win-core-libraryloader-l1-1-0.dll",
        "xgameruntime.dll",
        "d3d12_x.dll",
        "d3d12.dll",
        "dxgi.dll",
        "gameinput.dll",
        "xaudio2_9.dll",
        "mmdevapi.dll",
        "xg_x.dll",
        "xmem.dll",
        "bcrypt.dll",
        "d3d12_xs.dll",
        "vcruntime140.dll",
        "msvcp140.dll",
        "ucrtbase.dll",
        "api-ms-win-crt-runtime-l1-1-0.dll",
        "api-ms-win-crt-heap-l1-1-0.dll",
        "api-ms-win-crt-string-l1-1-0.dll",
        "api-ms-win-crt-stdio-l1-1-0.dll",
        "api-ms-win-crt-utility-l1-1-0.dll",
        "api-ms-win-crt-math-l1-1-0.dll",
        "api-ms-win-crt-time-l1-1-0.dll",
        "api-ms-win-crt-convert-l1-1-0.dll",
        "api-ms-win-crt-locale-l1-1-0.dll",
        "api-ms-win-core-synch-l1-1-0.dll",
        "advapi32.dll",
        "xcrdapi.dll",
        "xg_xs.dll",
        "xboxbvhbuilder.dll",
        "amd_fidelityfx_loader_xbox.dll",
        "chad.dll",
        "xapu.dll",
        "acphal.dll",
        "bink2scarlett.dll",
        "libhttpclient.gdk.dll",
        "ws2_32.dll",
        "winhttp.dll",
        "mfplat.dll",
        "mfreadwrite.dll",
        "user32.dll",
        "ole32.dll",
        "rpcrt4.dll",
        "vcruntime140_1.dll"
    };
    for (const char* dll : kBuiltinDlls) {
        RegisterModuleLocked(st, dll, 0ULL, 0U, false, true);
    }
    for (const auto& [key, addr] : thunk_table) {
        const size_t bang = key.find('!');
        if (bang != std::string::npos) {
            RegisterModuleLocked(st, key.substr(0, bang), 0ULL, 0U, false, true);
        }
    }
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
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    EnsureBuiltinHleModulesRegisteredLocked(st, thunk_table_);
}

PeXvcLoader::~PeXvcLoader() {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    if (st.active_loader == this) {
        st.active_loader = nullptr;
    }
}

void PeXvcLoader::SetActiveLoader(PeXvcLoader* loader) noexcept {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    st.active_loader = loader;
}

PeXvcLoader* PeXvcLoader::GetActiveLoader() noexcept {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    return st.active_loader;
}

void PeXvcLoader::RegisterHleThunk(const std::string& module_name, const std::string& symbol_name, uint64_t host_thunk_addr) {
    const std::string norm_mod = NormalizeModuleName(module_name);
    thunk_table_[norm_mod + "!" + symbol_name] = host_thunk_addr;
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    RegisterModuleLocked(st, norm_mod, 0ULL, 0U, false, true);
}

bool PeXvcLoader::LoadFromMemory(
    std::span<const uint8_t> image_bytes,
    uint64_t target_guest_base,
    LoadedImage& out_image,
    const std::string& module_name) const {
    out_image = LoadedImage{};
    out_image.module_name = NormalizeModuleName(module_name.empty() ? "main.exe" : module_name);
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
                uint64_t resolved = FindThunkAddress(mod_lower, sym_name);
                if (resolved == 0ULL) {
                    const std::string missing = std::string(mod_raw) + "!" + sym_name;
                    out_image.unresolved_imports.push_back(missing);
                    ++out_image.unresolved_count;
                    if (!allow_unresolved_imports_) {
                        std::fprintf(stderr, "[PE_XVC] Fatal: Unresolved import %s in strict mode.\n", missing.c_str());
                        return false;
                    }
                    auto& st = GetLoaderState();
                    std::scoped_lock lock(st.mtx);
                    resolved = AllocateUnresolvedStubLocked(st, mod_raw, sym_name);
                    std::fprintf(stdout, "[PE_XVC] Stubbed Missing Import %s -> 0x%012llX (safe-return 0)\n",
                                 missing.c_str(), static_cast<unsigned long long>(resolved));
                } else {
                    ++out_image.imports_resolved;
                    std::fprintf(stdout, "[PE_XVC] Resolved Import %s!%s -> 0x%012llX\n",
                                 mod_raw, sym_name.c_str(), static_cast<unsigned long long>(resolved));
                }
                iat[idx] = resolved;
            }
            ++desc;
        }
    }

    // Parse PE Export Directory (DataDirectory[0]) if present for dynamic GetProcAddress resolution
    const DataDirectory exp_dir = opt->data_directories[0];
    if (exp_dir.virtual_address != 0 && exp_dir.size >= sizeof(ExportDirectory) &&
        exp_dir.virtual_address + sizeof(ExportDirectory) <= aligned_image_size) {
        const auto* exp = reinterpret_cast<const ExportDirectory*>(target_guest_base + exp_dir.virtual_address);
        if (exp->address_of_functions_rva != 0 && exp->number_of_functions > 0 &&
            exp->address_of_functions_rva + exp->number_of_functions * sizeof(uint32_t) <= aligned_image_size) {
            const auto* fn_rvas = reinterpret_cast<const uint32_t*>(target_guest_base + exp->address_of_functions_rva);
            for (uint32_t f = 0; f < exp->number_of_functions; ++f) {
                if (fn_rvas[f] != 0) {
                    out_image.exports["#" + std::to_string(exp->base_ordinal + f)] = target_guest_base + fn_rvas[f];
                }
            }
            if (exp->address_of_names_rva != 0 && exp->address_of_name_ordinals_rva != 0 && exp->number_of_names > 0) {
                const auto* name_rvas = reinterpret_cast<const uint32_t*>(target_guest_base + exp->address_of_names_rva);
                const auto* name_ords = reinterpret_cast<const uint16_t*>(target_guest_base + exp->address_of_name_ordinals_rva);
                for (uint32_t n = 0; n < exp->number_of_names; ++n) {
                    const uint16_t ord_idx = name_ords[n];
                    if (ord_idx < exp->number_of_functions && name_rvas[n] < aligned_image_size && fn_rvas[ord_idx] != 0) {
                        const char* exp_name = reinterpret_cast<const char*>(target_guest_base + name_rvas[n]);
                        out_image.exports[exp_name] = target_guest_base + fn_rvas[ord_idx];
                    }
                }
            }
        }
    }

    // Parse PE32+ TLS Directory (DataDirectory[9]) after base relocations
    const DataDirectory tls_dir = opt->data_directories[9];
    struct TlsDirectory64 {
        uint64_t start_address_of_raw_data;
        uint64_t end_address_of_raw_data;
        uint64_t address_of_index;
        uint64_t address_of_callbacks;
        uint32_t size_of_zero_fill;
        uint32_t characteristics;
    };
    static_assert(sizeof(TlsDirectory64) == 40);
    if (tls_dir.virtual_address != 0 &&
        tls_dir.size >= sizeof(TlsDirectory64) &&
        static_cast<uint64_t>(tls_dir.virtual_address) + sizeof(TlsDirectory64) <= opt->size_of_image) {
        const auto* tls = reinterpret_cast<const TlsDirectory64*>(target_guest_base + tls_dir.virtual_address);
        const uint64_t image_end = target_guest_base + opt->size_of_image;
        if (tls->address_of_index >= target_guest_base &&
            tls->address_of_index + sizeof(uint32_t) <= image_end) {
            *reinterpret_cast<uint32_t*>(tls->address_of_index) = 0U;
        }
        if (tls->start_address_of_raw_data >= target_guest_base &&
            tls->end_address_of_raw_data >= tls->start_address_of_raw_data &&
            tls->end_address_of_raw_data <= image_end) {
            out_image.tls_template_va   = tls->start_address_of_raw_data;
            out_image.tls_template_size = static_cast<uint32_t>(
                tls->end_address_of_raw_data - tls->start_address_of_raw_data);
            out_image.tls_zero_fill     = tls->size_of_zero_fill;
            out_image.tls_callbacks_va  = tls->address_of_callbacks;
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

    {
        auto& st = GetLoaderState();
        std::scoped_lock lock(st.mtx);
        const bool is_dll = (coff->characteristics & 0x2000U) != 0 ||
                            out_image.module_name.ends_with(".dll");
        RegisterModuleLocked(
            st,
            out_image.module_name,
            out_image.mapped_base,
            out_image.size_of_image,
            !is_dll,
            false,
            &out_image.exports);
        if (!is_dll) {
            scarlett::cpu::SetActiveGuestImageBase(out_image.mapped_base, out_image.size_of_image);
            scarlett::cpu::SetActiveGuestTlsTemplate(
                out_image.tls_template_va,
                out_image.tls_template_size,
                out_image.tls_zero_fill,
                out_image.tls_callbacks_va);
        }
    }

    std::fprintf(stdout, "[PE_XVC] Mapped %s Image @ 0x%012llX (Entry=0x%012llX, Sections=%zu, Relocs=%u, Imports=%u, Stubbed=%u)\n",
                 out_image.from_xvc_package ? "XVC+PE32+" : "PE32+",
                 static_cast<unsigned long long>(out_image.mapped_base),
                 static_cast<unsigned long long>(out_image.entry_point_va),
                 out_image.sections.size(),
                 out_image.relocs_applied,
                 out_image.imports_resolved,
                 out_image.unresolved_count);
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
    const std::string mod_name = std::filesystem::path(host_path).filename().string();
    return LoadFromMemory(buf, target_guest_base, out_image, mod_name);
}

uint64_t PeXvcLoader::FindThunkAddress(std::string_view module_name, std::string_view symbol_name) const {
    const std::string norm_mod = NormalizeModuleName(module_name);
    const std::string key = norm_mod + "!" + std::string(symbol_name);
    if (const auto it = thunk_table_.find(key); it != thunk_table_.end()) {
        return it->second;
    }
    // Check kernel32 -> kernelx alias
    if (norm_mod == "kernel32.dll" || norm_mod == "kernel32") {
        if (const auto it = thunk_table_.find("kernelx.dll!" + std::string(symbol_name)); it != thunk_table_.end()) {
            return it->second;
        }
    }
    // Check exports already loaded from guest PE images
    {
        auto& st = GetLoaderState();
        std::scoped_lock lock(st.mtx);
        for (const auto& m : st.modules) {
            if (m.module_name == norm_mod) {
                if (const auto eit = m.exports.find(std::string(symbol_name)); eit != m.exports.end()) {
                    return eit->second;
                }
            }
        }
    }
    if (void* master_ptr = scarlett::kernelx::ResolveMasterScarlettExport(norm_mod, symbol_name)) {
        return reinterpret_cast<uint64_t>(master_ptr);
    }
    return 0ULL;
}

void* PeXvcLoader::GetLoadedModuleHandle(std::string_view module_name) const {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    EnsureBuiltinHleModulesRegisteredLocked(st, thunk_table_);

    if (module_name.empty()) {
        for (const auto& m : st.modules) {
            if (m.is_main_exe) return m.handle;
        }
        return st.modules.empty() ? nullptr : st.modules.front().handle;
    }

    const std::string norm = NormalizeModuleName(module_name);
    const std::string with_dll = norm.ends_with(".dll") || norm.ends_with(".exe") ? norm : (norm + ".dll");
    for (const auto& m : st.modules) {
        if (m.module_name == norm || m.module_name == with_dll) {
            return m.handle;
        }
    }
    if (with_dll.rfind("api-ms-win-", 0) == 0 ||
        with_dll.rfind("ext-ms-win-", 0) == 0 ||
        with_dll == "vcruntime140_1.dll") {
        RegisterModuleLocked(st, with_dll, 0ULL, 0U, false, true);
        return st.modules.back().handle;
    }
    return nullptr;
}

void* PeXvcLoader::LoadDynamicModule(std::string_view module_name) {
    if (module_name.empty()) return nullptr;
    if (void* existing = GetLoadedModuleHandle(module_name)) {
        return existing;
    }

    const std::string translated = scarlett::xstorage::VirtualVolumeRouter::IsInitialized()
        ? scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8(module_name)
        : std::string(module_name);

    std::error_code ec;
    std::filesystem::path disk_path(translated);
    if (!std::filesystem::is_regular_file(disk_path, ec)) {
        disk_path = std::filesystem::path(std::string(module_name));
    }
    if (!std::filesystem::is_regular_file(disk_path, ec)) {
        const std::string norm = NormalizeModuleName(module_name);
        if (scarlett::xstorage::VirtualVolumeRouter::IsInitialized()) {
            const auto g_cand = std::filesystem::path(
                scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8("G:\\" + norm));
            if (std::filesystem::is_regular_file(g_cand, ec)) {
                disk_path = g_cand;
            }
        }
    }
    if (!std::filesystem::is_regular_file(disk_path, ec)) {
        std::string norm = NormalizeModuleName(module_name);
        if (norm.empty()) {
            return nullptr;
        }
        if (!norm.ends_with(".dll") && !norm.ends_with(".exe")) {
            norm += ".dll";
        }
        if (!norm.ends_with(".dll")) {
            return nullptr;
        }
        auto& st = GetLoaderState();
        std::scoped_lock lock(st.mtx);
        EnsureBuiltinHleModulesRegisteredLocked(st, thunk_table_);
        for (const auto& m : st.modules) {
            if (m.module_name == norm) {
                return m.handle;
            }
        }
        RegisterModuleLocked(st, norm, 0ULL, 0U, false, true);
        void* hmod = st.modules.back().handle;
        std::fprintf(stdout, "[PE_XVC] Synthesized Virtual Module '%s' -> HMODULE=%p\n",
                     norm.c_str(), hmod);
        return hmod;
    }

    const uint64_t load_base = next_dynamic_image_base_;
    LoadedImage dyn_img{};
    if (!LoadFromFile(disk_path.string(), load_base, dyn_img)) {
        return nullptr;
    }
    const uint64_t aligned_advance = (static_cast<uint64_t>(dyn_img.size_of_image) + 0xFFFFULL) & ~0xFFFFULL;
    next_dynamic_image_base_ += std::max<uint64_t>(0x10000ULL, aligned_advance);
    return reinterpret_cast<void*>(dyn_img.mapped_base);
}

uint64_t PeXvcLoader::LookupModuleExport(void* hmodule, std::string_view symbol_or_ordinal) const {
    if (!hmodule || symbol_or_ordinal.empty()) return 0ULL;

    std::string target_mod;
    {
        auto& st = GetLoaderState();
        std::scoped_lock lock(st.mtx);
        EnsureBuiltinHleModulesRegisteredLocked(st, thunk_table_);
        for (const auto& m : st.modules) {
            if (m.handle == hmodule) {
                if (const auto it = m.exports.find(std::string(symbol_or_ordinal)); it != m.exports.end()) {
                    return it->second;
                }
                target_mod = m.module_name;
                break;
            }
        }
    }
    if (target_mod.empty()) return 0ULL;
    const uint64_t resolved = FindThunkAddress(target_mod, symbol_or_ordinal);
    if (resolved != 0ULL || !allow_unresolved_imports_) {
        return resolved;
    }

    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    for (auto& m : st.modules) {
        if (m.handle == hmodule) {
            const std::string sym_key(symbol_or_ordinal);
            if (const auto it = m.exports.find(sym_key); it != m.exports.end()) {
                return it->second;
            }
            const uint64_t stub_va = AllocateUnresolvedStubLocked(st, target_mod, sym_key);
            m.exports.emplace(sym_key, stub_va);
            std::fprintf(stdout,
                         "[PE_XVC] Synthesized GetProcAddress Stub %s!%s -> 0x%012llX\n",
                         target_mod.c_str(), sym_key.c_str(),
                         static_cast<unsigned long long>(stub_va));
            return stub_va;
        }
    }
    return 0ULL;
}

std::vector<UnresolvedImportDiagnostic> PeXvcLoader::GetUnresolvedImportDiagnostics() const {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    std::vector<UnresolvedImportDiagnostic> out;
    out.reserve(st.unresolved.size());
    for (const auto& s : st.unresolved) {
        out.push_back(UnresolvedImportDiagnostic{
            .module_name = s.module_name,
            .symbol_name = s.symbol_name,
            .call_count  = s.call_count
        });
    }
    return out;
}

void PeXvcLoader::ClearDiagnostics() const {
    auto& st = GetLoaderState();
    std::scoped_lock lock(st.mtx);
    st.unresolved.clear();
    // Preserve loaded built-ins/thunk registrations while resetting per-run stub diagnostics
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
