#include "scarlett/kernelx/kernelx_mvp.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::kernelx {

static vmem::UnifiedMemoryManager* g_vmem_manager = nullptr;

void BindGlobalUnifiedMemoryManager(vmem::UnifiedMemoryManager* manager) noexcept {
    g_vmem_manager = manager;
}

vmem::UnifiedMemoryManager* GetGlobalUnifiedMemoryManager() noexcept {
    return g_vmem_manager;
}

DWORD SCARLETT_MS_ABI HLE_GetConsoleType() noexcept {
    // 4 corresponds to Xbox Series X (Anaconda)
    return 4;
}

DWORD SCARLETT_MS_ABI HLE_XSystemGetDeviceType() noexcept {
    // 2 corresponds to Xbox Series X Devkit/Console
    return 2;
}

void* SCARLETT_MS_ABI HLE_XMemAllocDefault(size_t dwSize, uint64_t dwAllocAttributes) {
    if (!g_vmem_manager) {
        std::fprintf(stderr, "[KERNELX] Fatal: XMemAllocDefault called before UnifiedMemoryManager bind.\n");
        return nullptr;
    }

    vmem::XMemAllocAttributes attr{};
    attr.raw_value = dwAllocAttributes;
    auto res = g_vmem_manager->XMemAlloc(dwSize, attr);
    void* ptr = res.value_or(nullptr);

    std::fprintf(stdout, "[XMEM_ALLOC] Allocated %zu bytes at virtual address %p (attributes: 0x%llX)\n",
                 dwSize, ptr, static_cast<unsigned long long>(dwAllocAttributes));
    return ptr;
}

void SCARLETT_MS_ABI HLE_XMemFreeDefault(void* lpAddress, uint64_t dwAllocAttributes) {
    if (!lpAddress || !g_vmem_manager) return;
    vmem::XMemAllocAttributes attr{};
    attr.raw_value = dwAllocAttributes;
    g_vmem_manager->XMemFree(lpAddress, attr);
}

void* SCARLETT_MS_ABI HLE_VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) {
    if (!g_vmem_manager) {
        return ::VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
    }
    auto res = g_vmem_manager->AllocateVirtualRange(lpAddress, dwSize, flAllocationType, flProtect);
    return res.value_or(nullptr);
}

BOOL SCARLETT_MS_ABI HLE_VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType) {
    if (!g_vmem_manager) {
        return ::VirtualFree(lpAddress, dwSize, dwFreeType);
    }
    vmem::XMemAllocAttributes attr{};
    g_vmem_manager->XMemFree(lpAddress, attr);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_MapTitlePhysicalPages(
    void* VirtualAddress,
    ULONG_PTR NumberOfPages,
    ULONG PageSize,
    const ULONG_PTR* PageArray) {
    if (!g_vmem_manager) return FALSE;
    return g_vmem_manager->MapTitlePhysicalPages(VirtualAddress, NumberOfPages, PageSize, PageArray) ? TRUE : FALSE;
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