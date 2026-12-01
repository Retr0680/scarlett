#include "scarlett/xgr/lifecycle.hpp"
#include "scarlett/xgr/xuser.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include <array>
#include <cstring>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>

namespace scarlett::xgr {

static std::atomic<uint64_t>         g_NextLifecycleToken{1};
static std::atomic<uint32_t>         g_XgrInitRefCount{0};
static std::atomic<XTaskQueueHandle> g_XgrDefaultTaskQueue{nullptr};

namespace {

constexpr size_t kQueryApiVtableSlots = 128U;

// Known GDK API family GUIDs (Data1 identifiers used across XTaskQueue / XUser / XSystem)
constexpr GUID kGuidXTaskQueueApi{0x7A48477B, 0x3D62, 0x4E8E, {0x9D, 0x38, 0x4F, 0x62, 0xC1, 0x1D, 0x40, 0x01}};
constexpr GUID kGuidXUserApi     {0x5A3F3291, 0x4238, 0x4E72, {0x85, 0x0A, 0x3F, 0xC1, 0x20, 0x5B, 0x8F, 0x10}};
constexpr GUID kGuidXSystemApi   {0x1B968F2C, 0x04A3, 0x4E57, {0xA9, 0x12, 0x6A, 0x11, 0x8C, 0x99, 0x31, 0x02}};

enum class ApiFamily : uint8_t {
    Generic = 0,
    XTaskQueue,
    XUser,
    XSystem
};

struct GuestApiImplObject {
    void* const*                       vtable = nullptr;
    std::string                        guid_str;
    ApiFamily                          family = ApiFamily::Generic;
    std::array<std::atomic<bool>, 128> logged_slots{};
};

std::string FormatGuidUpper(const GUID* g) {
    if (!g) return "{00000000-0000-0000-0000-000000000000}";
    char buf[64]{};
    std::snprintf(
        buf, sizeof(buf),
        "{%08X-%04X-%04X-%02X%02X-%02X%02X%02X%02X%02X%02X}",
        g->Data1, g->Data2, g->Data3,
        g->Data4[0], g->Data4[1], g->Data4[2], g->Data4[3],
        g->Data4[4], g->Data4[5], g->Data4[6], g->Data4[7]);
    return std::string(buf);
}

bool GuidEquals(const GUID* a, const GUID& b) noexcept {
    if (!a) return false;
    return std::memcmp(a, &b, sizeof(GUID)) == 0;
}

ApiFamily ClassifyApiGuid(const GUID* api_guid, const GUID* riid) noexcept {
    if (GuidEquals(api_guid, kGuidXTaskQueueApi) || GuidEquals(riid, kGuidXTaskQueueApi)) {
        return ApiFamily::XTaskQueue;
    }
    if (GuidEquals(api_guid, kGuidXUserApi) || GuidEquals(riid, kGuidXUserApi)) {
        return ApiFamily::XUser;
    }
    if (GuidEquals(api_guid, kGuidXSystemApi) || GuidEquals(riid, kGuidXSystemApi)) {
        return ApiFamily::XSystem;
    }
    return ApiFamily::Generic;
}

HRESULT SCARLETT_MS_ABI ApiVtable_QueryInterface(
    GuestApiImplObject* This, const GUID* /*riid*/, void** ppvObject) noexcept {
    if (!ppvObject) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppvObject = This;
    return S_OK;
}

ULONG SCARLETT_MS_ABI ApiVtable_AddRef(GuestApiImplObject* /*This*/) noexcept {
    return 2U;
}

ULONG SCARLETT_MS_ABI ApiVtable_Release(GuestApiImplObject* /*This*/) noexcept {
    return 1U;
}

HRESULT RouteKnownFamilyCall(
    GuestApiImplObject* This,
    size_t slot,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3) noexcept {
    if (This->family == ApiFamily::XSystem && slot == 3U && a1 != 0ULL) {
        *reinterpret_cast<uint32_t*>(a1) = scarlett::kernelx::HLE_XSystemGetDeviceType();
        return S_OK;
    }
    if (This->family == ApiFamily::XTaskQueue && slot == 3U && a3 != 0ULL) {
        return HLE_XTaskQueueCreate(
            static_cast<XTaskQueueDispatchMode>(static_cast<uint32_t>(a1)),
            static_cast<XTaskQueueDispatchMode>(static_cast<uint32_t>(a2)),
            reinterpret_cast<XTaskQueueHandle*>(a3));
    }
    if (This->family == ApiFamily::XUser && slot == 3U && a2 != 0ULL) {
        return HLE_XUserAddAsync(static_cast<uint32_t>(a1), reinterpret_cast<XAsyncBlock*>(a2));
    }
    return S_OK;
}

template <size_t Slot>
HRESULT SCARLETT_MS_ABI ApiSlotThunk(
    GuestApiImplObject* This,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3) noexcept {
    if (This) {
        const bool first_hit = !This->logged_slots[Slot].exchange(true, std::memory_order_acq_rel);
        if (Slot < 64U || first_hit) {
            std::fprintf(stdout,
                         "[XGR] ApiVtableCall(GUID=%s, Slot=%zu, Rax=%p, Rcx=%p)\n",
                         This->guid_str.c_str(),
                         Slot,
                         static_cast<const void*>(This->vtable),
                         static_cast<const void*>(This));
        }
    }
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "QueryApiImplSlot");
    if (!This) return S_OK;
    return RouteKnownFamilyCall(This, Slot, a1, a2, a3);
}

template <size_t... Slots>
constexpr std::array<void*, kQueryApiVtableSlots> BuildQueryApiVtable(std::index_sequence<Slots...>) noexcept {
    return {
        reinterpret_cast<void*>(&ApiVtable_QueryInterface),
        reinterpret_cast<void*>(&ApiVtable_AddRef),
        reinterpret_cast<void*>(&ApiVtable_Release),
        reinterpret_cast<void*>(&ApiSlotThunk<Slots + 3U>)...
    };
}

const std::array<void*, kQueryApiVtableSlots> kQueryApiVtable =
    BuildQueryApiVtable(std::make_index_sequence<kQueryApiVtableSlots - 3U>{});

std::mutex g_api_impl_mtx;
std::unordered_map<std::string, std::unique_ptr<GuestApiImplObject>> g_api_impl_cache;

} // namespace

