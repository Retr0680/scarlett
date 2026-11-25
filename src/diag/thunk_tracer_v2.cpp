#include "scarlett/diag/thunk_tracer.hpp"
#include "scarlett/diag/cache_sync.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstring>

namespace scarlett::diag {

// Precompiled bridge reference from Phase 1
extern "C" uint64_t __fastcall CommonDiagnosticBridge(
    uint64_t stub_index, uint64_t caller_rip, uint64_t rcx, uint64_t rdx, uint64_t r8, uint64_t r9);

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

    // Fast instruction cache sync across SMT cores
    InstructionCacheSync::SynchronizeRange(code, sizeof(thunk_template));

    return code;
}

}