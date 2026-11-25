#include "scarlett/loader/seh_translator.hpp"
#include <cstdio>

namespace scarlett::loader {

std::vector<PRUNTIME_FUNCTION> SehTranslator::registered_tables_;

SehTranslator::~SehTranslator() {
    // Clean up exception table registrations upon module shutdown
    for (auto* table : registered_tables_) {
        RtlDeleteFunctionTable(table);
    }
}

std::expected<void, UnwindError> SehTranslator::RegisterGuestFunctionTable(
    void* image_base,
    const IMAGE_DATA_DIRECTORY& exception_dir) noexcept {

    if (exception_dir.Size == 0 || !image_base) {
        return {};
    }

    const auto base_addr = reinterpret_cast<uintptr_t>(image_base);
    auto* fn_table = reinterpret_cast<PRUNTIME_FUNCTION>(base_addr + exception_dir.VirtualAddress);
    const DWORD entry_count = exception_dir.Size / sizeof(RUNTIME_FUNCTION);

    // Register the x64 function table with the host kernel NT runtime.
    // This allows the host OS to seamlessly unwind the guest call stack during exceptions.
    if (!RtlAddFunctionTable(fn_table, entry_count, base_addr)) {
        std::fprintf(stderr, "[SEH_TRANSLATOR] Failed to register runtime function table for image at %p\n", image_base);
        return std::unexpected(UnwindError::TableRegistrationFailed);
    }

    registered_tables_.push_back(fn_table);
    std::fprintf(stdout, "[SEH_TRANSLATOR] Registered %lu exception unwind records for guest image base %p\n",
                 entry_count, image_base);
    return {};
}

void* SehTranslator::ResolveVirtualAddressToFunction(void* fault_addr) noexcept {
    DWORD64 image_base = 0;
    PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(reinterpret_cast<DWORD64>(fault_addr), &image_base, nullptr);
    if (fn) {
        return reinterpret_cast<void*>(image_base + fn->BeginAddress);
    }
    return nullptr;
}

}