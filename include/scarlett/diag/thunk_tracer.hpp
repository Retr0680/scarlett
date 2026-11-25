#pragma once
#include "scarlett/win32_compat.hpp"
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>
#include <mutex>

namespace scarlett::diag {

struct UnimplementedImportRecord {
    std::string module_name;
    std::string function_name;
    uint16_t    ordinal;
    uint64_t    call_count;
};

class SyscallTracer {
public:
    SyscallTracer();
    ~SyscallTracer();

    // Generates a unique executable x86-64 ms_abi stub for an unimplemented IAT entry
    void* CreateDiagnosticStub(std::string_view dll_name, std::string_view func_name, uint16_t ordinal = 0);

    // Invoked by the assembly trampoline on guest execution (strictly ms_abi)
    static uint64_t SCARLETT_MS_ABI DispatchUnimplementedCall(
        uint64_t stub_index,
        uint64_t caller_rip,
        uint64_t arg_rcx,
        uint64_t arg_rdx,
        uint64_t arg_r8,
        uint64_t arg_r9);

private:
    static SyscallTracer* instance_;
    std::mutex mutex_;
    uint8_t*   jit_page_   = nullptr;
    size_t     jit_offset_ = 0;
    std::vector<UnimplementedImportRecord> records_;
};

}