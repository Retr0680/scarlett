#pragma once
#include "scarlett/win32_compat.hpp"
#include "scarlett/vmem/unified_memory.hpp"
#include <string_view>

namespace scarlett::kernelx {

void BindGlobalUnifiedMemoryManager(vmem::UnifiedMemoryManager* manager) noexcept;
vmem::UnifiedMemoryManager* GetGlobalUnifiedMemoryManager() noexcept;

DWORD SCARLETT_MS_ABI HLE_GetConsoleType() noexcept;
DWORD SCARLETT_MS_ABI HLE_XSystemGetDeviceType() noexcept;

void* SCARLETT_MS_ABI HLE_XMemAllocDefault(size_t dwSize, uint64_t dwAllocAttributes);
void  SCARLETT_MS_ABI HLE_XMemFreeDefault(void* lpAddress, uint64_t dwAllocAttributes);

void* SCARLETT_MS_ABI HLE_VirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect);
BOOL  SCARLETT_MS_ABI HLE_VirtualFree(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType);
BOOL  SCARLETT_MS_ABI HLE_MapTitlePhysicalPages(
    void* VirtualAddress,
    ULONG_PTR NumberOfPages,
    ULONG PageSize,
    const ULONG_PTR* PageArray);

BOOL  SCARLETT_MS_ABI HLE_QueryPerformanceCounter(LARGE_INTEGER* lpPerformanceCount);
BOOL  SCARLETT_MS_ABI HLE_QueryPerformanceFrequency(LARGE_INTEGER* lpFrequency);

void  SCARLETT_MS_ABI HLE_OutputDebugStringA(LPCSTR lpOutputString);

void* ResolveMasterScarlettExport(std::string_view dll_name, std::string_view func_name) noexcept;
void  ForEachMasterScarlettExport(
    void (*callback)(std::string_view module_name, std::string_view func_name, void* func_ptr, void* user_ctx),
    void* user_ctx) noexcept;
void* LookupHleExport(std::string_view dll_name, std::string_view func_name);

}