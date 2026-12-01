#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include <cstdio>
#include <cstring>
#include <sys/mman.h>

namespace scarlett::kernelx {

static vmem::UnifiedMemoryManager* g_vmem_manager = nullptr;

void BindGlobalUnifiedMemoryManager(vmem::UnifiedMemoryManager* manager) noexcept {
    g_vmem_manager = manager;
}

vmem::UnifiedMemoryManager* GetGlobalUnifiedMemoryManager() noexcept {
    return g_vmem_manager;
}

DWORD SCARLETT_MS_ABI HLE_GetConsoleType() noexcept {
    return 4;
}

DWORD SCARLETT_MS_ABI HLE_XSystemGetDeviceType() noexcept {
    return 2;
}

void* SCARLETT_MS_ABI HLE_XMemAllocDefault(size_t dwSize, uint64_t dwAllocAttributes) {
    // Fall back to allocating safe virtual page blocks on Linux
    void* ptr = ::VirtualAlloc(nullptr, dwSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    std::fprintf(stdout, "[XMEM_ALLOC] Allocated %zu bytes at virtual address %p (attributes: 0x%llX)\n",
                 dwSize, ptr, static_cast<unsigned long long>(dwAllocAttributes));
    return ptr;
}

void SCARLETT_MS_ABI HLE_XMemFreeDefault(void* lpAddress, uint64_t /*dwAllocAttributes*/) {
    if (!lpAddress) return;
    ::VirtualFree(lpAddress, 0, MEM_RELEASE);
}

void* SCARLETT_MS_ABI HLE_VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) {
    return GuestVirtualAllocLazy(lpAddress, dwSize, flAllocationType, flProtect);
}

BOOL SCARLETT_MS_ABI HLE_VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType) {
    return GuestVirtualFreeLazy(lpAddress, dwSize, dwFreeType);
}

BOOL SCARLETT_MS_ABI HLE_MapTitlePhysicalPages(
    void* /*VirtualAddress*/,
    ULONG_PTR /*NumberOfPages*/,
    ULONG /*PageSize*/,
    const ULONG_PTR* /*PageArray*/) {
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount) {
    return ::QueryPerformanceCounter(lpPerformanceCount);
}

BOOL SCARLETT_MS_ABI HLE_QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency) {
    return ::QueryPerformanceFrequency(lpFrequency);
}

void SCARLETT_MS_ABI HLE_OutputDebugStringA(LPCSTR lpOutputString) {
    if (lpOutputString) {
        std::fprintf(stdout, "%s", lpOutputString);
        std::fflush(stdout);
    }
}

void* LookupHleExport(std::string_view dll_name, std::string_view func_name) {
    if (dll_name == "kernel32.dll") {
        HMODULE k32 = GetModuleHandleW(u"kernel32.dll");
        if (k32) {
            return GetProcAddress(k32, func_name.data());
        }
    }
    return ResolveMasterScarlettExport(dll_name, func_name);
}

}