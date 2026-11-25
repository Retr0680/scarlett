#include "scarlett/loader/pe_mapper.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winternl.h>
#include <fstream>
#include <vector>
#include <cstring>

namespace scarlett::loader {

std::expected<LoadedModule, LoadError> PeMapper::MapImage(const std::filesystem::path& exe_path) {
    std::ifstream file(exe_path, std::ios::binary | std::ios::ate);
    if (!file) return std::unexpected(LoadError::FileNotFound);

    const size_t file_size = static_cast<size_t>(file.tellg());
    std::vector<uint8_t> raw_pe(file_size);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(raw_pe.data()), file_size);

    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(raw_pe.data());
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return std::unexpected(LoadError::InvalidPeSignature);
    }

    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(raw_pe.data() + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE || nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        return std::unexpected(LoadError::Not64BitExecutable);
    }

    const size_t image_size = nt->OptionalHeader.SizeOfImage;
    void* preferred_base    = reinterpret_cast<void*>(nt->OptionalHeader.ImageBase);

    uint8_t* base = static_cast<uint8_t*>(
        VirtualAlloc(preferred_base, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    if (!base) {
        base = static_cast<uint8_t*>(
            VirtualAlloc(nullptr, image_size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
    }
    if (!base) return std::unexpected(LoadError::VirtualAllocFailed);

    // 1. Copy PE headers
    std::memcpy(base, raw_pe.data(), nt->OptionalHeader.SizeOfHeaders);

    // 2. Map sections
    auto* sec = IMAGE_FIRST_SECTION(nt);
    for (uint16_t i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        if (sec->SizeOfRawData > 0) {
            std::memcpy(base + sec->VirtualAddress,
                        raw_pe.data() + sec->PointerToRawData,
                        sec->SizeOfRawData);
        }
    }

    // 3. Apply Base Relocations if loaded away from preferred ImageBase
    const intptr_t delta = reinterpret_cast<intptr_t>(base) -
                           static_cast<intptr_t>(nt->OptionalHeader.ImageBase);
    if (delta != 0) {
        const auto& reloc_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_BASERELOC];
        if (reloc_dir.Size == 0) return std::unexpected(LoadError::RelocationFailed);

        uint32_t offset = 0;
        while (offset < reloc_dir.Size) {
            auto* block = reinterpret_cast<const IMAGE_BASE_RELOCATION*>(
                base + reloc_dir.VirtualAddress + offset);
            if (block->SizeOfBlock == 0) break;

            const size_t count = (block->SizeOfBlock - sizeof(IMAGE_BASE_RELOCATION)) / sizeof(uint16_t);
            const auto* entries = reinterpret_cast<const uint16_t*>(block + 1);

            for (size_t i = 0; i < count; ++i) {
                const uint16_t type = entries[i] >> 12;
                const uint16_t rva  = entries[i] & 0x0FFF;
                if (type == IMAGE_REL_BASED_DIR64) {
                    auto* patch_addr = reinterpret_cast<intptr_t*>(base + block->VirtualAddress + rva);
                    *patch_addr += delta;
                }
            }
            offset += block->SizeOfBlock;
        }
    }

    // 4. Resolve Imports (Route to HLE shims first, then Host Win32 if safe, else Diagnostic Thunk)
    const auto& import_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    if (import_dir.Size > 0) {
        auto* desc = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + import_dir.VirtualAddress);
        for (; desc->Name != 0; ++desc) {
            const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);
            auto* orig_thunk = reinterpret_cast<const IMAGE_THUNK_DATA64*>(
                base + (desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk));
            auto* iat_thunk = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + desc->FirstThunk);

            for (; orig_thunk->u1.AddressOfData != 0; ++orig_thunk, ++iat_thunk) {
                void* resolved = nullptr;
                std::string func_name_str;
                uint16_t ordinal = 0;

                if (IMAGE_SNAP_BY_ORDINAL64(orig_thunk->u1.Ordinal)) {
                    ordinal = static_cast<uint16_t>(IMAGE_ORDINAL64(orig_thunk->u1.Ordinal));
                    func_name_str = "Ordinal_" + std::to_string(ordinal);
                } else {
                    auto* by_name = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(
                        base + orig_thunk->u1.AddressOfData);
                    func_name_str = reinterpret_cast<const char*>(by_name->Name);
                }

                // Query our clean-room HLE table (kernelx, xgameruntime, d3d12_x, etc.)
                resolved = hle_resolver_(dll_name, func_name_str);

                // If not in HLE table, emit a JIT diagnostic tracer stub so we never crash on NULL IAT
                if (!resolved) {
                    resolved = tracer_.CreateDiagnosticStub(dll_name, func_name_str, ordinal);
                }

                iat_thunk->u1.Function = reinterpret_cast<ULONGLONG>(resolved);
            }
        }
    }

    // 5. Register x64 Structured Exception Handling (.pdata) table with Windows NT Kernel
    const auto& exc_dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_EXCEPTION];
    if (exc_dir.Size > 0) {
        auto* fn_table = reinterpret_cast<PRUNTIME_FUNCTION>(base + exc_dir.VirtualAddress);
        const DWORD entry_count = exc_dir.Size / sizeof(RUNTIME_FUNCTION);
        if (!RtlAddFunctionTable(fn_table, entry_count, reinterpret_cast<DWORD64>(base))) {
            return std::unexpected(LoadError::SehRegistrationFailed);
        }
    }

    // 6. Wire up Static TLS (_tls_index & template pointers)
    LoadedModule mod{
        .image_base  = base,
        .image_size  = image_size,
        .entry_point = base + nt->OptionalHeader.AddressOfEntryPoint
    };

    const auto& tls_dir_entry = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_TLS];
    if (tls_dir_entry.Size > 0) {
        auto* tls = reinterpret_cast<const IMAGE_TLS_DIRECTORY64*>(base + tls_dir_entry.VirtualAddress);
        mod.tls_slot = TlsAlloc();
        if (mod.tls_slot == TLS_OUT_OF_INDEXES) {
            return std::unexpected(LoadError::TlsInitializationFailed);
        }

        // Write allocated slot index into the guest module's _tls_index variable
        *reinterpret_cast<uint32_t*>(tls->AddressOfIndex) = mod.tls_slot;
        mod.tls_raw_start = reinterpret_cast<const void*>(tls->StartAddressOfRawData);
        mod.tls_raw_size  = tls->EndAddressOfRawData - tls->StartAddressOfRawData;
        mod.tls_zero_size = tls->SizeOfZeroFill;

        InitializeThreadTls(mod);

        // Execute TLS Callbacks if present
        if (tls->AddressOfCallBacks) {
            auto* callbacks = reinterpret_cast<PIMAGE_TLS_CALLBACK*>(tls->AddressOfCallBacks);
            for (; *callbacks != nullptr; ++callbacks) {
                (*callbacks)(base, DLL_PROCESS_ATTACH, nullptr);
            }
        }
    }

    // 7. Apply final section page permissions
    sec = IMAGE_FIRST_SECTION(nt);
    for (uint16_t i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++sec) {
        DWORD prot = PAGE_READONLY;
        const bool r = (sec->Characteristics & IMAGE_SCN_MEM_READ) != 0;
        const bool w = (sec->Characteristics & IMAGE_SCN_MEM_WRITE) != 0;
        const bool x = (sec->Characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;

        if (x && w) prot = PAGE_EXECUTE_READWRITE;
        else if (x && r) prot = PAGE_EXECUTE_READ;
        else if (w) prot = PAGE_READWRITE;

        DWORD old_prot = 0;
        VirtualProtect(base + sec->VirtualAddress, sec->Misc.VirtualSize, prot, &old_prot);
    }

    return mod;
}

void PeMapper::InitializeThreadTls(const LoadedModule& mod) {
    if (mod.tls_slot == 0xFFFFFFFF) return;

    const size_t total_tls = mod.tls_raw_size + mod.tls_zero_size;
    uint8_t* tls_block = static_cast<uint8_t*>( HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, total_tls));
    if (mod.tls_raw_size > 0 && mod.tls_raw_start) {
        std::memcpy(tls_block, mod.tls_raw_start, mod.tls_raw_size);
    }

    // Store in Win32 TlsSlot AND patch TEB->ThreadLocalStoragePointer (gs:[0x58]) array
    TlsSetValue(mod.tls_slot, tls_block);
    auto* teb = reinterpret_cast<uint8_t*>(NtCurrentTeb());
    auto** tls_array = *reinterpret_cast<void***>(teb + 0x58);
    if (tls_array) {
        tls_array[mod.tls_slot] = tls_block;
    }
}

}