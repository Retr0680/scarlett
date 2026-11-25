// src/kernelx/kernelx_mvp.cpp
#include "scarlett/vmem/unified_memory.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <cstdio>
#include <string_view>
#include <unordered_map>

namespace scarlett::kernelx {

// Clean-room Xbox Series X|S Device Type enum (derived from public GDK XSystem headers)
enum class XSystemDeviceType : uint32_t {
    Unknown               = 0x00,
    Pc                    = 0x01,
    XboxOne               = 0x02,
    XboxOneS              = 0x03,
    XboxOneX              = 0x04,
    XboxOneXDevkit        = 0x05,
    XboxScarlettLockhart  = 0x06, // Xbox Series S (4 TFLOPS, 10 GB RAM)
    XboxScarlettAnaconda  = 0x07, // Xbox Series X (12 TFLOPS, 16 GB RAM)
    XboxScarlettDevkit    = 0x08
};

struct XSystemAnalyticsInfo {
    XSystemDeviceType device_type;
    uint32_t          os_version_major;
    uint32_t          os_version_minor;
    uint32_t          os_version_build;
    uint32_t          os_version_revision;
    char              family[64];
    char              form[64];
};
static_assert(sizeof(XSystemAnalyticsInfo) == 148, "XSystemAnalyticsInfo ABI size mismatch");

// Global pointer wired during boot
static vmem::UnifiedMemoryManager* g_vmem = nullptr;

void SetMemoryManager(vmem::UnifiedMemoryManager* vmem) {
    g_vmem = vmem;
}

// --- xgameruntime.dll Clean-Room Shims ---

HRESULT __stdcall HLE_XGameRuntimeInitialize() {
    std::fprintf(stdout, "[XGR] XGameRuntimeInitialize() -> S_OK (Anaconda / Series X Profile)\n");
    return S_OK;
}

XSystemDeviceType __stdcall HLE_XSystemGetDeviceType() {
    // Report Xbox Series X (Anaconda) so RAGE selects the high-spec 16 GB memory budget & 60 FPS pool
    return XSystemDeviceType::XboxScarlettAnaconda;
}

// --- kernelx.dll Memory & Threading Shims ---

void* __stdcall HLE_VirtualAllocEx_X(
    HANDLE /*process*/,
    void* lpAddress,
    SIZE_T dwSize,
    DWORD flAllocationType,
    DWORD flProtect) {
    // Check for Xbox-specific MEM_GRAPHICS / MEM_LARGE_PAGES / placeholder flags
    constexpr DWORD kMemGraphics = 0x00400000; // Clean-room constant for Game Core GPU-visible VA
    if ((flAllocationType & kMemGraphics) && g_vmem) {
        auto va_res = g_vmem->ReserveVirtualRange(lpAddress, dwSize, vmem::UnifiedMemoryManager::kGranularity64K);
        if (!va_res) return nullptr;
        auto phys_res = g_vmem->AllocatePhysicalPages(dwSize, vmem::UnifiedMemoryManager::kGranularity64K, vmem::kPageGraphics);
        if (!phys_res) return nullptr;
        auto map_res = g_vmem->MapVirtualPages(*va_res, dwSize, *phys_res, 0, vmem::kPageReadWrite | vmem::kPageGraphics);
        return map_res.value_or(nullptr);
    }

    return VirtualAlloc(lpAddress, dwSize, flAllocationType & ~kMemGraphics, flProtect);
}

BOOL __stdcall HLE_SetThreadpoolAffinityMask_X(HANDLE hThread, DWORD_PTR dwThreadAffinityMask) {
    // Zen 2 on Series X has 16 logical processors (0..15). Mask against host logical cores safely.
    DWORD_PTR proc_mask = 0, sys_mask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &proc_mask, &sys_mask);
    const DWORD_PTR safe_mask = (dwThreadAffinityMask & proc_mask) ? (dwThreadAffinityMask & proc_mask) : proc_mask;
    return SetThreadAffinityMask(hThread ? hThread : GetCurrentThread(), safe_mask) != 0;
}

void* LookupHleExport(std::string_view dll_name, std::string_view func_name) {
    static const std::unordered_map<std::string_view, void*> kExportTable = {
        {"XGameRuntimeInitialize",   reinterpret_cast<void*>(&HLE_XGameRuntimeInitialize)},
        {"XSystemGetDeviceType",     reinterpret_cast<void*>(&HLE_XSystemGetDeviceType)},
        {"VirtualAllocEx",           reinterpret_cast<void*>(&HLE_VirtualAllocEx_X)},
        {"SetThreadAffinityMask",    reinterpret_cast<void*>(&HLE_SetThreadpoolAffinityMask_X)},
    };

    if (auto it = kExportTable.find(func_name); it != kExportTable.end()) {
        return it->second;
    }

    // Fallback to standard Win32 host DLLs for standard CRT/WinBase APIs
    if (dll_name == "KERNEL32.dll" || dll_name == "kernelx.dll" ||
        dll_name.starts_with("api-ms-win-core-")) {
        HMODULE k32 = GetModuleHandleW(L"kernel32.dll");
        if (k32) {
            if (void* p = reinterpret_cast<void*>(GetProcAddress(k32, func_name.data()))) {
                return p;
            }
        }
    }

    return nullptr; // Triggers SyscallTracer JIT stub creation
}

}