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
    // Return 4 which spoof-emulates the Xbox Series X (Anaconda) platform profile
    return 4;
}

DWORD SCARLETT_MS_ABI HLE_XSystemGetDeviceType() noexcept {
    // Return 2 representing an Xbox Series X Devkit/Console configuration
    return 2;
}

void* SCARLETT_MS_ABI HLE_XMemAllocDefault(size_t dwSize, uint64_t dwAllocAttributes) {
    if (!g_vmem_manager) {
        std::fprintf(stderr, "[KERNELX] Fatal: XMemAllocDefault called before UnifiedMemoryManager bind.\n");
        return nullptr;
    }

    // Allocate memory blocks natively within the MEM_GRAPHICS 64 GB Arena pool
    void* ptr = g_vmem_manager->AllocateGraphicsMemory(dwSize);
    std::fprintf(stdout, "[XMEM_ALLOC] Allocated %zu bytes at virtual address %p (attributes: 0x%llX)\n",
                 dwSize, ptr, static_cast<unsigned long long>(dwAllocAttributes));
    return ptr;
}

void SCARLETT_MS_ABI HLE_XMemFreeDefault(void* lpAddress) {
    if (!lpAddress || !g_vmem_manager) return;
    g_vmem_manager->FreeGraphicsMemory(lpAddress);
}

void* SCARLETT_MS_ABI HLE_VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) {
    if (!g_vmem_manager) {
        return ::VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
    }
    return g_vmem_manager->AllocateGraphicsMemory(dwSize);
}

BOOL SCARLETT_MS_ABI HLE_VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType) {
    if (!g_vmem_manager) {
        return ::VirtualFree(lpAddress, dwSize, dwFreeType);
    }
    g_vmem_manager->FreeGraphicsMemory(lpAddress);
    return TRUE;
}

HRESULT SCARLETT_MS_ABI HLE_MapTitlePhysicalPages(void* lpAddress, SIZE_T dwNumberOfPages, ULONG_PTR* lpPageArray) {
    std::fprintf(stdout, "[KERNELX] MapTitlePhysicalPages(addr: %p, pages: %zu)\n", lpAddress, dwNumberOfPages);
    return S_OK;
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
        // Change from L"kernel32.dll" to 2-byte UTF-16 u"kernel32.dll"
        HMODULE k32 = GetModuleHandleW(u"kernel32.dll");
        if (k32) {
            return GetProcAddress(k32, func_name.data());
        }
    }
    return ResolveMasterScarlettExport(dll_name, func_name);
}

}