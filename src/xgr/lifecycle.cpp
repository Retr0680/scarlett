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

// Known GDK API family GUIDs
constexpr GUID kGuidXTaskQueueGdk{0x073B7DCB, 0x1FCF, 0x4030, {0x94, 0xBE, 0xE3, 0xC9, 0xEB, 0x62, 0x34, 0x28}};
constexpr GUID kGuidXTaskQueueApi{0x7A48477B, 0x3D62, 0x4E8E, {0x9D, 0x38, 0x4F, 0x62, 0xC1, 0x1D, 0x40, 0x01}};
constexpr GUID kGuidXUserApi     {0x5A3F3291, 0x4238, 0x4E72, {0x85, 0x0A, 0x3F, 0xC1, 0x20, 0x5B, 0x8F, 0x10}};
constexpr GUID kGuidXSystemRuntimeApi{0x37E56907, 0x2F10, 0x41E8, {0xB7, 0x2F, 0x36, 0xED, 0xB1, 0x85, 0x33, 0x1A}};
constexpr GUID kGuidXSystemApi   {0x1B968F2C, 0x04A3, 0x4E57, {0xA9, 0x12, 0x6A, 0x11, 0x8C, 0x99, 0x31, 0x02}};
constexpr GUID kGuidRuntimeObjApi{0x01ACD177, 0x91F9, 0x4763, {0xA3, 0x8E, 0xCC, 0xBB, 0x55, 0xCE, 0x32, 0xE0}};
constexpr GUID kGuidSystemIdApi  {0xF4FAF4D4, 0x2D04, 0x4FCE, {0xB3, 0xE0, 0x47, 0x4A, 0x71, 0x3A, 0x3E, 0x84}};

enum class ApiFamily : uint8_t {
    Generic = 0,
    XTaskQueue,
    XUser,
    XSystem
};

struct GuestApiImplObject {
    void* const*                       vtable = nullptr;
    GUID                               api_guid{};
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
    if (GuidEquals(api_guid, kGuidXTaskQueueGdk) || GuidEquals(riid, kGuidXTaskQueueGdk) ||
        GuidEquals(api_guid, kGuidXTaskQueueApi) || GuidEquals(riid, kGuidXTaskQueueApi)) {
        return ApiFamily::XTaskQueue;
    }
    if (GuidEquals(api_guid, kGuidXUserApi) || GuidEquals(riid, kGuidXUserApi)) {
        return ApiFamily::XUser;
    }
    if (GuidEquals(api_guid, kGuidXSystemRuntimeApi) || GuidEquals(riid, kGuidXSystemRuntimeApi) ||
        GuidEquals(api_guid, kGuidXSystemApi) || GuidEquals(riid, kGuidXSystemApi)) {
        return ApiFamily::XSystem;
    }
    return ApiFamily::Generic;
}

bool IsWritableGuestRange(uint64_t addr, size_t bytes) noexcept {
    if (addr < 0x10000ULL || addr > 0x00007FFFFFFFFFFFULL || (addr & 0x3ULL) != 0ULL) {
        return false;
    }
    FILE* fp = std::fopen("/proc/self/maps", "r");
    if (!fp) return false;

    const uint64_t end_req = addr + static_cast<uint64_t>(bytes);
    char line[512]{};
    bool ok = false;
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        unsigned long long s = 0, e = 0;
        char perms[8]{};
        if (std::sscanf(line, "%llx-%llx %4s", &s, &e, perms) != 3) continue;
        if (addr >= static_cast<uint64_t>(s) && end_req <= static_cast<uint64_t>(e)) {
            ok = (perms[0] == 'r' && perms[1] == 'w');
            break;
        }
        if (static_cast<uint64_t>(s) > addr) break;
    }
    std::fclose(fp);
    return ok;
}

