#include "scarlett/diag/thunk_tracer.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdio>
#include <cstring>

namespace scarlett::diag {

SyscallTracer* SyscallTracer::instance_ = nullptr;

// Master assembly bridge that preserves guest volatile registers, shifts arguments
// for our diagnostic logger, and cleanly returns 0 (S_OK / STATUS_SUCCESS) to the guest.
//
// Entry state from JIT stub:
//   RAX = stub_index
//   [RSP] = caller_rip (return address into game code)
//   RCX, RDX, R8, R9 = Guest Microsoft x64 ABI arguments 1..4
extern "C" uint64_t __fastcall CommonDiagnosticBridge(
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
    // Allocate 64 KB executable JIT page for up to 1,024 unique import thunks
    jit_page_ = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, 64 * 1024, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
}

SyscallTracer::~SyscallTracer() {
    if (jit_page_) {
        VirtualFree(jit_page_, 0, MEM_RELEASE);
    }
}

uint64_t __fastcall SyscallTracer::DispatchUnimplementedCall(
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

    // Log first 5 invocations of any unimplemented import to prevent log flooding in tight loops
    if (rec.call_count <= 5) {
        std::fprintf(stderr,
            "[STUB_CALL #%llu] %s!%s (Ord:%u) | Caller RIP: 0x%016llX | "
            "RCX=0x%llX RDX=0x%llX R8=0x%llX R9=0x%llX\n",
            static_cast<unsigned long long>(rec.call_count),
            rec.module_name.c_str(),
            rec.function_name.c_str(),
            rec.ordinal,
            static_cast<unsigned long long>(caller_rip),
            static_cast<unsigned long long>(arg_rcx),
            static_cast<unsigned long long>(arg_rdx),
            static_cast<unsigned long long>(arg_r8),
            static_cast<unsigned long long>(arg_r9));
    }

    return 0; // Default to S_OK (0) so non-fatal telemetry/social APIs don't abort boot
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

    // Emit a self-contained x86-64 thunk (64 bytes aligned) that builds a valid MS x64 stack frame
    // and calls CommonDiagnosticBridge(stub_idx, caller_rip, rcx, rdx, r8, r9)
    uint8_t* code = jit_page_ + jit_offset_;
    jit_offset_ += 64;

    uint8_t thunk_template[] = {
        // Save guest volatile args into shadow space: [rsp+8]=rcx, [rsp+16]=rdx, [rsp+24]=r8, [rsp+32]=r9
        0x48, 0x89, 0x4C, 0x24, 0x08,                         // mov [rsp+8], rcx
        0x48, 0x89, 0x54, 0x24, 0x10,                         // mov [rsp+16], rdx
        0x4C, 0x89, 0x44, 0x24, 0x18,                         // mov [rsp+24], r8
        0x4C, 0x89, 0x4C, 0x24, 0x20,                         // mov [rsp+32], r9
        0x48, 0x8B, 0x14, 0x24,                               // mov rdx, [rsp] (caller_rip)
        0x48, 0x83, 0xEC, 0x38,                               // sub rsp, 0x38  (align 16 + 6 args)
        0x48, 0x8B, 0x44, 0x24, 0x58,                         // mov rax, [rsp+0x58] (orig r9)
        0x48, 0x89, 0x44, 0x24, 0x28,                         // mov [rsp+0x28], rax (arg6 = orig r9)
        0x48, 0x8B, 0x44, 0x24, 0x50,                         // mov rax, [rsp+0x50] (orig r8)
        0x48, 0x89, 0x44, 0x24, 0x20,                         // mov [rsp+0x20], rax (arg5 = orig r8)
        0x4C, 0x8B, 0x4C, 0x24, 0x48,                         // mov r9,  [rsp+0x48] (arg4 = orig rdx)
        0x4C, 0x8B, 0x44, 0x24, 0x40,                         // mov r8,  [rsp+0x40] (arg3 = orig rcx)
        0xB9, 0x00, 0x00, 0x00, 0x00,                         // mov ecx, <stub_idx> (patched at +52)
        0x48, 0xB8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // movabs rax, <BridgeAddr> (+59)
        0xFF, 0xD0,                                           // call rax
        0x48, 0x83, 0xC4, 0x38,                               // add rsp, 0x38
        0xC3                                                  // ret
    };

    std::memcpy(&thunk_template[52], &stub_idx, sizeof(uint32_t));
    uintptr_t bridge_addr = reinterpret_cast<uintptr_t>(&CommonDiagnosticBridge);
    std::memcpy(&thunk_template[59], &bridge_addr, sizeof(uintptr_t));

    std::memcpy(code, thunk_template, sizeof(thunk_template));
    FlushInstructionCache(GetCurrentProcess(), code, sizeof(thunk_template));
    return code;
}

}