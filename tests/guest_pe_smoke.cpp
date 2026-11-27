// Compiled with: clang++ --target=x86_64-pc-windows-msvc -fuse-ld=lld
#include <stdint.h>
#include <stddef.h>

extern "C" {

// --- Imports from kernelx.dll ---
__declspec(dllimport) void     __stdcall OutputDebugStringA(const char* lpOutputString);
__declspec(dllimport) uint32_t __stdcall GetConsoleType();
__declspec(dllimport) void*    __stdcall XMemAllocDefault(size_t dwSize, uint64_t dwAllocAttributes);
__declspec(dllimport) void*    __stdcall CreateFileW(
    const char16_t* lpFileName,
    uint32_t dwDesiredAccess,
    uint32_t dwShareMode,
    void* lpSecurityAttributes,
    uint32_t dwCreationDisposition,
    uint32_t dwFlagsAndAttributes,
    void* hTemplateFile);
__declspec(dllimport) int32_t  __stdcall WriteFile(
    void* hFile,
    const void* lpBuffer,
    uint32_t nNumberOfBytesToWrite,
    uint32_t* lpNumberOfBytesWritten,
    void* lpOverlapped);
__declspec(dllimport) int32_t  __stdcall CloseHandle(void* hObject);

// Unimplemented export to intentionally trigger SyscallTracer / CommonDiagnosticBridge
__declspec(dllimport) uint64_t __stdcall XSystemGetTelemetryId(uint64_t seed, uint64_t flags);

// --- Imports from xgameruntime.dll ---
struct XAsyncBlock {
    void*     queue;
    void*     context;
    void*     callback;
    uintptr_t internal_state;
    int32_t   internal_status;
    uint32_t  internal_result_sz;
    void*     internal_payload;
};

__declspec(dllimport) int32_t __stdcall XTaskQueueCreate(
    uint32_t workMode, uint32_t completionMode, void** queue);
__declspec(dllimport) bool    __stdcall XTaskQueueDispatch(
    void* queue, uint32_t port, uint32_t timeoutMs);
__declspec(dllimport) int32_t __stdcall XUserGetTokenAndSignatureUtf16Async(
    uint64_t userHandle,
    const char16_t* url,
    const char16_t* method,
    const char16_t* headers,
    size_t bodySize,
    const uint8_t* body,
    XAsyncBlock* async);

// Read GS:[0x30] (TEB Self-Pointer) and GS:[0x58] (Static TLS Array Pointer)
static inline uint64_t ReadGsQword(uint32_t offset) {
    uint64_t val = 0;
    __asm__ __volatile__("movq %%gs:(%1), %0" : "=r"(val) : "r"(static_cast<uint64_t>(offset)));
    return val;
}

int __stdcall GuestMain() {
    OutputDebugStringA("[GUEST_PE64] Entered GuestMain() natively on Linux x86-64!\n");

    // 1. Verify GS segment TEB spoofing (GS:[0x30] == TEB self, GS:[0x58] == TLS array)
    const uint64_t teb_self  = ReadGsQword(0x30);
    const uint64_t tls_array = ReadGsQword(0x58);
    if (teb_self == 0 || tls_array == 0) {
        OutputDebugStringA("[GUEST_PE64] FATAL: TEB/GS segment base is null!\n");
        return 10;
    }
    OutputDebugStringA("[GUEST_PE64] Verified GS:[0x30] TEB self-pointer and GS:[0x58] TLS array!\n");

    // 2. Verify Console Type Spoofing (Anaconda = 4)
    if (GetConsoleType() != 4) {
        OutputDebugStringA("[GUEST_PE64] FATAL: Unexpected GetConsoleType()!\n");
        return 20;
    }

    // 3. Allocate 64 KB of MEM_GRAPHICS unified memory via XMemAllocDefault
    void* gfx_mem = XMemAllocDefault(65536, 0);
    if (!gfx_mem) {
        OutputDebugStringA("[GUEST_PE64] FATAL: XMemAllocDefault returned nullptr!\n");
        return 30;
    }
    volatile uint32_t* words = static_cast<volatile uint32_t*>(gfx_mem);
    words[0] = 0xCAFEBABE;
    if (words[0] != 0xCAFEBABE) {
        return 31;
    }
    OutputDebugStringA("[GUEST_PE64] Allocated and verified 64 KB MEM_GRAPHICS block!\n");

    // 4. Write a file to T:\save.dat using strict 2-byte UTF-16 path
    void* hFile = CreateFileW(
        u"T:\\save.dat",
        0x40000000U, // GENERIC_WRITE
        0,
        nullptr,
        2,           // CREATE_ALWAYS
        0x80,        // FILE_ATTRIBUTE_NORMAL
        nullptr);

    if (hFile == reinterpret_cast<void*>(static_cast<intptr_t>(-1))) {
        OutputDebugStringA("[GUEST_PE64] FATAL: CreateFileW(u\"T:\\\\save.dat\") failed!\n");
        return 40;
    }

    static const char kSavePayload[] = "SCARLETT_GUEST_PE64_SAVE_OK\n";
    uint32_t written = 0;
    if (!WriteFile(hFile, kSavePayload, sizeof(kSavePayload) - 1, &written, nullptr) ||
        written != sizeof(kSavePayload) - 1) {
        OutputDebugStringA("[GUEST_PE64] FATAL: WriteFile failed!\n");
        return 41;
    }
    CloseHandle(hFile);
    OutputDebugStringA("[GUEST_PE64] Wrote T:\\save.dat via 2-byte UTF-16 VirtualVolumeRouter!\n");

    // 5. Exercise XTaskQueue + UTF-16 Token Broker across the PE64 IAT
    void* queue = nullptr;
    if (XTaskQueueCreate(2, 2, &queue) < 0) {
        return 50;
    }
    XAsyncBlock async{};
    async.queue = queue;
    if (XUserGetTokenAndSignatureUtf16Async(
            1, u"https://xboxlive.com/guest_pe_smoke", u"POST", u"", 0, nullptr, &async) < 0) {
        return 51;
    }
    XTaskQueueDispatch(queue, 0, 0);
    XTaskQueueDispatch(queue, 1, 0);

    // 6. Call an unimplemented import to trigger SyscallTracer / CommonDiagnosticBridge JIT thunk
    uint64_t stub_ret = XSystemGetTelemetryId(0x1337BEEFULL, 0x42ULL);
    if (stub_ret != 0) {
        return 60;
    }

    OutputDebugStringA("[GUEST_PE64] All Guest PE64 checks passed! Returning 0.\n");
    return 0;
}

}