HRESULT SCARLETT_MS_ABI HLE_QueryApiImpl(
    const GUID* apiGuid,
    const GUID* riid,
    void** outInterface) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "QueryApiImpl");
    if (!outInterface) return E_INVALIDARG;

    const std::string api_str  = FormatGuidUpper(apiGuid);
    const std::string riid_str = FormatGuidUpper(riid);
    const std::string cache_key = api_str + "|" + riid_str;

    std::fprintf(stdout, "[XGR] QueryApiImpl(GUID=%s, RIID=%s)\n",
                 api_str.c_str(), riid_str.c_str());

    std::scoped_lock lock(g_api_impl_mtx);
    auto& slot = g_api_impl_cache[cache_key];
    if (!slot) {
        slot = std::make_unique<GuestApiImplObject>();
        slot->vtable   = kQueryApiVtable.data();
        slot->guid_str = api_str;
        slot->family   = ClassifyApiGuid(apiGuid, riid);
    }
    *outInterface = slot.get();
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_InitializeApiImpl() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "InitializeApiImpl");
    return HLE_XGameRuntimeInitialize();
}

HRESULT SCARLETT_MS_ABI HLE_InitializeApiImplEx(const void* options) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "InitializeApiImplEx");
    if (!options) return HLE_XGameRuntimeInitialize();
    return HLE_XGameRuntimeInitializeWithOptions(nullptr);
}

