#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <vector>
#include <expected>

namespace scarlett::loader {

enum class UnwindError : uint32_t {
    TableRegistrationFailed,
    InvalidUnwindInfo,
    OutOfMemory
};

// Exact layout of x64 UNWIND_CODE and UNWIND_INFO matching the AMD64 ABI
union UnwindCode {
    struct {
        uint8_t CodeOffset;
        uint8_t UnwindOp : 4;
        uint8_t OpInfo   : 4;
    };
    uint16_t FrameOffset;
};

struct UnwindInfo {
    uint8_t Version       : 3;
    uint8_t Flags         : 5;
    uint8_t SizeOfProlog;
    uint8_t CountOfCodes;
    uint8_t FrameRegister : 4;
    uint8_t FrameOffset   : 4;
    UnwindCode UnwindCodes[1];
};

class SehTranslator {
public:
    SehTranslator() = default;
    ~SehTranslator();

    // Dynamically registers the guest's exception tables with the host OS kernel
    static std::expected<void, UnwindError> RegisterGuestFunctionTable(
        void* image_base,
        const IMAGE_DATA_DIRECTORY& exception_dir) noexcept;

    // Resolves a guest faulting virtual address back to its original physical section
    static void* ResolveVirtualAddressToFunction(void* fault_addr) noexcept;

private:
    static inline std::vector<PRUNTIME_FUNCTION> registered_tables_;
};

}