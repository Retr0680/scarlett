#include "scarlett/loader/pe_mapper.hpp"

#include <sys/mman.h>
#include <sys/syscall.h>
#include <asm/prctl.h>
#include <unistd.h>

#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <fstream>
#include <vector>

namespace scarlett::loader {

namespace {

// -----------------------------------------------------------------------------
// Clean-Room PE32+ (x86-64) Format Definitions for Linux Host
// -----------------------------------------------------------------------------
constexpr uint16_t kImageDosSignature        = 0x5A4D;     // "MZ"
constexpr uint32_t kImageNtSignature         = 0x00004550; // "PE\0\0"
constexpr uint16_t kImageNtOptionalHdr64Magic = 0x020B;    // PE32+

constexpr uint32_t kImageDirectoryEntryExport    = 0;
constexpr uint32_t kImageDirectoryEntryImport    = 1;
constexpr uint32_t kImageDirectoryEntryException = 3;
constexpr uint32_t kImageDirectoryEntryBaseReloc = 5;
constexpr uint32_t kImageDirectoryEntryTls       = 9;

constexpr uint16_t kImageRelBasedAbsolute = 0;
constexpr uint16_t kImageRelBasedDir64    = 10;

constexpr uint32_t kImageScnMemExecute = 0x20000000;
constexpr uint32_t kImageScnMemRead    = 0x40000000;
constexpr uint32_t kImageScnMemWrite   = 0x80000000;

constexpr uint32_t kDllProcessAttach   = 1;

#pragma pack(push, 1)

struct PeDosHeader {
    uint16_t e_magic;
    uint16_t e_cblp;
    uint16_t e_cp;
    uint16_t e_crlc;
    uint16_t e_cparhdr;
    uint16_t e_minalloc;
    uint16_t e_maxalloc;
    uint16_t e_ss;
    uint16_t e_sp;
    uint16_t e_csum;
    uint16_t e_ip;
    uint16_t e_cs;
    uint16_t e_lfarlc;
    uint16_t e_ovno;
    uint16_t e_res[4];
    uint16_t e_oemid;
    uint16_t e_oeminfo;
    uint16_t e_res2[10];
    int32_t  e_lfanew;
};
static_assert(sizeof(PeDosHeader) == 64, "PeDosHeader size mismatch");

struct PeFileHeader {
    uint16_t Machine;
    uint16_t NumberOfSections;
    uint32_t TimeDateStamp;
    uint32_t PointerToSymbolTable;
    uint32_t NumberOfSymbols;
    uint16_t SizeOfOptionalHeader;
    uint16_t Characteristics;
};
static_assert(sizeof(PeFileHeader) == 20, "PeFileHeader size mismatch");

struct PeDataDirectory {
    uint32_t VirtualAddress;
    uint32_t Size;
};
static_assert(sizeof(PeDataDirectory) == 8, "PeDataDirectory size mismatch");

struct PeOptionalHeader64 {
    uint16_t        Magic;
    uint8_t         MajorLinkerVersion;
    uint8_t         MinorLinkerVersion;
    uint32_t        SizeOfCode;
    uint32_t        SizeOfInitializedData;
    uint32_t        SizeOfUninitializedData;
    uint32_t        AddressOfEntryPoint;
    uint32_t        BaseOfCode;
    uint64_t        ImageBase;
    uint32_t        SectionAlignment;
    uint32_t        FileAlignment;
    uint16_t        MajorOperatingSystemVersion;
    uint16_t        MinorOperatingSystemVersion;
    uint16_t        MajorImageVersion;
    uint16_t        MinorImageVersion;
    uint16_t        MajorSubsystemVersion;
    uint16_t        MinorSubsystemVersion;
    uint32_t        Win32VersionValue;
    uint32_t        SizeOfImage;
    uint32_t        SizeOfHeaders;
    uint32_t        CheckSum;
    uint16_t        Subsystem;
    uint16_t        DllCharacteristics;
    uint64_t        SizeOfStackReserve;
    uint64_t        SizeOfStackCommit;
    uint64_t        SizeOfHeapReserve;
    uint64_t        SizeOfHeapCommit;
    uint32_t        LoaderFlags;
    uint32_t        NumberOfRvaAndSizes;
    PeDataDirectory DataDirectory[16];
};
static_assert(sizeof(PeOptionalHeader64) == 240, "PeOptionalHeader64 size mismatch");

struct PeNtHeaders64 {
    uint32_t           Signature;
    PeFileHeader       FileHeader;
    PeOptionalHeader64 OptionalHeader;
};
static_assert(sizeof(PeNtHeaders64) == 264, "PeNtHeaders64 size mismatch");

struct PeSectionHeader {
    char     Name[8];
    union {
        uint32_t PhysicalAddress;
        uint32_t VirtualSize;
    } Misc;
    uint32_t VirtualAddress;
    uint32_t SizeOfRawData;
    uint32_t PointerToRawData;
    uint32_t PointerToRelocations;
    uint32_t PointerToLinenumbers;
    uint16_t NumberOfRelocations;
    uint16_t NumberOfLinenumbers;
    uint32_t Characteristics;
};
static_assert(sizeof(PeSectionHeader) == 40, "PeSectionHeader size mismatch");

struct PeBaseRelocation {
    uint32_t VirtualAddress;
    uint32_t SizeOfBlock;
};
static_assert(sizeof(PeBaseRelocation) == 8, "PeBaseRelocation size mismatch");

struct PeImportDescriptor {
    union {
        uint32_t Characteristics;
        uint32_t OriginalFirstThunk;
    };
    uint32_t TimeDateStamp;
    uint32_t ForwarderChain;
    uint32_t Name;
    uint32_t FirstThunk;
};
static_assert(sizeof(PeImportDescriptor) == 20, "PeImportDescriptor size mismatch");

struct PeThunkData64 {
    union {
        uint64_t ForwarderString;
        uint64_t Function;
        uint64_t Ordinal;
        uint64_t AddressOfData;
    } u1;
};
static_assert(sizeof(PeThunkData64) == 8, "PeThunkData64 size mismatch");

struct PeImportByName {
    uint16_t Hint;
    char     Name[1];
};

struct PeTlsDirectory64 {
    uint64_t StartAddressOfRawData;
    uint64_t EndAddressOfRawData;
    uint64_t AddressOfIndex;
    uint64_t AddressOfCallBacks;
    uint32_t SizeOfZeroFill;
    uint32_t Characteristics;
};
static_assert(sizeof(PeTlsDirectory64) == 40, "PeTlsDirectory64 size mismatch");

struct PeRuntimeFunction {
    uint32_t BeginAddress;
    uint32_t EndAddress;
    uint32_t UnwindInfoAddress;
};
static_assert(sizeof(PeRuntimeFunction) == 12, "PeRuntimeFunction size mismatch");

#pragma pack(pop)

// Windows x86-64 ABI function pointer types
using MsAbiGenericFn     = void* (__attribute__((ms_abi)) *)();
using MsAbiTlsCallbackFn = void  (__attribute__((ms_abi)) *)(void* DllHandle, uint32_t Reason, void* Reserved);

// Synthetic Windows 64-bit TEB layout for Linux GS-base spoofing
// Relevant offsets accessed directly by MSVC/Clang-cl generated x86-64 guest code:
//   gs:[0x00] -> ExceptionList
//   gs:[0x08] -> StackBase
//   gs:[0x10] -> StackLimit
//   gs:[0x30] -> Self (Linear address of TEB)
//   gs:[0x48] -> ClientId.UniqueThread
//   gs:[0x58] -> ThreadLocalStoragePointer (void** array of module TLS blocks)
struct alignas(64) SyntheticWin64Teb {
    uint8_t  tib_pad_00[0x08];       // +0x00
    void*    stack_base;             // +0x08
    void*    stack_limit;            // +0x10
    uint8_t  tib_pad_18[0x18];       // +0x18
    void*    self_linear_ptr;        // +0x30 (gs:[0x30] -> NtCurrentTeb())
    uint8_t  tib_pad_38[0x10];       // +0x38
    uint64_t process_id;             // +0x40
    uint64_t thread_id;              // +0x48
    uint64_t active_rpc_handle;      // +0x50
    void**   tls_array_ptr;          // +0x58 (gs:[0x58] -> ThreadLocalStoragePointer)
    uint8_t  reserved_teb[0x200];    // Padding for PEB pointer (+0x60) & Scratch TLS slots
    void*    tls_slots[64];          // Backing array pointed to by tls_array_ptr
};
static_assert(offsetof(SyntheticWin64Teb, self_linear_ptr) == 0x30, "TEB self pointer must be at +0x30");
static_assert(offsetof(SyntheticWin64Teb, tls_array_ptr)   == 0x58, "TEB TLS pointer must be at +0x58");

static std::atomic<uint32_t> g_next_tls_slot{0};
thread_local SyntheticWin64Teb* g_thread_teb = nullptr;

SyntheticWin64Teb* EnsureLinuxThreadTebInitialized() noexcept {
    if (g_thread_teb) return g_thread_teb;

    void* mem = nullptr;
    if (posix_memalign(&mem, 64, sizeof(SyntheticWin64Teb)) != 0 || !mem) {
        return nullptr;
    }
    std::memset(mem, 0, sizeof(SyntheticWin64Teb));

    auto* teb            = static_cast<SyntheticWin64Teb*>(mem);
    teb->self_linear_ptr = teb;
    teb->process_id      = static_cast<uint64_t>(getpid());
    teb->thread_id       = static_cast<uint64_t>(syscall(SYS_gettid));
    teb->tls_array_ptr   = teb->tls_slots;

    // Approximate current pthread stack bounds for guest stack probes
    uint64_t rsp_approx = reinterpret_cast<uint64_t>(&mem);
    teb->stack_base     = reinterpret_cast<void*>((rsp_approx + 0xFFFFFULL) & ~0xFFFFFULL);
    teb->stack_limit    = reinterpret_cast<void*>(reinterpret_cast<uintptr_t>(teb->stack_base) - (8ULL * 1024 * 1024));

    // Bind Linux x86-64 GS segment base to our synthetic Windows TEB
    if (syscall(SYS_arch_prctl, ARCH_SET_GS, reinterpret_cast<uintptr_t>(teb)) != 0) {
        std::fprintf(stderr, "[LOADER] Warning: arch_prctl(ARCH_SET_GS) failed for tid %llu\n",
                     static_cast<unsigned long long>(teb->thread_id));
    }

    g_thread_teb = teb;
    return teb;
}

} // namespace

// -----------------------------------------------------------------------------
// PeMapper Implementation
// -----------------------------------------------------------------------------

std::expected<LoadedModule, LoadError> PeMapper::MapImage(const std::filesystem::path& exe_path) {
    std::ifstream file(exe_path, std::ios::binary | std::ios::ate);
    if (!file) {
        return std::unexpected(LoadError::FileNotFound);
    }

    const size_t file_size = static_cast<size_t>(file.tellg());
    if (file_size < sizeof(PeDosHeader)) {
        return std::unexpected(LoadError::InvalidPeSignature);
    }

    std::vector<uint8_t> raw_pe(file_size);
    file.seekg(0);
    file.read(reinterpret_cast<char*>(raw_pe.data()), static_cast<std::streamsize>(file_size));

    const auto* dos = reinterpret_cast<const PeDosHeader*>(raw_pe.data());
    if (dos->e_magic != kImageDosSignature || dos->e_lfanew <= 0 ||
        static_cast<size_t>(dos->e_lfanew) + sizeof(PeNtHeaders64) > file_size) {
        return std::unexpected(LoadError::InvalidPeSignature);
    }

    const auto* nt = reinterpret_cast<const PeNtHeaders64*>(raw_pe.data() + dos->e_lfanew);
    if (nt->Signature != kImageNtSignature ||
        nt->OptionalHeader.Magic != kImageNtOptionalHdr64Magic) {
        return std::unexpected(LoadError::Not64BitExecutable);
    }

    const size_t image_size = (nt->OptionalHeader.SizeOfImage + 0xFFFULL) & ~0xFFFULL;
    void* preferred_base    = reinterpret_cast<void*>(nt->OptionalHeader.ImageBase);

    // Map executable image in Linux VA space (try preferred ImageBase first)
    void* mapped_ptr = mmap(
        preferred_base,
        image_size,
        PROT_READ | PROT_WRITE | PROT_EXEC,
        MAP_PRIVATE | MAP_ANONYMOUS,
        -1, 0);

    if (mapped_ptr == MAP_FAILED) {
        mapped_ptr = mmap(
            nullptr,
            image_size,
            PROT_READ | PROT_WRITE | PROT_EXEC,
            MAP_PRIVATE | MAP_ANONYMOUS,
            -1, 0);
    }
    if (mapped_ptr == MAP_FAILED) {
        return std::unexpected(LoadError::VirtualAllocFailed);
    }

    auto* base = static_cast<uint8_t*>(mapped_ptr);
    std::memset(base, 0, image_size);

    // 1. Copy PE Headers
    std::memcpy(base, raw_pe.data(), nt->OptionalHeader.SizeOfHeaders);

    // 2. Map All Sections
    const auto* sec_base = reinterpret_cast<const PeSectionHeader*>(
        reinterpret_cast<const uint8_t*>(&nt->OptionalHeader) + nt->FileHeader.SizeOfOptionalHeader);

    for (uint16_t i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& sec = sec_base[i];
        if (sec.SizeOfRawData > 0 && sec.PointerToRawData + sec.SizeOfRawData <= file_size) {
            std::memcpy(
                base + sec.VirtualAddress,
                raw_pe.data() + sec.PointerToRawData,
                sec.SizeOfRawData);
        }
    }

    // 3. Apply Base Relocations (IMAGE_REL_BASED_DIR64) if image moved from preferred ImageBase
    const intptr_t delta = reinterpret_cast<intptr_t>(base) -
                           static_cast<intptr_t>(nt->OptionalHeader.ImageBase);
    if (delta != 0) {
        const auto& reloc_dir = nt->OptionalHeader.DataDirectory[kImageDirectoryEntryBaseReloc];
        if (reloc_dir.Size == 0) {
            munmap(base, image_size);
            return std::unexpected(LoadError::RelocationFailed);
        }

        uint32_t offset = 0;
        while (offset < reloc_dir.Size) {
            const auto* block = reinterpret_cast<const PeBaseRelocation*>(
                base + reloc_dir.VirtualAddress + offset);
            if (block->SizeOfBlock == 0) break;

            const size_t entry_count = (block->SizeOfBlock - sizeof(PeBaseRelocation)) / sizeof(uint16_t);
            const auto* entries      = reinterpret_cast<const uint16_t*>(block + 1);

            for (size_t i = 0; i < entry_count; ++i) {
                const uint16_t type = entries[i] >> 12;
                const uint16_t rva  = entries[i] & 0x0FFFu;
                if (type == kImageRelBasedDir64) {
                    auto* patch_addr = reinterpret_cast<intptr_t*>(base + block->VirtualAddress + rva);
                    *patch_addr += delta;
                }
            }
            offset += block->SizeOfBlock;
        }
    }

    // 4. Resolve Imports and Patch IAT with ms_abi Shims / Diagnostic Thunks
    const auto& import_dir = nt->OptionalHeader.DataDirectory[kImageDirectoryEntryImport];
    if (import_dir.Size > 0) {
        const auto* desc = reinterpret_cast<const PeImportDescriptor*>(base + import_dir.VirtualAddress);
        for (; desc->Name != 0; ++desc) {
            const char* dll_name = reinterpret_cast<const char*>(base + desc->Name);

            const uint32_t lookup_rva = desc->OriginalFirstThunk ? desc->OriginalFirstThunk : desc->FirstThunk;
            const auto* orig_thunk    = reinterpret_cast<const PeThunkData64*>(base + lookup_rva);
            auto* iat_thunk           = reinterpret_cast<PeThunkData64*>(base + desc->FirstThunk);

            for (; orig_thunk->u1.AddressOfData != 0; ++orig_thunk, ++iat_thunk) {
                std::string func_name_str;
                uint16_t ordinal = 0;

                constexpr uint64_t kOrdinalFlag64 = 0x8000000000000000ULL;
                if ((orig_thunk->u1.Ordinal & kOrdinalFlag64) != 0) {
                    ordinal       = static_cast<uint16_t>(orig_thunk->u1.Ordinal & 0xFFFFULL);
                    func_name_str = "Ordinal_" + std::to_string(ordinal);
                } else {
                    const auto* by_name = reinterpret_cast<const PeImportByName*>(
                        base + orig_thunk->u1.AddressOfData);
                    func_name_str = reinterpret_cast<const char*>(by_name->Name);
                }

                // Query our clean-room HLE export table (functions compiled with __attribute__((ms_abi)))
                void* resolved = hle_resolver_(dll_name, func_name_str);

                // Fallback to JIT ms_abi diagnostic trampoline if unimplemented
                if (!resolved) {
                    resolved = tracer_.CreateDiagnosticStub(dll_name, func_name_str, ordinal);
                }

                const auto ms_abi_fn = reinterpret_cast<MsAbiGenericFn>(resolved);
                iat_thunk->u1.Function = reinterpret_cast<uint64_t>(ms_abi_fn);
            }
        }
    }

    // 5. Log Exception Directory (.pdata) Bounds for Linux Signal/Unwind Handler
    const auto& exc_dir = nt->OptionalHeader.DataDirectory[kImageDirectoryEntryException];
    if (exc_dir.Size > 0) {
        const size_t fn_count = exc_dir.Size / sizeof(PeRuntimeFunction);
        std::fprintf(stdout, "[LOADER] Registered %zu x64 .pdata unwind entries at RVA 0x%X\n",
                     fn_count, exc_dir.VirtualAddress);
    }

    // 6. Initialize Static TLS & Spoof Linux GS Register -> SyntheticWin64Teb
    LoadedModule mod{
        .image_base  = base,
        .image_size  = image_size,
        .entry_point = base + nt->OptionalHeader.AddressOfEntryPoint
    };

    // Always initialize main thread TEB so gs:[0x30] and gs:[0x58] are valid even if no TLS dir exists
    EnsureLinuxThreadTebInitialized();

    const auto& tls_dir_entry = nt->OptionalHeader.DataDirectory[kImageDirectoryEntryTls];
    if (tls_dir_entry.Size >= sizeof(PeTlsDirectory64)) {
        const auto* tls = reinterpret_cast<const PeTlsDirectory64*>(base + tls_dir_entry.VirtualAddress);
        mod.tls_slot    = g_next_tls_slot.fetch_add(1, std::memory_order_relaxed);
        if (mod.tls_slot >= 64) {
            munmap(base, image_size);
            return std::unexpected(LoadError::TlsInitializationFailed);
        }

        if (tls->AddressOfIndex != 0) {
            *reinterpret_cast<uint32_t*>(tls->AddressOfIndex) = mod.tls_slot;
        }

        mod.tls_raw_start = reinterpret_cast<const void*>(tls->StartAddressOfRawData);
        mod.tls_raw_size  = (tls->EndAddressOfRawData >= tls->StartAddressOfRawData)
                                ? static_cast<size_t>(tls->EndAddressOfRawData - tls->StartAddressOfRawData)
                                : 0;
        mod.tls_zero_size = tls->SizeOfZeroFill;

        InitializeThreadTls(mod);

        // Execute PE TLS Callbacks using Windows x86-64 ms_abi calling convention
        if (tls->AddressOfCallBacks != 0) {
            auto* callbacks = reinterpret_cast<MsAbiTlsCallbackFn*>(tls->AddressOfCallBacks);
            for (; *callbacks != nullptr; ++callbacks) {
                (*callbacks)(base, kDllProcessAttach, nullptr);
            }
        }
    }

    // 7. Apply Final Section Page Protections via mprotect()
    const size_t page_sz = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    for (uint16_t i = 0; i < nt->FileHeader.NumberOfSections; ++i) {
        const auto& sec = sec_base[i];
        int prot = PROT_NONE;
        if (sec.Characteristics & kImageScnMemRead)    prot |= PROT_READ;
        if (sec.Characteristics & kImageScnMemWrite)   prot |= PROT_WRITE;
        if (sec.Characteristics & kImageScnMemExecute) prot |= PROT_EXEC;

        const uintptr_t sec_start   = reinterpret_cast<uintptr_t>(base + sec.VirtualAddress);
        const uintptr_t aligned_va  = sec_start & ~(page_sz - 1);
        const size_t    sec_len     = (sec.Misc.VirtualSize > 0) ? sec.Misc.VirtualSize : sec.SizeOfRawData;
        const size_t    aligned_len = ((sec_start - aligned_va) + sec_len + page_sz - 1) & ~(page_sz - 1);

        if (aligned_len > 0) {
            mprotect(reinterpret_cast<void*>(aligned_va), aligned_len, prot);
        }
    }

    return mod;
}

void PeMapper::InitializeThreadTls(const LoadedModule& mod) {
    SyntheticWin64Teb* teb = EnsureLinuxThreadTebInitialized();
    if (!teb || mod.tls_slot >= 64) return;

    const size_t total_tls = mod.tls_raw_size + mod.tls_zero_size;
    const size_t alloc_sz  = (total_tls > 0) ? total_tls : 64;

    auto* tls_block = static_cast<uint8_t*>(std::calloc(1, alloc_sz));
    if (!tls_block) return;

    if (mod.tls_raw_size > 0 && mod.tls_raw_start) {
        std::memcpy(tls_block, mod.tls_raw_start, mod.tls_raw_size);
    }

    // Populate gs:[0x58][tls_slot] so guest thread_local accesses resolve natively
    teb->tls_slots[mod.tls_slot] = tls_block;
}

}