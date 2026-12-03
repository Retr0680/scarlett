#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include <cstddef>
#include <cstdint>
#include <string>

namespace scarlett::gx12 {
class Gx12Context;
}
namespace scarlett::loader {
class PeXvcLoader;
}

namespace scarlett::cpu {

struct GuestTeb {
    uint64_t exception_list;   // +0x00
    uint64_t stack_base;       // +0x08
    uint64_t stack_limit;      // +0x10
    uint64_t sub_system_tib;   // +0x18
    uint64_t fiber_data;       // +0x20
    uint64_t arbitrary_user;   // +0x28
    uint64_t self_teb;         // +0x30 (gs:[0x30])
    uint64_t env_pointer;      // +0x38
    uint64_t process_id;       // +0x40
    uint64_t thread_id;        // +0x48
    uint64_t rpc_handle;       // +0x50
    uint64_t tls_array;        // +0x58
    uint64_t peb_address;      // +0x60 (gs:[0x60])
};
static_assert(offsetof(GuestTeb, exception_list) == 0x00);
static_assert(offsetof(GuestTeb, stack_base) == 0x08);
static_assert(offsetof(GuestTeb, stack_limit) == 0x10);
static_assert(offsetof(GuestTeb, self_teb) == 0x30);
static_assert(offsetof(GuestTeb, process_id) == 0x40);
static_assert(offsetof(GuestTeb, thread_id) == 0x48);
static_assert(offsetof(GuestTeb, tls_array) == 0x58);
static_assert(offsetof(GuestTeb, peb_address) == 0x60);

struct GuestPeb {
    uint8_t  inherited_address_space;      // +0x00
    uint8_t  read_image_file_exec_options; // +0x01
    uint8_t  being_debugged;               // +0x02
    uint8_t  bit_field;                    // +0x03
    uint32_t reserved0;                    // +0x04
    uint64_t mutant;                       // +0x08
    uint64_t image_base_address;           // +0x10
    uint64_t ldr;                          // +0x18
    uint64_t process_parameters;           // +0x20
    uint64_t sub_system_data;              // +0x28
    uint64_t process_heap;                 // +0x30
};
static_assert(offsetof(GuestPeb, image_base_address) == 0x10);
static_assert(offsetof(GuestPeb, ldr) == 0x18);
static_assert(offsetof(GuestPeb, process_parameters) == 0x20);

struct HleBridgeStats {
    uint32_t kernelx_calls                  = 0;
    uint32_t d3d12x_calls                   = 0;
    uint32_t com_create_queue_calls         = 0;
    uint32_t com_create_pso_calls           = 0;
    uint32_t com_create_compute_pso_calls   = 0;
    uint32_t com_create_resource_calls      = 0;
    uint32_t com_create_descheap_calls      = 0;
    uint32_t com_create_srv_calls           = 0;
    uint32_t com_create_rootsig_calls       = 0;
    uint32_t com_create_fence_calls         = 0;
    uint32_t com_queue_signal_calls         = 0;
    uint32_t com_queue_wait_calls           = 0;
    uint32_t com_fence_signal_calls         = 0;
    uint32_t com_fence_get_val_calls        = 0;
    uint32_t com_fence_set_event_calls      = 0;
    uint32_t com_copy_resource_calls        = 0;
    uint32_t com_copy_buffer_region_calls   = 0;
    uint32_t com_resource_barrier_calls     = 0;
    uint32_t com_set_descheaps_calls        = 0;
    uint32_t com_set_rootsig_calls          = 0;
    uint32_t com_set_compute_rootsig_calls  = 0;
    uint32_t com_set_root_table_calls       = 0;
    uint32_t com_set_compute_table_calls    = 0;
    uint32_t com_set_compute_consts_calls   = 0;
    uint32_t com_dispatch_calls             = 0;
    uint32_t com_close_cmdlist_calls      = 0;
    uint32_t com_reset_cmdlist_calls       = 0;
    uint32_t com_reset_allocator_calls     = 0;
    uint32_t com_swapchain_present_calls   = 0;
    uint32_t com_factory_create_swapchain_calls = 0;
    uint32_t hle_create_dxgi_factory_calls       = 0;
    uint32_t hle_create_d3d12_device_calls       = 0;
    uint32_t com_execute_cmdlists_calls     = 0;
    uint32_t last_bound_srv_slot            = 0;
    uint32_t last_sgpr_bound_slot           = 0;
    uint32_t last_compute_sgpr_slot         = 0;
    uint32_t last_barrier_type              = 0;
    uint64_t last_barrier_resource_va       = 0;
    uint64_t last_copied_bytes              = 0;
    uint64_t last_fence_value               = 0;
    uint64_t last_device_handle             = 0;
    uint32_t module_lookup_calls            = 0;
    uint32_t raise_exception_calls          = 0;
    uint32_t veh_dispatch_calls             = 0;
    uint32_t thread_name_exceptions_handled = 0;
};

void* CreateGuestSwapChain(scarlett::gx12::Gx12Context* gx12, uint32_t buffer_count = 3U);

void* CreateGuestDxgiFactory(scarlett::gx12::Gx12Context* gx12);
extern "C" __attribute__((ms_abi)) int32_t Hle_CreateDXGIFactory1(const void* riid, void** pp_factory);
extern "C" __attribute__((ms_abi)) int32_t Hle_CreateDXGIFactory2(uint32_t flags, const void* riid, void** pp_factory);
extern "C" __attribute__((ms_abi)) int32_t Hle_D3D12CreateDevice(void* p_adapter, const void* p_create_params, const void* riid, void** pp_device);
extern "C" __attribute__((ms_abi)) int32_t HleMsAbi_D3D12XboxCreateDevice(void* p_adapter, const void* p_create_params, const void* riid, void** pp_device);
extern "C" __attribute__((ms_abi)) HANDLE HleMsAbi_CreateThread(
    LPSECURITY_ATTRIBUTES lpThreadAttributes,
    SIZE_T dwStackSize,
    LPTHREAD_START_ROUTINE lpStartAddress,
    LPVOID lpParameter,
    DWORD dwCreationFlags,
    LPDWORD lpThreadId);

extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_GetModuleHandleA(LPCSTR lpModuleName);
extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_GetModuleHandleW(LPCWSTR lpModuleName);
extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_LoadLibraryA(LPCSTR lpLibFileName);
extern "C" __attribute__((ms_abi)) HMODULE HleMsAbi_LoadLibraryW(LPCWSTR lpLibFileName);
extern "C" __attribute__((ms_abi)) void*   HleMsAbi_GetProcAddress(HMODULE hModule, LPCSTR lpProcName);

extern "C" __attribute__((ms_abi)) HANDLE  HleMsAbi_RtlAddVectoredExceptionHandler(
    ULONG First, PVECTORED_EXCEPTION_HANDLER Handler);
extern "C" __attribute__((ms_abi)) ULONG   HleMsAbi_RtlRemoveVectoredExceptionHandler(HANDLE Handle);
extern "C" __attribute__((ms_abi)) LPTOP_LEVEL_EXCEPTION_FILTER HleMsAbi_SetUnhandledExceptionFilter(
    LPTOP_LEVEL_EXCEPTION_FILTER lpTopLevelExceptionFilter);
extern "C" __attribute__((ms_abi)) void    HleMsAbi_RaiseException(
    DWORD dwExceptionCode, DWORD dwExceptionFlags, DWORD nNumberOfArguments, const ULONG_PTR* lpArguments);
void SetActiveGuestImageBase(uint64_t image_base, uint64_t image_size = 0) noexcept;
void SetActiveGuestTlsTemplate(
    uint64_t raw_start_va, uint32_t raw_size, uint32_t zero_fill_size = 0, uint64_t callbacks_va = 0) noexcept;
void SetGuestTrapContinuationEnabled(bool enabled) noexcept;
void RecordRecentHleCall(std::string_view dll_name, std::string_view symbol_name, bool is_stub = false) noexcept;
void InstallGuestFaultHandlers() noexcept;
void UninstallGuestFaultHandlers() noexcept;
std::vector<std::string> GetRecentHleCallsSnapshot() noexcept;
size_t ComputeX64InsnLength(const uint8_t* insn, size_t max_bytes = 15U) noexcept;
extern "C" __attribute__((ms_abi)) void* HleMsAbi_RageAlignedAlloc(uint64_t align, uint64_t size) noexcept;
extern "C" __attribute__((ms_abi)) void* HleMsAbi_RageAllocSizeAlign(uint64_t size, uint64_t align) noexcept;
extern "C" __attribute__((ms_abi)) void  HleMsAbi_RageAlignedFree(void* ptr) noexcept;
bool InstallRageAllocatorHooksIfPresent(uint64_t image_base, uint64_t image_size) noexcept;

class GuestThreadContext {
public:
    GuestThreadContext(uint64_t thread_arena_base, scarlett::gx12::Gx12Context* gx12_ctx);
    ~GuestThreadContext();

    void BindDefaultHleThunks(scarlett::loader::PeXvcLoader& loader);

    [[nodiscard]] bool InitializeThreadEnvironment();
    [[nodiscard]] uint64_t ExecuteEntryPoint(uint64_t entry_point_va, uint64_t hinstance_va);

    [[nodiscard]] const HleBridgeStats& stats() const noexcept { return stats_; }
    [[nodiscard]] uint64_t teb_va() const noexcept { return teb_va_; }
    [[nodiscard]] uint64_t peb_va() const noexcept { return peb_va_; }
    [[nodiscard]] uint64_t stack_top_va() const noexcept { return stack_top_va_; }

private:
    uint64_t                     arena_base_   = 0;
    uint64_t                     teb_va_       = 0;
    uint64_t                     peb_va_       = 0;
    uint64_t                     stack_base_va_= 0;
    uint64_t                     stack_top_va_ = 0;
    uint64_t                     saved_host_gs_= 0;
    bool                         env_ready_    = false;
    scarlett::gx12::Gx12Context* gx12_ctx_     = nullptr;
    HleBridgeStats               stats_{};
};

} // namespace scarlett::cpu
