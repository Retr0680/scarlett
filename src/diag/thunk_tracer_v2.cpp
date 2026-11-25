#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/diag/cache_sync.hpp"
#include <sys/mman.h>
#include <unistd.h>
#include <cstring>
#include <cstdio>

namespace scarlett::diag {

SyscallTracer* SyscallTracer::instance_ = nullptr;

// -----------------------------------------------------------------------------
// MS_ABI Calling Convention Bridge Entry point
// Passes parameters smoothly from guest ms_abi to host System V.
// -----------------------------------------------------------------------------
extern "C" uint64_t SCARLETT_MS_ABI CommonDiagnosticBridge(
    uint64_t stub_index,
    uint64_t caller_rip,
    uint64_t arg_rcx,
    uint64_t arg_rdx,
    uint64_t arg_r8,
    uint64_t arg_r9) {
    return SyscallTracer::DispatchUnimplementedCall(
        stub_index, caller_rip, arg_rcx, arg_rdx, arg_r8, arg_r9);
}

SyscallTracer::SyscallTracer() {
    instance_ = this;

    // Allocate 64 KB executable memory page for up to 1024 dynamic diagnostic thunks
    void* mapped = mmap(
        nullptr,
        64 * 1024,
        PROT_READ | PROT_WRITE | PROT_EXEC,
        MAP_PRIVATE | MAP_ANONYMOUS,
        -1, 0);

    if (mapped != MAP_FAILED) {
        jit_page_ = static_cast<uint8_t*>(mapped);
        std::memset(jit_page_, 0xCC, 64 * 1024); // Initialize with INT3 break instructions
    }
}

SyscallTracer::~SyscallTracer() {
    if (jit_page_) {
        munmap(jit_page_, 64 * 1024);
    }
    if (instance_ == this) {
        instance_ = nullptr;
    }
}

uint64_t SCARLETT_MS_ABI SyscallTracer::DispatchUnimplementedCall(
    uint64_t stub_index,
    uint64_t caller_rip,
    uint64_t arg_rcx,
    uint64_t arg_rdx,
    uint64_t arg_r8,
    uint64_t arg_r9) {
    
    if (!instance_) return 0;

    std::scoped_lock lock(instance_->mutex_);
    auto& rec = instance_->records_[stub_index];
    rec.call_count++;

    // Prevent console output spam during massive hot-loops
    if (rec.call_count <= 5) {
        std::fprintf(stderr,
            "[STUB_CALL #%lu] %s!%s (Ord:%u) | Caller RIP: 0x%016llX | "
            "RCX=0x%llX RDX=0x%llX R8=0x%llX R9=0x%llX\n",
            static_cast<unsigned long>(rec.call_count),
            rec.module_name.c_str(),
            rec.function_name.c_str(),
            rec.ordinal,
            static_cast<unsigned long long>(caller_rip),
            static_cast<unsigned long long>(arg_rcx),
            static_cast<unsigned long long>(arg_rdx),
            static_cast<unsigned long long>(arg_r8),
            static_cast<unsigned long long>(arg_r9));
    }

    return 0; // Default output S_OK / STATUS_SUCCESS
}

void* SyscallTracer::CreateDiagnosticStub(
    std::string_view dll_name, std::string_view func_name, uint16_t ordinal) {
    std::scoped_lock lock(mutex_);

    const uint32_t stub_idx = static_cast<uint32_t>(records_.size());
    records_.push_back(UnimplementedImportRecord{
        .module_name   = std::string(dll_name),
        .function_name = std::string(func_name),
        .ordinal       = ordinal,
        .call_count    = 0
    });

    uint8_t* code = jit_page_ + jit_offset_;
    jit_offset_ += 64;

    // Self-contained x86-64 ms_abi assembly thunk
    uint8_t thunk_template[] = {
        0x48, 0x89, 0x4C, 0x24, 0x08,                         // mov [rsp+8], rcx
        0x48, 0x89, 0x54, 0x24, 0x10,                         // mov [rsp+16], rdx
        0x4C, 0x89, 0x44, 0x24, 0x18,                         // mov [rsp+24], r8
        0x4C, 0x89, 0x4C, 0x24, 0x20,                         // mov [rsp+32], r9
        0x48, 0x8B, 0x14, 0x24,                               // mov rdx, [rsp] (caller_rip)
        0x48, 0x83, 0xEC, 0x38,                               // sub rsp, 0x38
        0x48, 0x8B, 0x44, 0x24, 0x58,                         // mov rax, [rsp+0x58]
        0x48, 0x89, 0x44, 0x24, 0x28,                         // mov [rsp+0x28], rax
        0x48, 0x8B, 0x44, 0x24, 0x50,                         // mov rax, [rsp+0x50]
        0x48, 0x89, 0x44, 0x24, 0x20,                         // mov [rsp+0x20], rax
        0x4C, 0x8B, 0x4C, 0x24, 0x48,                         // mov r9,  [rsp+0x48]
        0x4C, 0x8B, 0x44, 0x24, 0x40,                         // mov r8,  [rsp+0x40]
        0xB9, 0x00, 0x00, 0x00, 0x00,                         // mov ecx, <stub_idx> (+52)
        0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // movabs rax, <BridgeAddr> (+59)
        0xFF, 0xD0,                                           // call rax
        0x48, 0x83, 0xC4, 0x38,                               // add rsp, 0x38
        0xC3                                                  // ret
    };

    std::memcpy(&thunk_template[52], &stub_idx, sizeof(uint32_t));
    uintptr_t bridge_addr = reinterpret_cast<uintptr_t>(&CommonDiagnosticBridge);
    std::memcpy(&thunk_template[59], &bridge_addr, sizeof(uintptr_t));

    std::memcpy(code, thunk_template, sizeof(thunk_template));

    // Force flush SMT instruction pipelines
    InstructionCacheSync::SynchronizeRange(code, sizeof(thunk_template));

    return code;
}

}