HRESULT SCARLETT_MS_ABI HLE_InitializeApiImplEx2(const void* options, uint32_t /*flags*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "InitializeApiImplEx2");
    return HLE_InitializeApiImplEx(options);
}

HRESULT SCARLETT_MS_ABI HLE_UninitializeApiImpl() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "UninitializeApiImpl");
    return HLE_XGameRuntimeUninitialize();
}

BOOL SCARLETT_MS_ABI HLE_XErrorReport(
    uint32_t options,
    HRESULT hr,
    LPCSTR errorMessage,
    const void* /*reserved*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XErrorReport");
    std::fprintf(stdout, "[XERROR_REPORT] Options=0x%X HRESULT=0x%08X Msg=\"%s\"\n",
                 options, static_cast<unsigned>(hr), errorMessage ? errorMessage : "");
    return TRUE;
}

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitializeWithOptions(
    const XGameRuntimeOptions* options) noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeInitializeWithOptions");
    if (options != nullptr) {
        // Basic canonical user-space sanity check before dereferencing options
        const uintptr_t raw = reinterpret_cast<uintptr_t>(options);
        if (raw < 0x10000ULL || (raw & 0xFFFF000000000000ULL) != 0ULL) {
            return E_INVALIDARG;
        }
        g_XgrDefaultTaskQueue.store(options->defaultTaskQueue, std::memory_order_release);
    }
    const uint32_t refs = g_XgrInitRefCount.fetch_add(1U, std::memory_order_acq_rel) + 1U;
    std::fprintf(stdout,
                 "[XGR_LIFECYCLE] XGameRuntimeInitializeWithOptions(Options=%p, Queue=%p, Refs=%u) -> S_OK.\n",
                 static_cast<const void*>(options),
                 static_cast<void*>(g_XgrDefaultTaskQueue.load(std::memory_order_acquire)),
                 refs);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeInitialize() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeInitialize");
    return HLE_XGameRuntimeInitializeWithOptions(nullptr);
}

HRESULT SCARLETT_MS_ABI HLE_XGameRuntimeUninitialize() noexcept {
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "XGameRuntimeUninitialize");
    uint32_t cur = g_XgrInitRefCount.load(std::memory_order_acquire);
    while (cur > 0U && !g_XgrInitRefCount.compare_exchange_weak(cur, cur - 1U, std::memory_order_acq_rel)) {
    }
    if (cur <= 1U) {
        g_XgrDefaultTaskQueue.store(nullptr, std::memory_order_release);
    }
    std::fprintf(stdout,
                 "[XGR_LIFECYCLE] XGameRuntimeUninitialize(RemainingRefs=%u) -> S_OK.\n",
                 cur > 0U ? (cur - 1U) : 0U);
    return S_OK;
}

bool IsXGameRuntimeInitialized() noexcept {
    return g_XgrInitRefCount.load(std::memory_order_acquire) > 0U;
}

HRESULT __stdcall HLE_XPackageGetStatus(
    const char* package_id,
    XPackageStatus* status) noexcept {
    
    if (!status) return E_INVALIDARG;
    
    // Always report a completed installation state for requested packages on the host
    *status = XPackageStatus::Completed;
    std::fprintf(stdout, "[XPACKAGE] GetStatus for package '%s' -> Completed.\n", package_id ? package_id : "Main");
    return S_OK;
}

HRESULT __stdcall HLE_XPackageGetCurrentProcessPackageIdentifier(
    size_t buffer_size,
    char* buffer,
    size_t* buffer_used) noexcept {
    
    const char* fake_pkg_id = "PKG-RETAIL-SCARLETT-MAIN-001";
    const size_t len = std::strlen(fake_pkg_id) + 1;

    if (buffer_used) {
        *buffer_used = len;
    }

    if (!buffer) {
        return S_OK;
    }

    if (buffer_size < len) {
        return E_NOT_SUFFICIENT_BUFFER;
    }

    std::memcpy(buffer, fake_pkg_id, len);
    return S_OK;
}

HRESULT __stdcall HLE_XGameLifecycleRegisterCallbacks(
    XTaskQueueHandle /*queue*/,
    void* /*context*/,
    XGameLifecycleCallback /*suspending_callback*/,
    XGameLifecycleCallback /*resuming_callback*/,
    uint64_t* registration_token) noexcept {
    
    if (!registration_token) return E_INVALIDARG;

    // Output a valid unique callback registration handle
    *registration_token = g_NextLifecycleToken.fetch_add(1, std::memory_order_relaxed);
    
    std::fprintf(stdout, "[XGR_LIFECYCLE] Game Lifecycle Suspend/Resume callbacks registered successfully.\n");
    return S_OK;
}

void __stdcall HLE_XGameLifecycleUnregisterCallbacks(
    uint64_t registration_token) noexcept {
    std::fprintf(stdout, "[XGR_LIFECYCLE] Unregistered lifecycle callback token: %llu.\n", 
                 static_cast<unsigned long long>(registration_token));
}

}