bool IsWritableOutQword(uint64_t addr, bool guest_vmem_only = false) noexcept {
    if (guest_vmem_only && (addr < 0x020000000000ULL || addr >= 0x021000000000ULL)) {
        return false;
    }
    return IsWritableGuestRange(addr, sizeof(uint64_t));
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

HRESULT DispatchApiVtableSlot(
    GuestApiImplObject* obj,
    uint32_t slot,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3,
    uint64_t a4) noexcept {
    if (!obj) return S_OK;

    const bool first_hit = !obj->logged_slots[slot].exchange(true, std::memory_order_acq_rel);
    if (slot < 64U || first_hit) {
        std::fprintf(stdout,
                     "[XGR] ApiVtableCall(GUID=%s, Slot=%u, Rax=%p, Rcx=%p, a1=0x%llX, a2=0x%llX, a3=0x%llX, a4=0x%llX)\n",
                     obj->guid_str.c_str(),
                     slot,
                     static_cast<const void*>(obj->vtable),
                     static_cast<const void*>(obj),
                     static_cast<unsigned long long>(a1),
                     static_cast<unsigned long long>(a2),
                     static_cast<unsigned long long>(a3),
                     static_cast<unsigned long long>(a4));
    }
    scarlett::cpu::RecordRecentHleCall("xgameruntime.dll", "QueryApiImplSlot");

    if (obj->family == ApiFamily::XTaskQueue) {
        if (slot == 12U || slot == 3U) {
            if (IsWritableOutQword(a3)) {
                auto* out_q = reinterpret_cast<XTaskQueueHandle*>(a3);
                const HRESULT hr = HLE_XTaskQueueCreate(
                    static_cast<XTaskQueueDispatchMode>(static_cast<uint32_t>(a1)),
                    static_cast<XTaskQueueDispatchMode>(static_cast<uint32_t>(a2)),
                    out_q);
                std::fprintf(stdout, "[XGR] QueryApiImpl XTaskQueueCreate(Slot=%u) -> Queue=%p (hr=0x%08X)\n",
                             slot, static_cast<void*>(*out_q), static_cast<unsigned>(hr));
                return hr;
            }
            if (IsWritableOutQword(a2)) {
                auto* out_q = reinterpret_cast<XTaskQueueHandle*>(a2);
                const HRESULT hr = HLE_XTaskQueueCreate(
                    XTaskQueueDispatchMode::ThreadPool,
                    XTaskQueueDispatchMode::ThreadPool,
                    out_q);
                std::fprintf(stdout, "[XGR] QueryApiImpl XTaskQueueCreate2(Slot=%u) -> Queue=%p (hr=0x%08X)\n",
                             slot, static_cast<void*>(*out_q), static_cast<unsigned>(hr));
                return hr;
            }
        } else if (slot >= 4U && slot < 29U) {
            const uint64_t candidates[3] = {a3, a2, a1};
            for (uint64_t ptr : candidates) {
                if (IsWritableOutQword(ptr)) {
                    auto* slot_ptr = reinterpret_cast<uint64_t*>(ptr);
                    if (*slot_ptr == 0ULL) {
                        XTaskQueueHandle q = nullptr;
                        if (SUCCEEDED(HLE_XTaskQueueCreate(
                                XTaskQueueDispatchMode::ThreadPool,
                                XTaskQueueDispatchMode::ThreadPool,
                                &q))) {
                            *slot_ptr = reinterpret_cast<uint64_t>(q);
                        }
                    }
                    break;
                }
            }
        }
        return S_OK;
    }

    if (obj->family == ApiFamily::XSystem) {
        if (GuidEquals(&obj->api_guid, kGuidXSystemApi) && slot == 3U && IsWritableGuestRange(a1, 4U)) {
            *reinterpret_cast<uint32_t*>(a1) = scarlett::kernelx::HLE_XSystemGetDeviceType();
            return S_OK;
        }
        // Treat {37E56907-2F10-41E8-B72F-36EDB185331A} Slot=15 strictly as a 16-byte struct
        // (`struct { uint64_t value; uint32_t reserved; uint8_t flag; }`) because callers pass
        // a 16-byte stack frame (&rsp[0x40] with saved %rsi at +0x10 and return RIP at +0x18)
        // and may leave stale register garbage in R8/R9.
        if (GuidEquals(&obj->api_guid, kGuidXSystemRuntimeApi) && slot == 15U) {
            if (IsWritableGuestRange(a1, 16U)) {
                uint64_t base_qword = 0ULL;
                std::memcpy(&base_qword, reinterpret_cast<const void*>(a1), sizeof(base_qword));
                if (base_qword == 0ULL) {
                    base_qword = 0x000000010000100FULL;
                    std::memcpy(reinterpret_cast<void*>(a1), &base_qword, sizeof(base_qword));
                }
                reinterpret_cast<uint8_t*>(a1)[0x0CU] = 1U;
                std::fprintf(stdout,
                             "[XGR] QueryApiImpl(%s, Slot=15) populated 16B struct (arg1=0x%012llX, flag@+0x0C=1)\n",
                             obj->guid_str.c_str(),
                             static_cast<unsigned long long>(base_qword));
            }
            return S_OK;
        }
        // Only write >16-byte char buffers on other XSystem slots when dst is verified non-stack
        // (< 0x700000000000ULL or inside 64 GB guest arena) and paired with a valid out-length ptr.
        const bool is_non_stack_dst =
            (a1 >= 0x020000000000ULL && a1 < 0x021000000000ULL) || (a1 < 0x700000000000ULL);
        if (is_non_stack_dst && a2 >= 16ULL && a2 <= 512ULL &&
            IsWritableGuestRange(a1, static_cast<size_t>(a2)) && IsWritableOutQword(a3)) {
            static constexpr char kDefaultIdStr[] = "00000000.00000000.00000000.00000000.00";
            const size_t max_chars = static_cast<size_t>(a2) - 1U;
            const size_t copy_len = std::min(max_chars, sizeof(kDefaultIdStr) - 1U);
            auto* dst = reinterpret_cast<char*>(a1);
            std::memcpy(dst, kDefaultIdStr, copy_len);
            dst[copy_len] = '\0';
            const size_t written_len = copy_len + 1U;
            *reinterpret_cast<size_t*>(a3) = written_len;
            std::fprintf(stdout,
                         "[XGR] QueryApiImpl(%s, Slot=%u) populated string=\"%s\" (len=%zu)\n",
                         obj->guid_str.c_str(), slot, dst, written_len);
            return S_OK;
        }
        const uint64_t args[4] = {a1, a2, a3, a4};
        for (size_t i = 0; i < 4U; ++i) {
            const bool guest_only = (i == 3U);
            if (IsWritableOutQword(args[i], guest_only)) {
                auto* out_val = reinterpret_cast<uint64_t*>(args[i]);
                if (*out_val == 0ULL) {
                    *out_val = 0x0000000100001000ULL + static_cast<uint64_t>(slot);
                    std::fprintf(stdout,
                                 "[XGR] QueryApiImpl(%s, Slot=%u) populated arg%zu=0x%012llX\n",
                                 obj->guid_str.c_str(), slot, i + 1U,
                                 static_cast<unsigned long long>(*out_val));
                }
            }
        }
        return S_OK;
    }

    if (obj->family == ApiFamily::XUser && slot == 3U && IsWritableGuestRange(a2, 8U)) {
        return HLE_XUserAddAsync(static_cast<uint32_t>(a1), reinterpret_cast<XAsyncBlock*>(a2));
    }

    if (GuidEquals(&obj->api_guid, kGuidRuntimeObjApi) && slot == 33U) {
        if (IsWritableOutQword(a1)) {
            auto* p1 = reinterpret_cast<uint64_t*>(a1);
            if (*p1 == 0ULL) {
                *p1 = 0x0000000100001000ULL + static_cast<uint64_t>(slot);
                std::fprintf(stdout, "[XGR] QueryApiImpl(%s, Slot=33) populated arg1=0x%012llX\n",
                             obj->guid_str.c_str(), static_cast<unsigned long long>(*p1));
            }
        }
        if (IsWritableOutQword(a4)) {
            auto* p4 = reinterpret_cast<uint64_t*>(a4);
            if (*p4 == 0ULL) {
                *p4 = 0x0000000100002000ULL + static_cast<uint64_t>(slot);
                std::fprintf(stdout, "[XGR] QueryApiImpl(%s, Slot=33) populated arg4=0x%012llX\n",
                             obj->guid_str.c_str(), static_cast<unsigned long long>(*p4));
            }
        }
        return S_OK;
    }

    if (GuidEquals(&obj->api_guid, kGuidSystemIdApi) && slot == 4U &&
        a1 >= 16ULL && a1 <= 4096ULL && IsWritableGuestRange(a2, static_cast<size_t>(a1))) {
        static constexpr char kDefaultSystemId[] = "00000000.00000000.00000000.00000000.00";
        const size_t max_chars = static_cast<size_t>(a1) - 1U;
        const size_t copy_len = std::min(max_chars, sizeof(kDefaultSystemId) - 1U);
        auto* dst = reinterpret_cast<char*>(a2);
        std::memcpy(dst, kDefaultSystemId, copy_len);
        dst[copy_len] = '\0';
        const size_t written_len = copy_len + 1U;
        if (IsWritableOutQword(a4)) {
            *reinterpret_cast<size_t*>(a4) = written_len;
        }
        std::fprintf(stdout,
                     "[XGR] QueryApiImpl(%s, Slot=4) populated string=\"%s\" (len=%zu)\n",
                     obj->guid_str.c_str(), dst, written_len);
        return S_OK;
    }

    return S_OK;
}

template <size_t Slot>
HRESULT SCARLETT_MS_ABI ApiSlotThunk(
    GuestApiImplObject* This,
    uint64_t a1,
    uint64_t a2,
    uint64_t a3,
    uint64_t a4) noexcept {
    return DispatchApiVtableSlot(This, static_cast<uint32_t>(Slot), a1, a2, a3, a4);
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
        if (apiGuid) slot->api_guid = *apiGuid;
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