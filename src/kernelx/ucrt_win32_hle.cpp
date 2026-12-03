#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include "scarlett/kernelx/kernelx_mvp.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include "scarlett/xstorage/virtual_volume_router.hpp"
#include <algorithm>
#include <asm/prctl.h>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <climits>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <limits>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <random>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <unordered_map>
#include <vector>

namespace scarlett::kernelx {

namespace {

constexpr uint64_t kCrtDataPageVa       = 0x0200017E0000ULL;
constexpr size_t   kCrtDataPageBytes    = 0x10000ULL;
constexpr uint64_t kGuestHeapBaseVa     = 0x020010000000ULL;
constexpr uint64_t kGuestHeapLimitVa    = 0x020090000000ULL;
constexpr uint32_t kHeapMagic           = 0x564D4548U; // 'VMEH'
constexpr size_t   kTruncate            = static_cast<size_t>(-1);

struct alignas(16) HeapBlockHeader {
    size_t   payload_size;
    uint32_t magic;
    uint32_t in_use;
};
static_assert(sizeof(HeapBlockHeader) == 16);

struct CrtDataPage {
    int   argc;
    int   commode;
    int   fmode;
    int   new_mode;
    int   pad0;
    char** argv_ptr;
    char*  argv[2];
    char   arg0[64];
};

std::mutex                    g_crt_mtx;
CrtDataPage*                  g_crt_page = nullptr;
std::vector<GuestPvfvFn>      g_atexit_fns;
std::atomic<uint32_t>         g_rand_seed{1U};
thread_local int              tl_crt_errno = 0;
thread_local DWORD            tl_win32_last_error = 0U;

std::mutex                    g_heap_mtx;
uint64_t                      g_heap_cursor = kGuestHeapBaseVa;
uint64_t                      g_heap_mapped_end = kGuestHeapBaseVa;
std::vector<HeapBlockHeader*> g_heap_blocks;

std::mutex                    g_srw_mtx;
std::condition_variable       g_srw_cv;

CrtDataPage* EnsureCrtPage() noexcept {
    std::scoped_lock lock(g_crt_mtx);
    if (g_crt_page) return g_crt_page;

    void* ptr = reinterpret_cast<void*>(kCrtDataPageVa);
    if (mprotect(ptr, kCrtDataPageBytes, PROT_READ | PROT_WRITE) != 0) {
        ptr = mmap(nullptr, kCrtDataPageBytes, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (ptr == MAP_FAILED) {
            static CrtDataPage fallback_page{};
            ptr = &fallback_page;
        }
    }
    auto* page = static_cast<CrtDataPage*>(ptr);
    if (page->argc == 0) {
        std::memset(page, 0, sizeof(CrtDataPage));
        std::memcpy(page->arg0, "scarlett_title.exe", 19);
        page->argc     = 1;
        page->argv[0]  = page->arg0;
        page->argv[1]  = nullptr;
        page->argv_ptr = page->argv;
    }
    g_crt_page = page;
    return g_crt_page;
}

void* GuestHeapAlloc(size_t size) noexcept {
    const size_t aligned_sz = std::max<size_t>(16U, (size + 15U) & ~size_t(15U));
    std::scoped_lock lock(g_heap_mtx);

    for (HeapBlockHeader* blk : g_heap_blocks) {
        if (blk && blk->in_use == 0U && blk->payload_size >= aligned_sz) {
            blk->in_use = 1U;
            return reinterpret_cast<uint8_t*>(blk) + sizeof(HeapBlockHeader);
        }
    }

    const size_t total_bytes = sizeof(HeapBlockHeader) + aligned_sz;
    if (g_heap_cursor + total_bytes <= kGuestHeapLimitVa) {
        if (g_heap_cursor + total_bytes > g_heap_mapped_end) {
            const size_t page_span = ((g_heap_cursor + total_bytes - g_heap_mapped_end) + 0xFFFFULL) & ~size_t(0xFFFFULL);
            if (mprotect(reinterpret_cast<void*>(g_heap_mapped_end), page_span, PROT_READ | PROT_WRITE) == 0) {
                g_heap_mapped_end += page_span;
            }
        }
        if (g_heap_cursor + total_bytes <= g_heap_mapped_end) {
            auto* blk = reinterpret_cast<HeapBlockHeader*>(g_heap_cursor);
            blk->payload_size = aligned_sz;
            blk->magic        = kHeapMagic;
            blk->in_use       = 1U;
            g_heap_cursor += total_bytes;
            g_heap_blocks.push_back(blk);
            return reinterpret_cast<uint8_t*>(blk) + sizeof(HeapBlockHeader);
        }
    }

    // Fallback outside reserved arena if exhausted or arena uninitialized
    void* raw = std::malloc(sizeof(HeapBlockHeader) + aligned_sz);
    if (!raw) return nullptr;
    auto* blk = static_cast<HeapBlockHeader*>(raw);
    blk->payload_size = aligned_sz;
    blk->magic        = kHeapMagic;
    blk->in_use       = 1U;
    return static_cast<uint8_t*>(raw) + sizeof(HeapBlockHeader);
}

void GuestHeapFree(void* ptr) noexcept {
    if (!ptr) return;
    auto* blk = reinterpret_cast<HeapBlockHeader*>(static_cast<uint8_t*>(ptr) - sizeof(HeapBlockHeader));
    if (blk->magic != kHeapMagic) {
        return;
    }
    const uint64_t addr = reinterpret_cast<uint64_t>(blk);
    if (addr >= kGuestHeapBaseVa && addr < kGuestHeapLimitVa) {
        std::scoped_lock lock(g_heap_mtx);
        blk->in_use = 0U;
        return;
    }
    blk->magic = 0U;
    std::free(blk);
}

void* GuestHeapRealloc(void* ptr, size_t new_size) noexcept {
    if (!ptr) return GuestHeapAlloc(new_size);
    if (new_size == 0U) {
        GuestHeapFree(ptr);
        return nullptr;
    }
    auto* blk = reinterpret_cast<HeapBlockHeader*>(static_cast<uint8_t*>(ptr) - sizeof(HeapBlockHeader));
    if (blk->magic != kHeapMagic) return GuestHeapAlloc(new_size);
    if (blk->payload_size >= new_size) {
        return ptr;
    }
    void* dst = GuestHeapAlloc(new_size);
    if (!dst) return nullptr;
    std::memcpy(dst, ptr, blk->payload_size);
    GuestHeapFree(ptr);
    return dst;
}

template <typename CharT>
struct FmtBuffer {
    CharT* dst = nullptr;
    size_t cap = 0;
    size_t written = 0;

    void PushChar(CharT ch) noexcept {
        if (dst && written + 1U < cap) {
            dst[written] = ch;
        }
        ++written;
    }
    void PushAscii(std::string_view sv) noexcept {
        for (char c : sv) {
            PushChar(static_cast<CharT>(static_cast<unsigned char>(c)));
        }
    }
    void PushUtf16(const char16_t* ws, size_t max_chars = SIZE_MAX) noexcept {
        if (!ws) {
            PushAscii("(null)");
            return;
        }
        for (size_t i = 0; i < max_chars && ws[i] != u'\0'; ++i) {
            if constexpr (sizeof(CharT) == 2) {
                PushChar(static_cast<CharT>(ws[i]));
            } else {
                const uint16_t u = static_cast<uint16_t>(ws[i]);
                if (u < 0x80U) {
                    PushChar(static_cast<CharT>(u));
                } else {
                    PushChar(static_cast<CharT>('?'));
                }
            }
        }
    }
};

template <typename CharT>
int FormatMsVaList(
    CharT* buffer,
    size_t buffer_count,
    size_t max_chars,
    const CharT* format,
    const uint64_t* args) noexcept {
    if (!format) {
        tl_crt_errno = 22; // EINVAL
        return -1;
    }
    if (buffer && buffer_count > 0U) buffer[0] = CharT(0);

    FmtBuffer<CharT> out{};
    out.dst = buffer;
    out.cap = buffer_count;
    size_t arg_idx = 0;
    auto next_u64 = [&]() -> uint64_t {
        return args ? args[arg_idx++] : 0ULL;
    };

    const CharT* p = format;
    while (*p != CharT(0)) {
        if (*p != CharT('%')) {
            out.PushChar(*p++);
            continue;
        }
        ++p;
        if (*p == CharT('%')) {
            out.PushChar(CharT('%'));
            ++p;
            continue;
        }

        // Parse flags
        bool left_align = false, zero_pad = false, show_plus = false, alt_form = false;
        while (*p == CharT('-') || *p == CharT('+') || *p == CharT(' ') ||
               *p == CharT('0') || *p == CharT('#')) {
            if (*p == CharT('-')) left_align = true;
            else if (*p == CharT('0')) zero_pad = true;
            else if (*p == CharT('+')) show_plus = true;
            else if (*p == CharT('#')) alt_form = true;
            ++p;
        }
        (void)show_plus;

        int width = 0;
        if (*p == CharT('*')) {
            width = static_cast<int>(static_cast<int32_t>(next_u64()));
            ++p;
        } else {
            while (*p >= CharT('0') && *p <= CharT('9')) {
                width = width * 10 + static_cast<int>(*p - CharT('0'));
                ++p;
            }
        }

        int prec = -1;
        if (*p == CharT('.')) {
            ++p;
            prec = 0;
            if (*p == CharT('*')) {
                prec = static_cast<int>(static_cast<int32_t>(next_u64()));
                ++p;
            } else {
                while (*p >= CharT('0') && *p <= CharT('9')) {
                    prec = prec * 10 + static_cast<int>(*p - CharT('0'));
                    ++p;
                }
            }
        }

        // Length modifier
        enum class LenMod { Def, H, L, LL, Z } len = LenMod::Def;
        if (*p == CharT('h')) {
            len = LenMod::H;
            ++p;
        } else if (*p == CharT('l')) {
            ++p;
            if (*p == CharT('l')) { len = LenMod::LL; ++p; }
            else len = LenMod::L;
        } else if (*p == CharT('z') || *p == CharT('t')) {
            len = LenMod::Z;
            ++p;
        } else if (*p == CharT('I') && p[1] == CharT('6') && p[2] == CharT('4')) {
            len = LenMod::LL;
            p += 3;
        } else if (*p == CharT('I') && p[1] == CharT('3') && p[2] == CharT('2')) {
            ++p; ++p; ++p;
        } else if (*p == CharT('w')) {
            len = LenMod::L;
            ++p;
        }

        const uint32_t spec = static_cast<uint32_t>(*p);
        if (spec == 0U) break;
        ++p;

        char tmp[128]{};
        if (spec == 'd' || spec == 'i') {
            int64_t val = (len == LenMod::LL || len == LenMod::Z)
                ? static_cast<int64_t>(next_u64())
                : static_cast<int64_t>(static_cast<int32_t>(next_u64()));
            char fmt_buf[32]{};
            if (zero_pad && width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%0%d" "lld", width);
            else if (left_align && width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%-%d" "lld", width);
            else if (width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%%d" "lld", width);
            else std::snprintf(fmt_buf, sizeof(fmt_buf), "%%lld");
            std::snprintf(tmp, sizeof(tmp), fmt_buf, static_cast<long long>(val));
            out.PushAscii(tmp);
        } else if (spec == 'u' || spec == 'x' || spec == 'X' || spec == 'o') {
            uint64_t val = (len == LenMod::LL || len == LenMod::Z)
                ? next_u64()
                : static_cast<uint64_t>(static_cast<uint32_t>(next_u64()));
            char fmt_buf[32]{};
            const char sc = static_cast<char>(spec);
            if (alt_form && zero_pad && width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%#0%dll%c", width, sc);
            else if (zero_pad && width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%0%dll%c", width, sc);
            else if (width > 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%%dll%c", width, sc);
            else std::snprintf(fmt_buf, sizeof(fmt_buf), "%%ll%c", sc);
            std::snprintf(tmp, sizeof(tmp), fmt_buf, static_cast<unsigned long long>(val));
            out.PushAscii(tmp);
        } else if (spec == 'p') {
            const uint64_t val = next_u64();
            std::snprintf(tmp, sizeof(tmp), "%016llX", static_cast<unsigned long long>(val));
            out.PushAscii(tmp);
        } else if (spec == 'f' || spec == 'F' || spec == 'e' || spec == 'E' || spec == 'g' || spec == 'G') {
            const uint64_t raw = next_u64();
            double dval = 0.0;
            std::memcpy(&dval, &raw, sizeof(dval));
            char fmt_buf[32]{};
            if (prec >= 0) std::snprintf(fmt_buf, sizeof(fmt_buf), "%%.%d%c", prec, static_cast<char>(spec));
            else std::snprintf(fmt_buf, sizeof(fmt_buf), "%%%c", static_cast<char>(spec));
            std::snprintf(tmp, sizeof(tmp), fmt_buf, dval);
            out.PushAscii(tmp);
        } else if (spec == 'c' || spec == 'C') {
            out.PushChar(static_cast<CharT>(next_u64() & 0xFFFFULL));
        } else if (spec == 's' || spec == 'S') {
            const uint64_t ptr_val = next_u64();
            const size_t limit = (prec >= 0) ? static_cast<size_t>(prec) : SIZE_MAX;
            const bool is_wide_arg = (sizeof(CharT) == 2 && spec == 's' && len != LenMod::H) ||
                                     (sizeof(CharT) == 1 && (spec == 'S' || len == LenMod::L));
            if (is_wide_arg) {
                out.PushUtf16(reinterpret_cast<const char16_t*>(static_cast<uintptr_t>(ptr_val)), limit);
            } else {
                const char* s = reinterpret_cast<const char*>(static_cast<uintptr_t>(ptr_val));
                if (!s) {
                    out.PushAscii("(null)");
                } else {
                    for (size_t i = 0; i < limit && s[i] != '\0'; ++i) {
                        out.PushChar(static_cast<CharT>(static_cast<unsigned char>(s[i])));
                    }
                }
            }
        } else if (spec == 'n') {
            (void)next_u64();
        } else {
            out.PushChar(static_cast<CharT>(spec));
        }
    }

    if (buffer && buffer_count > 0U) {
        size_t nul_pos = std::min(out.written, buffer_count - 1U);
        if (max_chars != kTruncate) {
            nul_pos = std::min(nul_pos, max_chars);
        }
        buffer[nul_pos] = CharT(0);
    }
    return static_cast<int>(out.written);
}

uint64_t CurrentFileTime100Ns() noexcept {
    const auto now = std::chrono::system_clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    constexpr uint64_t kEpochDiff100Ns = 116444736000000000ULL;
    return kEpochDiff100Ns + static_cast<uint64_t>(ns / 100LL);
}

} // namespace

// --- MSVC UCRT Startup & Args ---

void SCARLETT_MS_ABI HLE__initterm(const GuestPvfvFn* pfbegin, const GuestPvfvFn* pfend) {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-runtime-l1-1-0.dll", "_initterm");
    if (!pfbegin || !pfend) return;
    for (const GuestPvfvFn* it = pfbegin; it < pfend; ++it) {
        if (*it) (*it)();
    }
}

int SCARLETT_MS_ABI HLE__initterm_e(const GuestPifvFn* pfbegin, const GuestPifvFn* pfend) {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-runtime-l1-1-0.dll", "_initterm_e");
    if (!pfbegin || !pfend) return 0;
    for (const GuestPifvFn* it = pfbegin; it < pfend; ++it) {
        if (*it) {
            const int rc = (*it)();
            if (rc != 0) return rc;
        }
    }
    return 0;
}

int* SCARLETT_MS_ABI HLE___p___argc() noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-runtime-l1-1-0.dll", "__p___argc");
    return &EnsureCrtPage()->argc;
}

char*** SCARLETT_MS_ABI HLE___p___argv() noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-runtime-l1-1-0.dll", "__p___argv");
    return &EnsureCrtPage()->argv_ptr;
}

char* SCARLETT_MS_ABI HLE__get_narrow_winmain_command_line() noexcept {
    return EnsureCrtPage()->arg0;
}

int SCARLETT_MS_ABI HLE__initialize_narrow_environment() noexcept { return 0; }
int SCARLETT_MS_ABI HLE__configure_narrow_argv(int) noexcept { return 0; }

int SCARLETT_MS_ABI HLE__initialize_onexit_table(GuestOnexitTable* table) noexcept {
    if (!table) return -1;
    void* mem = GuestHeapAlloc(sizeof(void*) * 32U);
    table->_first = static_cast<void**>(mem);
    table->_last  = table->_first;
    table->_end   = table->_first ? (table->_first + 32U) : nullptr;
    return mem ? 0 : -1;
}

int SCARLETT_MS_ABI HLE__register_onexit_function(GuestOnexitTable* table, GuestOnexitFn fn) noexcept {
    if (!table || !fn) return -1;
    if (!table->_first || table->_last >= table->_end) {
        std::scoped_lock lock(g_crt_mtx);
        g_atexit_fns.push_back(reinterpret_cast<GuestPvfvFn>(fn));
        return 0;
    }
    *table->_last++ = reinterpret_cast<void*>(fn);
    return 0;
}

int SCARLETT_MS_ABI HLE__crt_atexit(GuestPvfvFn fn) noexcept {
    if (!fn) return -1;
    std::scoped_lock lock(g_crt_mtx);
    g_atexit_fns.push_back(fn);
    return 0;
}

void  SCARLETT_MS_ABI HLE__register_thread_local_exe_atexit_callback(void*) noexcept {}
void  SCARLETT_MS_ABI HLE__set_app_type(int) noexcept {}
int   SCARLETT_MS_ABI HLE__seh_filter_exe(unsigned long, PEXCEPTION_POINTERS) noexcept { return EXCEPTION_CONTINUE_SEARCH; }
int*  SCARLETT_MS_ABI HLE__errno() noexcept { return &tl_crt_errno; }
int   SCARLETT_MS_ABI HLE__get_errno(int* pValue) noexcept { if (pValue) *pValue = tl_crt_errno; return 0; }
int   SCARLETT_MS_ABI HLE__set_errno(int value) noexcept { tl_crt_errno = value; return 0; }

std::FILE* SCARLETT_MS_ABI HLE___acrt_iob_func(unsigned index) noexcept {
    if (index == 0U) return stdin;
    if (index == 1U) return stdout;
    return stderr;
}

int* SCARLETT_MS_ABI HLE___p__commode() noexcept { return &EnsureCrtPage()->commode; }

int SCARLETT_MS_ABI HLE__set_fmode(int mode) noexcept {
    EnsureCrtPage()->fmode = mode;
    return 0;
}

int SCARLETT_MS_ABI HLE__set_new_mode(int newhandlermode) noexcept {
    auto* page = EnsureCrtPage();
    const int prev = page->new_mode;
    page->new_mode = newhandlermode;
    return prev;
}

int SCARLETT_MS_ABI HLE__configthreadlocale(int) noexcept { return 0; }

void SCARLETT_MS_ABI HLE__cexit() noexcept {
    std::vector<GuestPvfvFn> fns;
    {
        std::scoped_lock lock(g_crt_mtx);
        fns.swap(g_atexit_fns);
    }
    for (auto it = fns.rbegin(); it != fns.rend(); ++it) {
        if (*it) (*it)();
    }
    std::fflush(nullptr);
}

void SCARLETT_MS_ABI HLE__c_exit() noexcept {
    std::fflush(nullptr);
}

void SCARLETT_MS_ABI HLE_exit(int status) {
    HLE__cexit();
    std::_Exit(status);
}

void SCARLETT_MS_ABI HLE__exit(int status) {
    std::fflush(nullptr);
    std::_Exit(status);
}

void SCARLETT_MS_ABI HLE_abort() {
    std::fprintf(stderr, "[UCRT] Guest called abort().\n");
    std::fflush(nullptr);
    std::abort();
}

void SCARLETT_MS_ABI HLE_terminate() {
    std::fprintf(stderr, "[UCRT] Guest called terminate().\n");
    HLE_abort();
}

// --- Heap, Memory & String ---

void* SCARLETT_MS_ABI HLE_malloc(size_t size) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-heap-l1-1-0.dll", "malloc");
    return GuestHeapAlloc(size);
}

void* SCARLETT_MS_ABI HLE_calloc(size_t num, size_t size) noexcept {
    if (num > 0U && size > (SIZE_MAX / num)) return nullptr;
    const size_t total = num * size;
    void* p = GuestHeapAlloc(total);
    if (p && total > 0U) std::memset(p, 0, total);
    return p;
}

void* SCARLETT_MS_ABI HLE_realloc(void* ptr, size_t new_size) noexcept {
    return GuestHeapRealloc(ptr, new_size);
}

namespace {

bool IsMappedGuestRange(const void* ptr, size_t len) noexcept {
    if (!ptr) return false;
    const uint64_t addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(ptr));
    if (addr < 0x100000ULL || addr >= 0xFFFFFFFFFFFF0000ULL) {
        return false;
    }
    const uint64_t eff_len = (len > 0U) ? static_cast<uint64_t>(len) : 1ULL;
    if ((eff_len - 1ULL) > (std::numeric_limits<uint64_t>::max() - addr)) {
        return false;
    }
    const uint64_t last_byte = addr + (eff_len - 1ULL);
    if (last_byte >= 0xFFFFFFFFFFFF0000ULL) {
        return false;
    }

    constexpr uint64_t kPageSize   = 4096ULL;
    constexpr uint64_t kPageMask   = kPageSize - 1ULL;
    constexpr size_t   kChunkPages = 256U;
    const uint64_t first_page  = addr & ~kPageMask;
    const uint64_t last_page   = last_byte & ~kPageMask;
    const size_t   total_pages = static_cast<size_t>(((last_page - first_page) / kPageSize) + 1ULL);

    const int saved_errno = errno;
    unsigned char vec[kChunkPages];
    size_t done_pages = 0U;
    bool all_mapped = true;
    while (done_pages < total_pages) {
        const size_t batch = std::min(kChunkPages, total_pages - done_pages);
        const uint64_t batch_addr = first_page + static_cast<uint64_t>(done_pages) * kPageSize;
        if (::mincore(reinterpret_cast<void*>(static_cast<uintptr_t>(batch_addr)),
                      batch * static_cast<size_t>(kPageSize),
                      vec) != 0) {
            all_mapped = false;
            break;
        }
        done_pages += batch;
    }
    errno = saved_errno;
    return all_mapped;
}

bool TrySafeStrLen(const char* s, size_t max_len, size_t& out_len, bool require_nul) noexcept;
bool TrySafeWcsLen16(const char16_t* s, size_t& out_elems) noexcept;

} // namespace

void SCARLETT_MS_ABI HLE_free(void* ptr) noexcept {
    GuestHeapFree(ptr);
}

namespace {

bool TrySafeStrLen(const char* s, size_t max_len, size_t& out_len, bool require_nul) noexcept {
    out_len = 0U;
    if (!s) return false;
    size_t scanned = 0U;
    const char* cur = s;
    while (scanned < max_len) {
        if (!IsMappedGuestRange(cur, 1U)) {
            return false;
        }
        const uint64_t cur_addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cur));
        const size_t page_rem   = static_cast<size_t>(4096ULL - (cur_addr & 4095ULL));
        const size_t chunk      = std::min(page_rem, max_len - scanned);
        const void* nul         = std::memchr(cur, '\0', chunk);
        if (nul != nullptr) {
            out_len = scanned + static_cast<size_t>(static_cast<const char*>(nul) - cur);
            return true;
        }
        cur += chunk;
        scanned += chunk;
    }
    if (!require_nul) {
        out_len = scanned;
        return true;
    }
    return false;
}

bool TrySafeWcsLen16(const char16_t* s, size_t& out_elems) noexcept {
    out_elems = 0U;
    if (!s) return false;
    size_t count = 0U;
    const char16_t* cur = s;
    for (;;) {
        if (!IsMappedGuestRange(cur, sizeof(char16_t))) {
            return false;
        }
        if (*cur == u'\0') {
            out_elems = count;
            return true;
        }
        ++cur;
        ++count;
    }
}

} // namespace

void* SCARLETT_MS_ABI HLE_memcpy(void* dst, const void* src, size_t n) noexcept {
    if (n == 0U || !IsMappedGuestRange(dst, n) || !IsMappedGuestRange(src, n)) {
        return dst;
    }
    return std::memcpy(dst, src, n);
}

void* SCARLETT_MS_ABI HLE_memmove(void* dst, const void* src, size_t n) noexcept {
    if (n == 0U || !IsMappedGuestRange(dst, n) || !IsMappedGuestRange(src, n)) {
        return dst;
    }
    return std::memmove(dst, src, n);
}

void* SCARLETT_MS_ABI HLE_memset(void* dst, int ch, size_t n) noexcept {
    if (n == 0U || !IsMappedGuestRange(dst, n)) {
        return dst;
    }
    return std::memset(dst, ch, n);
}

int SCARLETT_MS_ABI HLE_memcmp(const void* a, const void* b, size_t n) noexcept {
    if (n == 0U || a == b || !IsMappedGuestRange(a, n) || !IsMappedGuestRange(b, n)) {
        return 0;
    }
    return std::memcmp(a, b, n);
}

const void* SCARLETT_MS_ABI HLE_memchr(const void* ptr, int ch, size_t n) noexcept {
    if (n == 0U || !ptr) return nullptr;
    const auto* cur = static_cast<const uint8_t*>(ptr);
    size_t remaining = n;
    while (remaining > 0U) {
        if (!IsMappedGuestRange(cur, 1U)) {
            return nullptr;
        }
        const uint64_t cur_addr = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(cur));
        const size_t page_rem   = static_cast<size_t>(4096ULL - (cur_addr & 4095ULL));
        const size_t step       = std::min(page_rem, remaining);
        const void* hit         = std::memchr(cur, ch, step);
        if (hit != nullptr) return hit;
        cur += step;
        remaining -= step;
    }
    return nullptr;
}

size_t SCARLETT_MS_ABI HLE_strlen(const char* s) noexcept {
    size_t len = 0U;
    return TrySafeStrLen(s, std::numeric_limits<size_t>::max(), len, true) ? len : 0U;
}

int SCARLETT_MS_ABI HLE_strcmp(const char* a, const char* b) noexcept {
    if (a == b) return 0;
    size_t alen = 0U;
    size_t blen = 0U;
    const bool a_ok = TrySafeStrLen(a, std::numeric_limits<size_t>::max(), alen, true);
    const bool b_ok = TrySafeStrLen(b, std::numeric_limits<size_t>::max(), blen, true);
    if (!a_ok || !b_ok) return (a_ok == b_ok) ? 0 : (a_ok ? 1 : -1);
    return std::strcmp(a, b);
}

int SCARLETT_MS_ABI HLE_strncmp(const char* a, const char* b, size_t n) noexcept {
    if (n == 0U || a == b) return 0;
    size_t alen = 0U;
    size_t blen = 0U;
    const bool a_ok = TrySafeStrLen(a, n, alen, false);
    const bool b_ok = TrySafeStrLen(b, n, blen, false);
    if (!a_ok || !b_ok) return (a_ok == b_ok) ? 0 : (a_ok ? 1 : -1);
    return std::strncmp(a, b, n);
}

int SCARLETT_MS_ABI HLE__stricmp(const char* a, const char* b) noexcept {
    if (a == b) return 0;
    size_t alen = 0U;
    size_t blen = 0U;
    const bool a_ok = TrySafeStrLen(a, std::numeric_limits<size_t>::max(), alen, true);
    const bool b_ok = TrySafeStrLen(b, std::numeric_limits<size_t>::max(), blen, true);
    if (!a_ok || !b_ok) return (a_ok == b_ok) ? 0 : (a_ok ? 1 : -1);
    while (*a && *b) {
        const int d = std::tolower(static_cast<unsigned char>(*a)) -
                      std::tolower(static_cast<unsigned char>(*b));
        if (d != 0) return d;
        ++a;
        ++b;
    }
    return std::tolower(static_cast<unsigned char>(*a)) -
           std::tolower(static_cast<unsigned char>(*b));
}

int SCARLETT_MS_ABI HLE__strnicmp(const char* a, const char* b, size_t n) noexcept {
    if (n == 0U || a == b) return 0;
    size_t alen = 0U;
    size_t blen = 0U;
    const bool a_ok = TrySafeStrLen(a, n, alen, false);
    const bool b_ok = TrySafeStrLen(b, n, blen, false);
    if (!a_ok || !b_ok) return (a_ok == b_ok) ? 0 : (a_ok ? 1 : -1);
    while (n-- > 0U) {
        const int d = std::tolower(static_cast<unsigned char>(*a)) -
                      std::tolower(static_cast<unsigned char>(*b));
        if (d != 0 || *a == '\0') return d;
        ++a;
        ++b;
    }
    return 0;
}

char* SCARLETT_MS_ABI HLE_strcpy(char* dst, const char* src) noexcept {
    size_t slen = 0U;
    if (!TrySafeStrLen(src, std::numeric_limits<size_t>::max(), slen, true)) {
        return dst;
    }
    if (!IsMappedGuestRange(dst, slen + 1U)) {
        return dst;
    }
    std::memcpy(dst, src, slen + 1U);
    return dst;
}

int SCARLETT_MS_ABI HLE_strcpy_s(char* dst, size_t dst_sz, const char* src) noexcept {
    if (!dst || dst_sz == 0U || !IsMappedGuestRange(dst, 1U)) {
        return 22;
    }
    size_t slen = 0U;
    if (!TrySafeStrLen(src, std::numeric_limits<size_t>::max(), slen, true)) {
        dst[0] = '\0';
        return 22;
    }
    if (slen + 1U > dst_sz) {
        dst[0] = '\0';
        return 34; // ERANGE
    }
    if (!IsMappedGuestRange(dst, slen + 1U)) {
        dst[0] = '\0';
        return 22;
    }
    std::memcpy(dst, src, slen + 1U);
    return 0;
}

char* SCARLETT_MS_ABI HLE_strncpy(char* dst, const char* src, size_t n) noexcept {
    if (n == 0U) return dst;
    size_t slen = 0U;
    if (!TrySafeStrLen(src, n, slen, false) || !IsMappedGuestRange(dst, n)) {
        return dst;
    }
    return std::strncpy(dst, src, n);
}

int SCARLETT_MS_ABI HLE_strncpy_s(char* dst, size_t dst_sz, const char* src, size_t count) noexcept {
    if (!dst || dst_sz == 0U || !IsMappedGuestRange(dst, 1U) || (!src && count > 0U)) {
        return 22;
    }
    if (!src || count == 0U) {
        dst[0] = '\0';
        return 0;
    }
    const size_t scan_lim = (count == kTruncate) ? dst_sz : std::min(count, dst_sz);
    size_t slen = 0U;
    if (!TrySafeStrLen(src, scan_lim, slen, false)) {
        dst[0] = '\0';
        return 22;
    }
    size_t copy_len = (count == kTruncate) ? std::min(slen, dst_sz - 1U) : std::min(slen, count);
    if (copy_len + 1U > dst_sz) {
        dst[0] = '\0';
        return 34;
    }
    if (!IsMappedGuestRange(dst, copy_len + 1U)) {
        dst[0] = '\0';
        return 22;
    }
    std::memcpy(dst, src, copy_len);
    dst[copy_len] = '\0';
    return 0;
}

char* SCARLETT_MS_ABI HLE_strcat(char* dst, const char* src) noexcept {
    size_t dlen = 0U;
    size_t slen = 0U;
    if (!TrySafeStrLen(dst, std::numeric_limits<size_t>::max(), dlen, true) ||
        !TrySafeStrLen(src, std::numeric_limits<size_t>::max(), slen, true)) {
        return dst;
    }
    if (slen + 1U > std::numeric_limits<size_t>::max() - dlen ||
        !IsMappedGuestRange(dst, dlen + slen + 1U)) {
        return dst;
    }
    std::memcpy(dst + dlen, src, slen + 1U);
    return dst;
}

int SCARLETT_MS_ABI HLE_strcat_s(char* dst, size_t dst_sz, const char* src) noexcept {
    if (!dst || dst_sz == 0U || !IsMappedGuestRange(dst, 1U)) {
        return 22;
    }
    size_t dlen = 0U;
    size_t slen = 0U;
    if (!TrySafeStrLen(dst, dst_sz, dlen, true) ||
        !TrySafeStrLen(src, std::numeric_limits<size_t>::max(), slen, true)) {
        dst[0] = '\0';
        return 22;
    }
    if (dlen + slen + 1U > dst_sz) {
        dst[0] = '\0';
        return 34;
    }
    if (!IsMappedGuestRange(dst, dlen + slen + 1U)) {
        dst[0] = '\0';
        return 22;
    }
    std::memcpy(dst + dlen, src, slen + 1U);
    return 0;
}

const char* SCARLETT_MS_ABI HLE_strchr(const char* s, int ch) noexcept {
    size_t slen = 0U;
    if (!TrySafeStrLen(s, std::numeric_limits<size_t>::max(), slen, true)) {
        return nullptr;
    }
    return static_cast<const char*>(std::memchr(s, ch, slen + 1U));
}

const char* SCARLETT_MS_ABI HLE_strrchr(const char* s, int ch) noexcept {
    size_t slen = 0U;
    if (!TrySafeStrLen(s, std::numeric_limits<size_t>::max(), slen, true)) {
        return nullptr;
    }
    return std::strrchr(s, ch);
}

const char* SCARLETT_MS_ABI HLE_strstr(const char* haystack, const char* needle) noexcept {
    size_t hlen = 0U;
    size_t nlen = 0U;
    if (!TrySafeStrLen(haystack, std::numeric_limits<size_t>::max(), hlen, true) ||
        !TrySafeStrLen(needle, std::numeric_limits<size_t>::max(), nlen, true)) {
        return nullptr;
    }
    return std::strstr(haystack, needle);
}

size_t SCARLETT_MS_ABI HLE_wcslen(const char16_t* s) noexcept {
    size_t len = 0U;
    return TrySafeWcsLen16(s, len) ? len : 0U;
}

int SCARLETT_MS_ABI HLE_wcscmp(const char16_t* a, const char16_t* b) noexcept {
    if (a == b) return 0;
    size_t alen = 0U;
    size_t blen = 0U;
    const bool a_ok = TrySafeWcsLen16(a, alen);
    const bool b_ok = TrySafeWcsLen16(b, blen);
    if (!a_ok || !b_ok) return (a_ok == b_ok) ? 0 : (a_ok ? 1 : -1);
    return scarlett::utf::Cmp16(a, b);
}

char16_t* SCARLETT_MS_ABI HLE_wcsncpy(char16_t* dst, const char16_t* src, size_t n) noexcept {
    if (n == 0U || !IsMappedGuestRange(dst, n * sizeof(char16_t))) return dst;
    size_t i = 0U;
    for (; i < n; ++i) {
        if (!IsMappedGuestRange(src + i, sizeof(char16_t))) return dst;
        const char16_t ch = src[i];
        dst[i] = ch;
        if (ch == u'\0') {
            ++i;
            break;
        }
    }
    for (; i < n; ++i) dst[i] = u'\0';
    return dst;
}

int SCARLETT_MS_ABI HLE_wcscat_s(char16_t* dst, size_t dst_elems, const char16_t* src) noexcept {
    if (!dst || dst_elems == 0U || !IsMappedGuestRange(dst, sizeof(char16_t))) {
        return 22;
    }
    size_t dlen = 0U;
    size_t slen = 0U;
    if (!TrySafeWcsLen16(dst, dlen) || !TrySafeWcsLen16(src, slen)) {
        dst[0] = u'\0';
        return 22;
    }
    if (dlen + slen + 1U > dst_elems) {
        dst[0] = u'\0';
        return 34;
    }
    if (!IsMappedGuestRange(dst, (dlen + slen + 1U) * sizeof(char16_t))) {
        dst[0] = u'\0';
        return 22;
    }
    std::memcpy(dst + dlen, src, (slen + 1U) * sizeof(char16_t));
    return 0;
}

const char16_t* SCARLETT_MS_ABI HLE_wcsrchr(const char16_t* s, char16_t ch) noexcept {
    if (!s) return nullptr;
    const char16_t* found = nullptr;
    for (size_t i = 0U; ; ++i) {
        if (s[i] == ch) found = s + i;
        if (s[i] == u'\0') break;
    }
    return found;
}

void SCARLETT_MS_ABI HLE_qsort(void* base, size_t num, size_t size, GuestQsortCmp compar) {
    if (!base || num <= 1U || size == 0U || !compar) return;
    auto* bytes = static_cast<uint8_t*>(base);
    std::vector<uint8_t> tmp(size);
    // Clean in-place insertion/shell sort with ms_abi comparator callback
    for (size_t gap = num / 2U; gap > 0U; gap /= 2U) {
        for (size_t i = gap; i < num; ++i) {
            std::memcpy(tmp.data(), bytes + i * size, size);
            size_t j = i;
            while (j >= gap && compar(bytes + (j - gap) * size, tmp.data()) > 0) {
                std::memcpy(bytes + j * size, bytes + (j - gap) * size, size);
                j -= gap;
            }
            std::memcpy(bytes + j * size, tmp.data(), size);
        }
    }
}

void* SCARLETT_MS_ABI HLE_bsearch(const void* key, const void* base, size_t num, size_t size, GuestQsortCmp compar) {
    if (!key || !base || num == 0U || size == 0U || !compar) return nullptr;
    const auto* bytes = static_cast<const uint8_t*>(base);
    size_t lo = 0U, hi = num;
    while (lo < hi) {
        const size_t mid = lo + (hi - lo) / 2U;
        const void* elem = bytes + mid * size;
        const int cmp = compar(key, elem);
        if (cmp == 0) return const_cast<void*>(elem);
        if (cmp < 0) hi = mid;
        else lo = mid + 1U;
    }
    return nullptr;
}

int SCARLETT_MS_ABI HLE_rand() noexcept {
    uint32_t cur = g_rand_seed.load(std::memory_order_relaxed);
    uint32_t next;
    do {
        next = cur * 214013U + 2531011U;
    } while (!g_rand_seed.compare_exchange_weak(cur, next, std::memory_order_relaxed));
    return static_cast<int>((next >> 16) & 0x7FFFU);
}

void SCARLETT_MS_ABI HLE_srand(unsigned int seed) noexcept {
    g_rand_seed.store(seed, std::memory_order_relaxed);
}

// --- Formatted I/O ---

int SCARLETT_MS_ABI HLE___stdio_common_vsprintf(
    uint64_t /*options*/, char* buffer, size_t bufferCount, const char* format, void*, const uint64_t* arglist) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vsprintf");
    return FormatMsVaList<char>(buffer, bufferCount, kTruncate, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vsprintf_s(
    uint64_t /*options*/, char* buffer, size_t bufferCount, const char* format, void*, const uint64_t* arglist) noexcept {
    return FormatMsVaList<char>(buffer, bufferCount, kTruncate, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vsnwprintf_s(
    uint64_t /*options*/, char16_t* buffer, size_t bufferCount, size_t maxCount, const char16_t* format, void*, const uint64_t* arglist) noexcept {
    return FormatMsVaList<char16_t>(buffer, bufferCount, maxCount, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vswprintf(
    uint64_t /*options*/, char16_t* buffer, size_t bufferCount, const char16_t* format, void*, const uint64_t* arglist) noexcept {
    return FormatMsVaList<char16_t>(buffer, bufferCount, kTruncate, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vswprintf_s(
    uint64_t /*options*/, char16_t* buffer, size_t bufferCount, const char16_t* format, void*, const uint64_t* arglist) noexcept {
    return FormatMsVaList<char16_t>(buffer, bufferCount, kTruncate, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vfprintf(
    uint64_t /*options*/, std::FILE* stream, const char* format, void*, const uint64_t* arglist) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-stdio-l1-1-0.dll", "__stdio_common_vfprintf");
    char out_buf[2048]{};
    const int n = FormatMsVaList<char>(out_buf, sizeof(out_buf), kTruncate, format, arglist);
    if (n > 0) {
        std::FILE* target = (stream == stderr) ? stderr : ((stream && stream != stdin && stream != stdout) ? stream : stdout);
        std::fwrite(out_buf, 1U, static_cast<size_t>(std::min<int>(n, static_cast<int>(sizeof(out_buf) - 1U))), target);
        std::fflush(target);
    }
    return n;
}

// --- Core Win32 Startup, Sync & xmem.dll ---

HANDLE SCARLETT_MS_ABI HLE_GetCurrentProcess() noexcept {
    return ::GetCurrentProcess();
}

DWORD SCARLETT_MS_ABI HLE_GetCurrentProcessId() noexcept {
    return static_cast<DWORD>(::getpid());
}

DWORD SCARLETT_MS_ABI HLE_GetCurrentThreadId() noexcept {
    return ::GetCurrentThreadId();
}

void SCARLETT_MS_ABI HLE_GetStartupInfoW(GuestStartupInfoW* lpStartupInfo) noexcept {
    if (!lpStartupInfo) return;
    std::memset(lpStartupInfo, 0, sizeof(GuestStartupInfoW));
    lpStartupInfo->cb = sizeof(GuestStartupInfoW);
}

LPCSTR SCARLETT_MS_ABI HLE_GetCommandLineA() noexcept {
    return EnsureCrtPage()->arg0;
}

DWORD SCARLETT_MS_ABI HLE_GetModuleFileNameA(HMODULE /*hModule*/, LPSTR lpFilename, DWORD nSize) noexcept {
    if (!lpFilename || nSize == 0U) return 0U;
    static constexpr const char kPath[] = "G:\\scarlett_title.exe";
    const size_t copy_len = std::min<size_t>(sizeof(kPath) - 1U, nSize - 1U);
    std::memcpy(lpFilename, kPath, copy_len);
    lpFilename[copy_len] = '\0';
    return static_cast<DWORD>(copy_len);
}

DWORD SCARLETT_MS_ABI HLE_GetModuleFileNameW(HMODULE /*hModule*/, LPWSTR lpFilename, DWORD nSize) noexcept {
    if (!lpFilename || nSize == 0U) return 0U;
    static constexpr const char16_t kPath[] = u"G:\\scarlett_title.exe";
    const size_t chars = std::size(kPath) - 1U;
    const size_t copy_len = std::min<size_t>(chars, nSize - 1U);
    std::memcpy(lpFilename, kPath, copy_len * sizeof(char16_t));
    lpFilename[copy_len] = u'\0';
    return static_cast<DWORD>(copy_len);
}

template <typename CharT>
const CharT* FindDllBaseName(const CharT* path, CharT sep1, CharT sep2) noexcept {
    const CharT* base = path;
    for (const CharT* p = path; *p != CharT{0}; ++p) {
        if (*p == sep1 || *p == sep2) {
            base = p + 1;
        }
    }
    return (*base != CharT{0}) ? base : path;
}

HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExA(LPCSTR lpLibFileName, HANDLE /*hFile*/, DWORD dwFlags) {
    scarlett::cpu::RecordRecentHleCall("kernel32.dll", "LoadLibraryExA");
    if (!lpLibFileName || lpLibFileName[0] == '\0') {
        std::fprintf(stdout, "[HLE_LOADER] LoadLibraryExA(\"\", flags=0x%X) -> nullptr\n", dwFlags);
        tl_win32_last_error = 87U;
        return nullptr;
    }
    const char* base = FindDllBaseName(lpLibFileName, '\\', '/');
    HMODULE mod = scarlett::cpu::HleMsAbi_LoadLibraryA(base);
    if (!mod && base != lpLibFileName) {
        mod = scarlett::cpu::HleMsAbi_LoadLibraryA(lpLibFileName);
    }
    std::fprintf(stdout, "[HLE_LOADER] LoadLibraryExA(\"%s\", flags=0x%X) -> %p\n", lpLibFileName, dwFlags, mod);
    tl_win32_last_error = mod ? 0U : 126U; // ERROR_MOD_NOT_FOUND
    return mod;
}

HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE /*hFile*/, DWORD dwFlags) {
    scarlett::cpu::RecordRecentHleCall("kernel32.dll", "LoadLibraryExW");
    if (!lpLibFileName || lpLibFileName[0] == u'\0') {
        std::fprintf(stdout, "[HLE_LOADER] LoadLibraryExW(\"\", flags=0x%X) -> nullptr\n", dwFlags);
        tl_win32_last_error = 87U;
        return nullptr;
    }
    const std::string raw_utf8 = utf::ToUtf8(lpLibFileName);
    const char16_t* base = FindDllBaseName(lpLibFileName, u'\\', u'/');
    HMODULE mod = scarlett::cpu::HleMsAbi_LoadLibraryW(base);
    if (!mod && base != lpLibFileName) {
        mod = scarlett::cpu::HleMsAbi_LoadLibraryW(lpLibFileName);
    }
    std::fprintf(stdout, "[HLE_LOADER] LoadLibraryExW(\"%s\", flags=0x%X) -> %p\n",
                 raw_utf8.c_str(), dwFlags, mod);
    tl_win32_last_error = mod ? 0U : 126U; // ERROR_MOD_NOT_FOUND
    return mod;
}

void SCARLETT_MS_ABI HLE_GetSystemTimeAsFileTime(FILETIME* lpSystemTimeAsFileTime) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-core-sysinfo-l1-1-0.dll", "GetSystemTimeAsFileTime");
    if (!lpSystemTimeAsFileTime) return;
    const uint64_t ft = CurrentFileTime100Ns();
    lpSystemTimeAsFileTime->dwLowDateTime  = static_cast<DWORD>(ft & 0xFFFFFFFFULL);
    lpSystemTimeAsFileTime->dwHighDateTime = static_cast<DWORD>(ft >> 32);
}

void SCARLETT_MS_ABI HLE_GetSystemTimePreciseAsFileTime(FILETIME* lpSystemTimeAsFileTime) noexcept {
    HLE_GetSystemTimeAsFileTime(lpSystemTimeAsFileTime);
}

ULONGLONG SCARLETT_MS_ABI HLE_GetTickCount64() noexcept {
    return ::GetTickCount64();
}

BOOL SCARLETT_MS_ABI HLE_GlobalMemoryStatusEx(GuestMemoryStatusEx* lpBuffer) noexcept {
    if (!lpBuffer || lpBuffer->dwLength < sizeof(GuestMemoryStatusEx)) {
        tl_win32_last_error = 87U; // ERROR_INVALID_PARAMETER
        return FALSE;
    }
    lpBuffer->dwMemoryLoad            = 25U;
    lpBuffer->ullTotalPhys            = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullAvailPhys            = 12ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullTotalPageFile        = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullAvailPageFile        = 12ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullTotalVirtual         = 64ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullAvailVirtual         = 60ULL * 1024ULL * 1024ULL * 1024ULL;
    lpBuffer->ullAvailExtendedVirtual = 0ULL;
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_GetLogicalProcessorInformation(
    GuestSystemLogicalProcessorInfo* Buffer,
    DWORD* ReturnedLength) noexcept {
    if (!ReturnedLength) return FALSE;
    constexpr DWORD kNeeded = sizeof(GuestSystemLogicalProcessorInfo) * 8U;
    if (!Buffer || *ReturnedLength < kNeeded) {
        *ReturnedLength = kNeeded;
        tl_win32_last_error = 122U; // ERROR_INSUFFICIENT_BUFFER
        return FALSE;
    }
    std::memset(Buffer, 0, kNeeded);
    for (uint32_t i = 0; i < 8U; ++i) {
        Buffer[i].ProcessorMask = (1ULL << i);
        Buffer[i].Relationship  = 0U; // RelationProcessorCore
    }
    *ReturnedLength = kNeeded;
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_IsProcessorFeaturePresent(DWORD ProcessorFeature) noexcept {
    switch (ProcessorFeature) {
        case 6U:  // PF_XMMI_INSTRUCTIONS_AVAILABLE (SSE)
        case 10U: // PF_XMMI64_INSTRUCTIONS_AVAILABLE (SSE2)
        case 13U: // PF_SSE3_INSTRUCTIONS_AVAILABLE
        case 14U: // PF_COMPARE_EXCHANGE128
        case 17U: // PF_XSAVE_ENABLED
        case 23U: // PF_FASTFAIL_AVAILABLE
        case 28U: // PF_SECOND_LEVEL_ADDRESS_TRANSLATION
        case 39U: // PF_AVX_INSTRUCTIONS_AVAILABLE
        case 40U: // PF_AVX2_INSTRUCTIONS_AVAILABLE
            return TRUE;
        default:
            return FALSE;
    }
}

DWORD SCARLETT_MS_ABI HLE_GetLastError() noexcept {
    return tl_win32_last_error;
}

void SCARLETT_MS_ABI HLE_SetLastError(DWORD dwErrCode) noexcept {
    tl_win32_last_error = dwErrCode;
}

void SCARLETT_MS_ABI HLE_InitializeSListHead(GuestSListHeader* ListHead) noexcept {
    if (ListHead) std::memset(ListHead, 0, sizeof(GuestSListHeader));
}

void SCARLETT_MS_ABI HLE_AcquireSRWLockExclusive(SRWLOCK* SRWLock) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-core-synch-l1-1-0.dll", "AcquireSRWLockExclusive");
    if (!SRWLock) return;
    std::unique_lock lock(g_srw_mtx);
    g_srw_cv.wait(lock, [&] { return SRWLock->Ptr == nullptr; });
    SRWLock->Ptr = reinterpret_cast<void*>(static_cast<uintptr_t>(1ULL));
}

void SCARLETT_MS_ABI HLE_ReleaseSRWLockExclusive(SRWLOCK* SRWLock) noexcept {
    if (!SRWLock) return;
    {
        std::scoped_lock lock(g_srw_mtx);
        SRWLock->Ptr = nullptr;
    }
    g_srw_cv.notify_all();
}

int SCARLETT_MS_ABI HLE_MultiByteToWideChar(
    UINT CodePage, DWORD dwFlags, LPCSTR lpMultiByteStr, int cbMultiByte,
    LPWSTR lpWideCharStr, int cchWideChar) noexcept {
    return ::MultiByteToWideChar(CodePage, dwFlags, lpMultiByteStr, cbMultiByte, lpWideCharStr, cchWideChar);
}

int SCARLETT_MS_ABI HLE_WideCharToMultiByte(
    UINT /*CodePage*/, DWORD /*dwFlags*/, LPCWSTR lpWideCharStr, int cchWideChar,
    LPSTR lpMultiByteStr, int cbMultiByte, LPCSTR, BOOL*) noexcept {
    if (!lpWideCharStr) return 0;
    const size_t src_len = (cchWideChar < 0)
        ? (scarlett::utf::Len16(lpWideCharStr) + 1U)
        : static_cast<size_t>(cchWideChar);
    if (cbMultiByte == 0 || !lpMultiByteStr) {
        return static_cast<int>(src_len);
    }
    const size_t copy_len = std::min<size_t>(src_len, static_cast<size_t>(cbMultiByte));
    for (size_t i = 0U; i < copy_len; ++i) {
        const uint16_t u = static_cast<uint16_t>(lpWideCharStr[i]);
        lpMultiByteStr[i] = (u < 0x80U) ? static_cast<char>(u) : '?';
    }
    return static_cast<int>(copy_len);
}

void SCARLETT_MS_ABI HLE_Sleep(DWORD dwMilliseconds) noexcept {
    ::Sleep(dwMilliseconds);
}

namespace {

constexpr uint64_t kGuestLazyVmBaseVa   = 0x020400000000ULL;
constexpr uint64_t kGuestLazyVmLimitVa  = 0x020F80000000ULL;
constexpr uint64_t kArenaRangeStartVa   = 0x020000000000ULL;
constexpr uint64_t kArenaRangeEndVa     = 0x021000000000ULL;
constexpr uint64_t kDefaultCommitCapMb  = 65536ULL; // 64 GB demand-paged virtual commit cap
constexpr size_t   kLargeAllocLogThresh = 16ULL * 1024ULL * 1024ULL;

struct LazyVmAllocRecord {
    size_t size_bytes = 0U;
    size_t committed_bytes = 0U;
    bool   in_arena = false;
};

std::mutex                                          g_lazy_vm_mtx;
uint64_t                                            g_lazy_vm_cursor = kGuestLazyVmBaseVa;
std::unordered_map<uint64_t, LazyVmAllocRecord>     g_lazy_vm_records;
std::atomic<uint64_t>                               g_host_committed_bytes{0ULL};

int Win32ProtectToPosix(DWORD flProtect) noexcept {
    switch (flProtect & 0xFFU) {
        case PAGE_NOACCESS:          return PROT_NONE;
        case PAGE_READONLY:          return PROT_READ;
        case PAGE_EXECUTE:           return PROT_EXEC;
        case PAGE_EXECUTE_READ:      return PROT_READ | PROT_EXEC;
        case PAGE_EXECUTE_READWRITE: return PROT_READ | PROT_WRITE | PROT_EXEC;
        case PAGE_READWRITE:
        default:                     return PROT_READ | PROT_WRITE;
    }
}

void LogLargeVmAlloc(const void* addr, size_t size_bytes, DWORD type, DWORD prot) noexcept {
    if (size_bytes >= kLargeAllocLogThresh) {
        std::fprintf(stdout,
                     "[VMEM] Alloc(addr=%p, size=%.2f MB, type=0x%X, protect=0x%X)\n",
                     addr,
                     static_cast<double>(size_bytes) / (1024.0 * 1024.0),
                     type, prot);
    }
}

} // namespace

uint64_t GetMaxCommitBudgetBytes() noexcept {
    const char* env = std::getenv("SCARLETT_MAX_COMMIT_MB");
    if (env && env[0] != '\0') {
        char* endp = nullptr;
        const unsigned long long mb = std::strtoull(env, &endp, 10);
        if (endp != env && mb > 0ULL) {
            return static_cast<uint64_t>(mb) * 1024ULL * 1024ULL;
        }
    }
    return kDefaultCommitCapMb * 1024ULL * 1024ULL;
}

uint64_t QueryHostCommittedBytes() noexcept {
    return g_host_committed_bytes.load(std::memory_order_acquire);
}

bool TryReserveCommitBudget(size_t bytes) noexcept {
    if (bytes == 0U) return true;
    const uint64_t cap = GetMaxCommitBudgetBytes();
    uint64_t cur = g_host_committed_bytes.load(std::memory_order_acquire);
    for (;;) {
        if (cur + static_cast<uint64_t>(bytes) > cap) {
            return false;
        }
        if (g_host_committed_bytes.compare_exchange_weak(
                cur, cur + static_cast<uint64_t>(bytes), std::memory_order_acq_rel)) {
            return true;
        }
    }
}

void ReleaseCommitBudget(size_t bytes) noexcept {
    if (bytes == 0U) return;
    uint64_t cur = g_host_committed_bytes.load(std::memory_order_acquire);
    for (;;) {
        const uint64_t sub = std::min<uint64_t>(cur, static_cast<uint64_t>(bytes));
        if (g_host_committed_bytes.compare_exchange_weak(
                cur, cur - sub, std::memory_order_acq_rel)) {
            return;
        }
    }
}

void* GuestVirtualAllocLazy(
    void* lpAddress,
    SIZE_T dwSize,
    DWORD flAllocationType,
    DWORD flProtect) noexcept {
    if (dwSize == 0U) {
        tl_win32_last_error = 87U;
        return nullptr;
    }

    const bool reserve_only = (flAllocationType & MEM_RESERVE) != 0U && (flAllocationType & MEM_COMMIT) == 0U;
    const bool wants_commit = (flAllocationType & MEM_COMMIT) != 0U || flAllocationType == 0U;
    const int target_prot   = reserve_only ? PROT_NONE : Win32ProtectToPosix(flProtect);

    uintptr_t req_start = reinterpret_cast<uintptr_t>(lpAddress) & ~uintptr_t(0xFFFULL);
    size_t aligned_sz   = (static_cast<size_t>(dwSize) + 0xFFFULL) & ~size_t(0xFFFULL);
    if (lpAddress != nullptr) {
        const uintptr_t req_end = (reinterpret_cast<uintptr_t>(lpAddress) + static_cast<size_t>(dwSize) + 0xFFFULL) & ~uintptr_t(0xFFFULL);
        aligned_sz = static_cast<size_t>(req_end - req_start);
    }

    if (wants_commit && !TryReserveCommitBudget(aligned_sz)) {
        std::fprintf(stderr,
                     "[VMEM] Commit rejected: request %.2f MB exceeds SCARLETT_MAX_COMMIT_MB (%.2f MB used / %.2f MB cap).\n",
                     static_cast<double>(aligned_sz) / (1024.0 * 1024.0),
                     static_cast<double>(QueryHostCommittedBytes()) / (1024.0 * 1024.0),
                     static_cast<double>(GetMaxCommitBudgetBytes()) / (1024.0 * 1024.0));
        tl_win32_last_error = 8U; // ERROR_NOT_ENOUGH_MEMORY
        return nullptr;
    }

    void* result_ptr = nullptr;
    bool mapped_in_arena = false;

    if (lpAddress == nullptr) {
        const bool has_arena = (GetGlobalUnifiedMemoryManager() != nullptr &&
                                GetGlobalUnifiedMemoryManager()->GetArenaBase() != nullptr);
        if (has_arena) {
            const size_t gran_sz = (aligned_sz + 0xFFFFULL) & ~size_t(0xFFFFULL);
            uint64_t candidate_va = 0ULL;
            {
                std::scoped_lock lock(g_lazy_vm_mtx);
                const uint64_t aligned_cur = (g_lazy_vm_cursor + 0xFFFFULL) & ~0xFFFFULL;
                if (aligned_cur + gran_sz <= kGuestLazyVmLimitVa) {
                    candidate_va = aligned_cur;
                    g_lazy_vm_cursor = aligned_cur + gran_sz;
                }
            }
            if (candidate_va != 0ULL) {
                void* p = ::mmap(
                    reinterpret_cast<void*>(candidate_va),
                    aligned_sz,
                    target_prot,
                    MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                    -1, 0);
                if (p != MAP_FAILED) {
                    result_ptr      = p;
                    mapped_in_arena = true;
                }
            }
        }
        if (!result_ptr) {
            void* p = ::mmap(nullptr, aligned_sz, target_prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED) {
                if (wants_commit) ReleaseCommitBudget(aligned_sz);
                tl_win32_last_error = 8U;
                return nullptr;
            }
            result_ptr = p;
        }
    } else {
        void* fixed_ptr = reinterpret_cast<void*>(req_start);
        mapped_in_arena = (req_start >= kArenaRangeStartVa && req_start < kArenaRangeEndVa);
        if ((flAllocationType & MEM_COMMIT) != 0U && (flAllocationType & MEM_RESERVE) == 0U) {
            if (::mprotect(fixed_ptr, aligned_sz, target_prot) == 0) {
                result_ptr = fixed_ptr;
            }
        }
        if (!result_ptr) {
            void* p = ::mmap(fixed_ptr, aligned_sz, target_prot, MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
            if (p == MAP_FAILED) {
                if (wants_commit) ReleaseCommitBudget(aligned_sz);
                tl_win32_last_error = 8U;
                return nullptr;
            }
            result_ptr = p;
        }
    }

    {
        std::scoped_lock lock(g_lazy_vm_mtx);
        auto& rec = g_lazy_vm_records[reinterpret_cast<uint64_t>(result_ptr)];
        rec.size_bytes = std::max(rec.size_bytes, aligned_sz);
        if (wants_commit) {
            rec.committed_bytes += aligned_sz;
        }
        rec.in_arena = rec.in_arena || mapped_in_arena;
    }

    LogLargeVmAlloc(result_ptr, aligned_sz, flAllocationType, flProtect);
    tl_win32_last_error = 0U;
    return result_ptr;
}

BOOL GuestVirtualFreeLazy(void* lpAddress, SIZE_T dwSize, DWORD dwFreeType) noexcept {
    if (!lpAddress) return FALSE;
    const uint64_t addr = reinterpret_cast<uint64_t>(lpAddress) & ~0xFFFULL;
    size_t release_sz = (dwSize + 0xFFFULL) & ~size_t(0xFFFULL);
    size_t commit_to_return = 0U;
    bool in_arena = (addr >= kArenaRangeStartVa && addr < kArenaRangeEndVa);

    {
        std::scoped_lock lock(g_lazy_vm_mtx);
        auto it = g_lazy_vm_records.find(addr);
        if (it != g_lazy_vm_records.end()) {
            in_arena = it->second.in_arena;
            if ((dwFreeType & MEM_RELEASE) != 0U || dwSize == 0U) {
                release_sz = it->second.size_bytes;
                commit_to_return = it->second.committed_bytes;
                g_lazy_vm_records.erase(it);
                // Also release any sub-commit records nested inside [addr, addr + release_sz)
                const uint64_t range_end = addr + release_sz;
                for (auto sub = g_lazy_vm_records.begin(); sub != g_lazy_vm_records.end(); ) {
                    if (sub->first >= addr && sub->first < range_end) {
                        commit_to_return += sub->second.committed_bytes;
                        sub = g_lazy_vm_records.erase(sub);
                    } else {
                        ++sub;
                    }
                }
            } else {
                const size_t dec = std::min(release_sz, it->second.committed_bytes);
                it->second.committed_bytes -= dec;
                commit_to_return = dec;
            }
        }
    }

    ReleaseCommitBudget(commit_to_return);
    if (release_sz > 0U) {
        if (in_arena) {
            ::mmap(reinterpret_cast<void*>(addr), release_sz, PROT_NONE,
                   MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        } else if ((dwFreeType & MEM_DECOMMIT) != 0U && (dwFreeType & MEM_RELEASE) == 0U) {
            ::mmap(reinterpret_cast<void*>(addr), release_sz, PROT_NONE,
                   MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        } else {
            ::munmap(reinterpret_cast<void*>(addr), release_sz);
        }
    }
    return TRUE;
}

void* SCARLETT_MS_ABI HLE_XMemAlloc(SIZE_T dwSize, UINT64 /*dwAllocAttributes*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemAlloc");
    if (dwSize >= 4ULL * 1024ULL * 1024ULL) {
        return GuestVirtualAllocLazy(nullptr, dwSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    }
    void* p = GuestHeapAlloc(dwSize);
    if (p && dwSize > 0U) std::memset(p, 0, dwSize);
    return p;
}

void SCARLETT_MS_ABI HLE_XMemFree(void* pAddress, UINT64 /*dwAllocAttributes*/) noexcept {
    if (!pAddress) return;
    bool tracked_lazy = false;
    {
        std::scoped_lock lock(g_lazy_vm_mtx);
        tracked_lazy = g_lazy_vm_records.contains(reinterpret_cast<uint64_t>(pAddress));
    }
    if (tracked_lazy) {
        (void)GuestVirtualFreeLazy(pAddress, 0U, MEM_RELEASE);
        return;
    }
    GuestHeapFree(pAddress);
}

void* SCARLETT_MS_ABI HLE_XMemVirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemVirtualAlloc");
    return GuestVirtualAllocLazy(lpAddress, dwSize, flAllocationType, flProtect);
}

namespace {

constexpr uint64_t kPhysPagePoolBaseVa = 0x0200A0000000ULL;
constexpr uint64_t kPhysPagePoolEndVa  = 0x0200F0000000ULL;

struct PhysFdGroup {
    int                   fd = -1;
    size_t                total_bytes = 0;
    std::atomic<uint32_t> active_pages{0};
};

struct PhysPageRecord {
    std::shared_ptr<PhysFdGroup> group;
    uint64_t                     offset     = 0;
    size_t                       page_bytes = 0;
    uint64_t                     pool_va    = 0;
};

std::mutex                                     g_phys_mtx;
uint64_t                                       g_phys_pool_cursor = kPhysPagePoolBaseVa;
std::unordered_map<uint64_t, PhysPageRecord>   g_phys_pages;
std::atomic<uint64_t>                          g_phys_committed_bytes{0ULL};

std::mutex                                     g_msvcp_mtx;
std::unordered_map<void*, std::shared_ptr<std::recursive_mutex>> g_msvcp_mutexes;

void FillSystemTimeFromTm(const struct tm& tm_val, uint16_t ms, GuestSystemTime* out) noexcept {
    out->wYear         = static_cast<WORD>(tm_val.tm_year + 1900);
    out->wMonth        = static_cast<WORD>(tm_val.tm_mon + 1);
    out->wDayOfWeek    = static_cast<WORD>(tm_val.tm_wday);
    out->wDay          = static_cast<WORD>(tm_val.tm_mday);
    out->wHour         = static_cast<WORD>(tm_val.tm_hour);
    out->wMinute       = static_cast<WORD>(tm_val.tm_min);
    out->wSecond       = static_cast<WORD>(tm_val.tm_sec);
    out->wMilliseconds = ms;
}

GuestTm HostTmToGuest(const struct tm& src) noexcept {
    GuestTm dst{};
    dst.tm_sec   = src.tm_sec;
    dst.tm_min   = src.tm_min;
    dst.tm_hour  = src.tm_hour;
    dst.tm_mday  = src.tm_mday;
    dst.tm_mon   = src.tm_mon;
    dst.tm_year  = src.tm_year;
    dst.tm_wday  = src.tm_wday;
    dst.tm_yday  = src.tm_yday;
    dst.tm_isdst = src.tm_isdst;
    return dst;
}

struct tm GuestTmToHost(const GuestTm& src) noexcept {
    struct tm dst{};
    dst.tm_sec   = src.tm_sec;
    dst.tm_min   = src.tm_min;
    dst.tm_hour  = src.tm_hour;
    dst.tm_mday  = src.tm_mday;
    dst.tm_mon   = src.tm_mon;
    dst.tm_year  = src.tm_year;
    dst.tm_wday  = src.tm_wday;
    dst.tm_yday  = src.tm_yday;
    dst.tm_isdst = src.tm_isdst;
    return dst;
}

std::shared_ptr<std::recursive_mutex> GetOrCreateMsvcpMutex(void* key, bool create_if_missing) {
    if (!key) return nullptr;
    std::scoped_lock lock(g_msvcp_mtx);
    auto it = g_msvcp_mutexes.find(key);
    if (it != g_msvcp_mutexes.end()) return it->second;
    if (!create_if_missing) return nullptr;
    auto m = std::make_shared<std::recursive_mutex>();
    g_msvcp_mutexes.emplace(key, m);
    return m;
}

} // namespace

// --- Gen9 xmem.dll Physical Page Management ---

namespace {

HRESULT AllocatePhysicalPagesImpl(
    SIZE_T actual_page_sz, SIZE_T count, ULONG_PTR* pPageArray) noexcept {
    if (count == 0U || !pPageArray || (actual_page_sz & 0xFFFULL) != 0ULL) {
        return E_INVALIDARG;
    }
    if (count > (std::numeric_limits<size_t>::max() / sizeof(ULONG_PTR)) ||
        !IsMappedGuestRange(pPageArray, count * sizeof(ULONG_PTR))) {
        return E_INVALIDARG;
    }
    if (count > (std::numeric_limits<size_t>::max() / actual_page_sz)) {
        return E_INVALIDARG;
    }

    const uint64_t align = (actual_page_sz >= 0x200000U) ? 0x200000ULL : 0x10000ULL;
    const size_t total_bytes = actual_page_sz * count;

    if (!TryReserveCommitBudget(total_bytes)) {
        return E_OUTOFMEMORY;
    }

    const int fd = static_cast<int>(syscall(SYS_memfd_create, "scarlett_xmem_phys", MFD_CLOEXEC));
    if (fd < 0) {
        ReleaseCommitBudget(total_bytes);
        return E_OUTOFMEMORY;
    }
    if (::ftruncate(fd, static_cast<off_t>(total_bytes)) != 0) {
        ::close(fd);
        ReleaseCommitBudget(total_bytes);
        return E_OUTOFMEMORY;
    }

    auto grp = std::make_shared<PhysFdGroup>();
    grp->fd          = fd;
    grp->total_bytes = total_bytes;
    grp->active_pages.store(static_cast<uint32_t>(count), std::memory_order_relaxed);

    uint64_t base_va = 0ULL;
    {
        std::scoped_lock lock(g_phys_mtx);
        const uint64_t aligned_cur = (g_phys_pool_cursor + align - 1ULL) & ~(align - 1ULL);
        if (aligned_cur + total_bytes > kPhysPagePoolEndVa) {
            ::close(fd);
            ReleaseCommitBudget(total_bytes);
            return E_OUTOFMEMORY;
        }
        void* mapped = ::mmap(
            reinterpret_cast<void*>(aligned_cur),
            total_bytes,
            PROT_READ | PROT_WRITE,
            MAP_FIXED | MAP_SHARED | MAP_NORESERVE,
            fd,
            0);
        if (mapped == MAP_FAILED) {
            ::close(fd);
            ReleaseCommitBudget(total_bytes);
            return E_OUTOFMEMORY;
        }
        // Sparse memfd backing is demand-zeroed by the kernel on first touch; never touch all pages eagerly!
        LogLargeVmAlloc(mapped, total_bytes, MEM_COMMIT, PAGE_READWRITE);
        base_va = aligned_cur;
        g_phys_pool_cursor = aligned_cur + total_bytes;

        for (SIZE_T i = 0; i < count; ++i) {
            const uint64_t page_va = base_va + i * actual_page_sz;
            pPageArray[i] = static_cast<ULONG_PTR>(page_va);
            g_phys_pages.emplace(page_va, PhysPageRecord{
                .group      = grp,
                .offset     = i * actual_page_sz,
                .page_bytes = actual_page_sz,
                .pool_va    = page_va
            });
        }
    }
    g_phys_committed_bytes.fetch_add(total_bytes, std::memory_order_relaxed);
    return S_OK;
}

HRESULT MapPhysicalPagesImpl(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    size_t fallback_sz,
    const ULONG_PTR* pPageArray) noexcept {
    if (!IsMappedGuestRange(pVirtualAddress, 1U) || numberOfPages == 0U) {
        return E_INVALIDARG;
    }
    if (numberOfPages > (std::numeric_limits<size_t>::max() / sizeof(ULONG_PTR)) ||
        !IsMappedGuestRange(pPageArray, numberOfPages * sizeof(ULONG_PTR))) {
        return E_INVALIDARG;
    }

    std::scoped_lock lock(g_phys_mtx);
    uint8_t* dst_cursor = static_cast<uint8_t*>(pVirtualAddress);
    for (SIZE_T i = 0; i < numberOfPages; ++i) {
        auto it = g_phys_pages.find(static_cast<uint64_t>(pPageArray[i]));
        if (it == g_phys_pages.end() || !it->second.group || it->second.group->fd < 0) {
            return E_INVALIDARG;
        }
        const size_t psz = it->second.page_bytes ? it->second.page_bytes : fallback_sz;
        void* m = ::mmap(
            dst_cursor,
            psz,
            PROT_READ | PROT_WRITE,
            MAP_FIXED | MAP_SHARED | MAP_NORESERVE,
            it->second.group->fd,
            static_cast<off_t>(it->second.offset));
        if (m == MAP_FAILED) {
            return E_FAIL;
        }
        dst_cursor += psz;
    }
    return S_OK;
}

void FreePhysicalPagesImpl(SIZE_T numberOfPages, const ULONG_PTR* pPageArray) noexcept {
    if (numberOfPages == 0U ||
        numberOfPages > (std::numeric_limits<size_t>::max() / sizeof(ULONG_PTR)) ||
        !IsMappedGuestRange(pPageArray, numberOfPages * sizeof(ULONG_PTR))) {
        return;
    }
    std::scoped_lock lock(g_phys_mtx);
    for (SIZE_T i = 0; i < numberOfPages; ++i) {
        const uint64_t key = static_cast<uint64_t>(pPageArray[i]);
        auto it = g_phys_pages.find(key);
        if (it == g_phys_pages.end()) continue;

        auto grp = std::move(it->second.group);
        const size_t psz = it->second.page_bytes;
        const uint64_t pool_va = it->second.pool_va;
        g_phys_pages.erase(it);

        g_phys_committed_bytes.fetch_sub(
            std::min<uint64_t>(psz, g_phys_committed_bytes.load(std::memory_order_relaxed)),
            std::memory_order_relaxed);
        ReleaseCommitBudget(psz);
        if (pool_va != 0ULL && psz > 0U) {
            ::mmap(reinterpret_cast<void*>(pool_va), psz, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED | MAP_NORESERVE, -1, 0);
        }
        if (grp && grp->active_pages.fetch_sub(1U, std::memory_order_acq_rel) == 1U) {
            if (grp->fd >= 0) {
                ::close(grp->fd);
                grp->fd = -1;
            }
        }
    }
}

} // namespace

HRESULT SCARLETT_MS_ABI HLE_XMemAllocatePhysicalPages(
    SIZE_T pageSize,
    SIZE_T numberOfPages,
    ULONG_PTR* pPageArray,
    UINT64 /*dwAllocAttributes*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemAllocatePhysicalPages");
    // Xbox GDK 3-arg ABI: BOOL XMemAllocatePhysicalPages(UINT flags, INOUT PULONG_PTR pNumPages, OUT PULONG_PTR pPageArray)
    if (numberOfPages >= 0x100000ULL &&
        IsMappedGuestRange(reinterpret_cast<const void*>(numberOfPages), sizeof(ULONG_PTR))) {
        auto* p_num_pages = reinterpret_cast<ULONG_PTR*>(numberOfPages);
        const SIZE_T req_pages = static_cast<SIZE_T>(*p_num_pages);
        const HRESULT hr = AllocatePhysicalPagesImpl(0x10000U, req_pages, pPageArray);
        if (SUCCEEDED(hr)) {
            *p_num_pages = static_cast<ULONG_PTR>(req_pages);
            return static_cast<HRESULT>(1); // TRUE
        }
        *p_num_pages = 0U;
        return static_cast<HRESULT>(0); // FALSE
    }

    const SIZE_T actual_page_sz = (pageSize == 0U) ? 0x10000U : pageSize;
    return AllocatePhysicalPagesImpl(actual_page_sz, numberOfPages, pPageArray);
}

HRESULT SCARLETT_MS_ABI HLE_XMemMapPhysicalPages(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    ULONG pageSize,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemMapPhysicalPages");
    const size_t fallback_sz = (pageSize == 0U) ? 0x10000U : static_cast<size_t>(pageSize);
    return MapPhysicalPagesImpl(pVirtualAddress, numberOfPages, fallback_sz, pPageArray);
}

void* SCARLETT_MS_ABI HLE_XMemMapPhysicalPagesXbox(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemMapPhysicalPages");
    const HRESULT hr = MapPhysicalPagesImpl(pVirtualAddress, numberOfPages, 0x10000U, pPageArray);
    return SUCCEEDED(hr) ? pVirtualAddress : nullptr;
}

HRESULT SCARLETT_MS_ABI HLE_XMemMapPhysicalPagesScatter(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    ULONG pageSize,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemMapPhysicalPagesScatter");
    return HLE_XMemMapPhysicalPages(pVirtualAddress, numberOfPages, pageSize, pPageArray);
}

HRESULT SCARLETT_MS_ABI HLE_XMemFreePhysicalPages(
    ULONG pageSize,
    SIZE_T numberOfPages,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemFreePhysicalPages");
    // Xbox GDK 2-arg ABI: BOOL XMemFreePhysicalPages(ULONG_PTR NumberOfPages, CONST ULONG_PTR* PageArray)
    const bool looks_like_xbox_2arg =
        (numberOfPages >= 0x100000ULL &&
         IsMappedGuestRange(reinterpret_cast<const void*>(numberOfPages), sizeof(ULONG_PTR))) ||
        (pageSize != 0U && (pageSize & 0xFFFU) != 0U);
    if (looks_like_xbox_2arg) {
        const SIZE_T count = static_cast<SIZE_T>(pageSize);
        const auto* arr = reinterpret_cast<const ULONG_PTR*>(numberOfPages);
        if (count == 0U ||
            count > (std::numeric_limits<size_t>::max() / sizeof(ULONG_PTR)) ||
            !IsMappedGuestRange(arr, count * sizeof(ULONG_PTR))) {
            return static_cast<HRESULT>(0); // FALSE
        }
        FreePhysicalPagesImpl(count, arr);
        return static_cast<HRESULT>(1); // TRUE
    }

    if (numberOfPages == 0U ||
        numberOfPages > (std::numeric_limits<size_t>::max() / sizeof(ULONG_PTR)) ||
        !IsMappedGuestRange(pPageArray, numberOfPages * sizeof(ULONG_PTR))) {
        return E_INVALIDARG;
    }
    FreePhysicalPagesImpl(numberOfPages, pPageArray);
    return S_OK;
}

HRESULT SCARLETT_MS_ABI HLE_XMemGetWorkingSetStatistics(GuestXMemWorkingSetStats* pStats) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemGetWorkingSetStatistics");
    if (!pStats) return E_INVALIDARG;
    constexpr uint64_t kTotal = 16ULL * 1024ULL * 1024ULL * 1024ULL;
    const uint64_t committed = g_phys_committed_bytes.load(std::memory_order_relaxed) + 256ULL * 1024ULL * 1024ULL;
    pStats->TotalPhysicalMemoryBytes     = kTotal;
    pStats->AvailablePhysicalMemoryBytes = (kTotal > committed) ? (kTotal - committed) : 0ULL;
    pStats->TitleWorkingSetBytes         = committed;
    pStats->TitleCommittedBytes          = committed;
    pStats->ToolsMemoryBytes             = 512ULL * 1024ULL * 1024ULL;
    pStats->SystemWorkingSetBytes        = 2ULL * 1024ULL * 1024ULL * 1024ULL;
    return S_OK;
}

BOOL SCARLETT_MS_ABI HLE_XMemIsToolsMemAvailable() noexcept {
    return TRUE;
}

HRESULT SCARLETT_MS_ABI HLE_XMemTransferMemory(void* pDst, const void* pSrc, SIZE_T sizeBytes) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemTransferMemory");
    if (!pDst || (!pSrc && sizeBytes > 0U)) return E_INVALIDARG;
    if (sizeBytes > 0U) {
        if (!IsMappedGuestRange(pDst, sizeBytes) || !IsMappedGuestRange(pSrc, sizeBytes)) {
            return E_INVALIDARG;
        }
        std::memmove(pDst, pSrc, sizeBytes);
    }
    return S_OK;
}

// --- Win32 Stack, Time, Process, FreeLibrary & bcrypt.dll ---

void SCARLETT_MS_ABI HLE_GetCurrentThreadStackLimits(ULONG_PTR* LowLimit, ULONG_PTR* HighLimit) noexcept {
    scarlett::cpu::RecordRecentHleCall("kernel32.dll", "GetCurrentThreadStackLimits");
    ULONG_PTR low  = 0ULL;
    ULONG_PTR high = 0ULL;

#if defined(__linux__) && defined(__x86_64__)
    uint64_t gs_base = 0ULL;
    if (::syscall(SYS_arch_prctl, ARCH_GET_GS, &gs_base) == 0 && gs_base >= 0x10000ULL) {
        const auto* teb = reinterpret_cast<const scarlett::cpu::GuestTeb*>(gs_base);
        if (teb->self_teb == gs_base && teb->stack_base > teb->stack_limit) {
            low  = static_cast<ULONG_PTR>(teb->stack_limit);
            high = static_cast<ULONG_PTR>(teb->stack_base);
        }
    }
    if (low == 0ULL || high == 0ULL) {
        pthread_attr_t attr{};
        if (::pthread_getattr_np(::pthread_self(), &attr) == 0) {
            void* stack_addr = nullptr;
            size_t stack_sz  = 0;
            if (::pthread_attr_getstack(&attr, &stack_addr, &stack_sz) == 0 && stack_addr) {
                low  = reinterpret_cast<ULONG_PTR>(stack_addr);
                high = low + stack_sz;
            }
            ::pthread_attr_destroy(&attr);
        }
    }
#endif

    if (LowLimit)  *LowLimit  = low;
    if (HighLimit) *HighLimit = high;
}

void SCARLETT_MS_ABI HLE_GetSystemTime(GuestSystemTime* lpSystemTime) noexcept {
    if (!lpSystemTime) return;
    struct timespec ts{};
    ::clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_utc{};
    ::gmtime_r(&ts.tv_sec, &tm_utc);
    FillSystemTimeFromTm(tm_utc, static_cast<uint16_t>(ts.tv_nsec / 1'000'000L), lpSystemTime);
}

void SCARLETT_MS_ABI HLE_GetLocalTime(GuestSystemTime* lpSystemTime) noexcept {
    if (!lpSystemTime) return;
    struct timespec ts{};
    ::clock_gettime(CLOCK_REALTIME, &ts);
    struct tm tm_loc{};
    ::localtime_r(&ts.tv_sec, &tm_loc);
    FillSystemTimeFromTm(tm_loc, static_cast<uint16_t>(ts.tv_nsec / 1'000'000L), lpSystemTime);
}

DWORD SCARLETT_MS_ABI HLE_GetProcessId(HANDLE /*hProcess*/) noexcept {
    return static_cast<DWORD>(::getpid());
}

BOOL SCARLETT_MS_ABI HLE_FreeLibrary(HMODULE /*hLibModule*/) noexcept {
    return TRUE;
}

NTSTATUS SCARLETT_MS_ABI HLE_BCryptOpenAlgorithmProvider(
    void** phAlgorithm, LPCWSTR /*pszAlgId*/, LPCWSTR /*pszImplementation*/, DWORD /*dwFlags*/) noexcept {
    if (!phAlgorithm) return static_cast<NTSTATUS>(0xC000000DU);
    *phAlgorithm = reinterpret_cast<void*>(static_cast<uintptr_t>(0xBC000001ULL));
    return 0;
}

NTSTATUS SCARLETT_MS_ABI HLE_BCryptGenRandom(
    void* /*hAlgorithm*/, uint8_t* pbBuffer, ULONG cbBuffer, ULONG /*dwFlags*/) noexcept {
    if (!pbBuffer && cbBuffer > 0U) return static_cast<NTSTATUS>(0xC000000DU);
    if (cbBuffer == 0U) return 0;

    ULONG filled = 0U;
    const int fd = ::open("/dev/urandom", O_RDONLY);
    if (fd >= 0) {
        while (filled < cbBuffer) {
            const ssize_t n = ::read(fd, pbBuffer + filled, cbBuffer - filled);
            if (n <= 0) break;
            filled += static_cast<ULONG>(n);
        }
        ::close(fd);
    }
    if (filled < cbBuffer) {
        std::random_device rd;
        while (filled < cbBuffer) {
            const uint32_t w = rd();
            const ULONG take = std::min<ULONG>(4U, cbBuffer - filled);
            std::memcpy(pbBuffer + filled, &w, take);
            filled += take;
        }
    }
    return 0;
}

NTSTATUS SCARLETT_MS_ABI HLE_BCryptCloseAlgorithmProvider(void* /*hAlgorithm*/, ULONG /*dwFlags*/) noexcept {
    return 0;
}

// --- UCRT Math ---

double SCARLETT_MS_ABI HLE_sin(double x) noexcept                 { return std::sin(x); }
float  SCARLETT_MS_ABI HLE_sinf(float x) noexcept                 { return std::sin(x); }
double SCARLETT_MS_ABI HLE_cos(double x) noexcept                 { return std::cos(x); }
float  SCARLETT_MS_ABI HLE_cosf(float x) noexcept                 { return std::cos(x); }
double SCARLETT_MS_ABI HLE_tan(double x) noexcept                 { return std::tan(x); }
float  SCARLETT_MS_ABI HLE_tanf(float x) noexcept                 { return std::tan(x); }
double SCARLETT_MS_ABI HLE_asin(double x) noexcept                { return std::asin(x); }
float  SCARLETT_MS_ABI HLE_asinf(float x) noexcept                { return std::asin(x); }
double SCARLETT_MS_ABI HLE_acos(double x) noexcept                { return std::acos(x); }
float  SCARLETT_MS_ABI HLE_acosf(float x) noexcept                { return std::acos(x); }
double SCARLETT_MS_ABI HLE_atan(double x) noexcept                { return std::atan(x); }
float  SCARLETT_MS_ABI HLE_atanf(float x) noexcept                { return std::atan(x); }
double SCARLETT_MS_ABI HLE_atan2(double y, double x) noexcept     { return std::atan2(y, x); }
float  SCARLETT_MS_ABI HLE_atan2f(float y, float x) noexcept      { return std::atan2(y, x); }
double SCARLETT_MS_ABI HLE_exp(double x) noexcept                 { return std::exp(x); }
float  SCARLETT_MS_ABI HLE_expf(float x) noexcept                 { return std::exp(x); }
double SCARLETT_MS_ABI HLE_exp2(double x) noexcept                { return std::exp2(x); }
float  SCARLETT_MS_ABI HLE_exp2f(float x) noexcept                { return std::exp2(x); }
double SCARLETT_MS_ABI HLE_log(double x) noexcept                 { return std::log(x); }
float  SCARLETT_MS_ABI HLE_logf(float x) noexcept                 { return std::log(x); }
double SCARLETT_MS_ABI HLE_log2(double x) noexcept                { return std::log2(x); }
float  SCARLETT_MS_ABI HLE_log2f(float x) noexcept                { return std::log2(x); }
float  SCARLETT_MS_ABI HLE_log10f(float x) noexcept               { return std::log10(x); }
double SCARLETT_MS_ABI HLE_pow(double b, double e) noexcept       { return std::pow(b, e); }
float  SCARLETT_MS_ABI HLE_powf(float b, float e) noexcept        { return std::pow(b, e); }
double SCARLETT_MS_ABI HLE_fmod(double x, double y) noexcept      { return std::fmod(x, y); }
float  SCARLETT_MS_ABI HLE_fmodf(float x, float y) noexcept       { return std::fmod(x, y); }
float  SCARLETT_MS_ABI HLE_ceilf(float x) noexcept                { return std::ceil(x); }
float  SCARLETT_MS_ABI HLE_cbrtf(float x) noexcept                { return std::cbrt(x); }
float  SCARLETT_MS_ABI HLE_erff(float x) noexcept                 { return std::erf(x); }
LONG   SCARLETT_MS_ABI HLE_lroundf(float x) noexcept              { return static_cast<LONG>(std::lround(x)); }
double SCARLETT_MS_ABI HLE_modf(double x, double* iptr) noexcept  { return std::modf(x, iptr); }
float  SCARLETT_MS_ABI HLE_modff(float x, float* iptr) noexcept   { return std::modf(x, iptr); }

// --- UCRT Time ---

int64_t SCARLETT_MS_ABI HLE__time64(int64_t* timer) noexcept {
    const int64_t t = static_cast<int64_t>(::time(nullptr));
    if (timer) *timer = t;
    return t;
}

void SCARLETT_MS_ABI HLE__ftime64(GuestTimeb64* tp) noexcept {
    if (!tp) return;
    struct timespec ts{};
    ::clock_gettime(CLOCK_REALTIME, &ts);
    tp->time     = static_cast<int64_t>(ts.tv_sec);
    tp->millitm  = static_cast<uint16_t>(ts.tv_nsec / 1'000'000L);
    tp->timezone = 0;
    tp->dstflag  = 0;
    tp->pad      = 0;
}

GuestTm* SCARLETT_MS_ABI HLE__gmtime64(const int64_t* timer) noexcept {
    thread_local GuestTm tls_tm{};
    if (HLE__gmtime64_s(&tls_tm, timer) != 0) return nullptr;
    return &tls_tm;
}

int SCARLETT_MS_ABI HLE__gmtime64_s(GuestTm* buf, const int64_t* timer) noexcept {
    if (!buf || !timer || *timer < 0) return 22;
    const time_t t = static_cast<time_t>(*timer);
    struct tm out{};
    if (!::gmtime_r(&t, &out)) return 22;
    *buf = HostTmToGuest(out);
    return 0;
}

int SCARLETT_MS_ABI HLE__localtime64_s(GuestTm* buf, const int64_t* timer) noexcept {
    if (!buf || !timer || *timer < 0) return 22;
    const time_t t = static_cast<time_t>(*timer);
    struct tm out{};
    if (!::localtime_r(&t, &out)) return 22;
    *buf = HostTmToGuest(out);
    return 0;
}

int64_t SCARLETT_MS_ABI HLE__mktime64(GuestTm* timeptr) noexcept {
    if (!timeptr) return -1;
    struct tm ht = GuestTmToHost(*timeptr);
    const time_t res = ::mktime(&ht);
    if (res == static_cast<time_t>(-1)) return -1;
    *timeptr = HostTmToGuest(ht);
    return static_cast<int64_t>(res);
}

int64_t SCARLETT_MS_ABI HLE__mkgmtime64(GuestTm* timeptr) noexcept {
    if (!timeptr) return -1;
    struct tm ht = GuestTmToHost(*timeptr);
    const time_t res = ::timegm(&ht);
    if (res == static_cast<time_t>(-1)) return -1;
    *timeptr = HostTmToGuest(ht);
    return static_cast<int64_t>(res);
}

double SCARLETT_MS_ABI HLE__difftime64(int64_t time1, int64_t time0) noexcept {
    return static_cast<double>(time1 - time0);
}

size_t SCARLETT_MS_ABI HLE_strftime(char* str, size_t count, const char* format, const GuestTm* tp) noexcept {
    if (!str || count == 0U || !format || !tp) return 0U;
    struct tm ht = GuestTmToHost(*tp);
    return ::strftime(str, count, format, &ht);
}

// --- MSVCP140.dll Concurrency & Perf ---

void SCARLETT_MS_ABI HLE__Mtx_init_in_situ(void* mtx, int /*type*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "_Mtx_init_in_situ");
    (void)GetOrCreateMsvcpMutex(mtx, true);
}

int SCARLETT_MS_ABI HLE__Mtx_lock(void* mtx) noexcept {
    auto m = GetOrCreateMsvcpMutex(mtx, true);
    if (!m) return 4;
    m->lock();
    return 0; // _Thrd_success
}

int SCARLETT_MS_ABI HLE__Mtx_unlock(void* mtx) noexcept {
    auto m = GetOrCreateMsvcpMutex(mtx, false);
    if (!m) return 4;
    m->unlock();
    return 0; // _Thrd_success
}

void SCARLETT_MS_ABI HLE__Mtx_destroy_in_situ(void* mtx) noexcept {
    if (!mtx) return;
    std::scoped_lock lock(g_msvcp_mtx);
    g_msvcp_mutexes.erase(mtx);
}

int64_t SCARLETT_MS_ABI HLE__Query_perf_counter() noexcept {
    struct timespec ts{};
    ::clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1'000'000'000LL + static_cast<int64_t>(ts.tv_nsec);
}

int64_t SCARLETT_MS_ABI HLE__Query_perf_frequency() noexcept {
    return 1'000'000'000LL;
}

int64_t SCARLETT_MS_ABI HLE__Xtime_get_ticks() noexcept {
    const auto now = std::chrono::system_clock::now();
    const auto ns = std::chrono::duration_cast<std::chrono::nanoseconds>(now.time_since_epoch()).count();
    return static_cast<int64_t>(ns / 100LL);
}

// --- MSVCP140.dll & VCRUNTIME140.dll Utilities / Throwers ---

namespace {

std::atomic<PurecallHandlerFn> g_purecall_handler{nullptr};

constexpr uint64_t kWin32FileTimeEpochDiff100Ns = 116444736000000000ULL;

FILETIME UnixTimespecToFileTime(const struct timespec& ts) noexcept {
    const int64_t total_100ns =
        static_cast<int64_t>(ts.tv_sec) * 10'000'000LL +
        static_cast<int64_t>(ts.tv_nsec) / 100LL +
        static_cast<int64_t>(kWin32FileTimeEpochDiff100Ns);
    const uint64_t val = total_100ns > 0 ? static_cast<uint64_t>(total_100ns) : 0ULL;
    FILETIME ft{};
    ft.dwLowDateTime  = static_cast<DWORD>(val & 0xFFFFFFFFULL);
    ft.dwHighDateTime = static_cast<DWORD>(val >> 32);
    return ft;
}

bool FileTimeToUnixTimespec(const FILETIME& ft, struct timespec* out) noexcept {
    if (!out) return false;
    const uint64_t raw =
        (static_cast<uint64_t>(ft.dwHighDateTime) << 32) | static_cast<uint64_t>(ft.dwLowDateTime);
    if (raw < kWin32FileTimeEpochDiff100Ns) return false;
    const uint64_t since_unix_100ns = raw - kWin32FileTimeEpochDiff100Ns;
    out->tv_sec  = static_cast<time_t>(since_unix_100ns / 10'000'000ULL);
    out->tv_nsec = static_cast<long>((since_unix_100ns % 10'000'000ULL) * 100ULL);
    return true;
}

uint32_t HostErrnoToWin32(int err) noexcept {
    switch (err) {
        case ENOENT:  return 2U;  // ERROR_FILE_NOT_FOUND
        case EACCES:
        case EPERM:   return 5U;  // ERROR_ACCESS_DENIED
        case EBADF:   return 6U;  // ERROR_INVALID_HANDLE
        case ENOMEM:  return 8U;  // ERROR_NOT_ENOUGH_MEMORY
        case EEXIST:  return 183U; // ERROR_ALREADY_EXISTS
        case EINVAL:  return 87U; // ERROR_INVALID_PARAMETER
        case ENOSPC:  return 112U; // ERROR_DISK_FULL
        default:      return 31U; // ERROR_GEN_FAILURE
    }
}

uint32_t UnixPermsToWin32Protect(bool r, bool w, bool x) noexcept {
    if (!r && !w && !x) return 0x01U; // PAGE_NOACCESS
    if (x) {
        if (w) return 0x40U; // PAGE_EXECUTE_READWRITE
        return 0x20U;        // PAGE_EXECUTE_READ
    }
    if (w) return 0x04U; // PAGE_READWRITE
    return 0x02U;        // PAGE_READONLY
}

std::string TranslateGuestPathUtf8Safe(LPCWSTR path_w) {
    if (!path_w) return {};
    const char16_t* translated = scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPath(path_w);
    return utf::ToUtf8(translated ? translated : path_w);
}

int16_t ClassifyFp(int fp_class) noexcept {
    switch (fp_class) {
        case FP_NAN:       return 2;  // _NANCODE
        case FP_INFINITE:  return 1;  // _INFCODE
        case FP_ZERO:      return 0;  // zero
        case FP_SUBNORMAL: return -2; // _DENORM
        default:           return -1; // _FINITE
    }
}

char16_t Utf16ToLowerAscii(char16_t c) noexcept {
    if (c >= u'A' && c <= u'Z') {
        return static_cast<char16_t>(c - u'A' + u'a');
    }
    return c;
}

} // namespace

uint32_t SCARLETT_MS_ABI HLE_MSVCP_Random_device() noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Random_device@std@@YAIXZ");
    uint32_t val = 0U;
    if (HLE_BCryptGenRandom(nullptr, reinterpret_cast<uint8_t*>(&val), sizeof(val), 0x00000002U) == 0) {
        return val;
    }
    std::random_device rd;
    return rd();
}

const char* SCARLETT_MS_ABI HLE_MSVCP_Syserror_map(int err) noexcept {
    switch (err) {
        case 0:            return "success";
        case EPERM:        return "operation not permitted";
        case ENOENT:       return "no such file or directory";
        case ESRCH:        return "no such process";
        case EINTR:        return "interrupted function call";
        case EIO:          return "io error";
        case EBADF:        return "bad file descriptor";
        case EAGAIN:       return "resource unavailable try again";
        case ENOMEM:       return "not enough memory";
        case EACCES:       return "permission denied";
        case EFAULT:       return "bad address";
        case EBUSY:        return "device or resource busy";
        case EEXIST:       return "file exists";
        case ENODEV:       return "no such device";
        case ENOTDIR:      return "not a directory";
        case EISDIR:       return "is a directory";
        case EINVAL:       return "invalid argument";
        case EMFILE:       return "too many files open";
        case ENOSPC:       return "no space on device";
        case EPIPE:        return "broken pipe";
        case ERANGE:       return "result out of range";
        case ETIMEDOUT:    return "timed out";
        default:           return "unknown error";
    }
}

int SCARLETT_MS_ABI HLE_MSVCP_Winerror_map(int err) noexcept {
    switch (err) {
        case 0:    return 0;
        case 2:
        case 3:    return ENOENT;
        case 4:    return EMFILE;
        case 5:    return EACCES;
        case 6:    return EBADF;
        case 8:
        case 14:   return ENOMEM;
        case 15:   return ENODEV;
        case 16:   return EBUSY;
        case 80:
        case 183:  return EEXIST;
        case 87:   return EINVAL;
        case 112:  return ENOSPC;
        case 258:
        case 1460: return ETIMEDOUT;
        default:   return EINVAL;
    }
}

void SCARLETT_MS_ABI HLE_MSVCP_Xbad_alloc() noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Xbad_alloc@std@@YAXXZ");
    std::fprintf(stderr, "[MSVCP140] std::_Xbad_alloc invoked!\n");
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

void SCARLETT_MS_ABI HLE_MSVCP_Xlength_error(const char* msg) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Xlength_error@std@@YAXPEBD@Z");
    std::fprintf(stderr, "[MSVCP140] std::_Xlength_error: %s\n", msg ? msg : "(null)");
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

void SCARLETT_MS_ABI HLE_MSVCP_Xout_of_range(const char* msg) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Xout_of_range@std@@YAXPEBD@Z");
    std::fprintf(stderr, "[MSVCP140] std::_Xout_of_range: %s\n", msg ? msg : "(null)");
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

void SCARLETT_MS_ABI HLE_MSVCP_Xruntime_error(const char* msg) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Xruntime_error@std@@YAXPEBD@Z");
    std::fprintf(stderr, "[MSVCP140] std::_Xruntime_error: %s\n", msg ? msg : "(null)");
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

void SCARLETT_MS_ABI HLE_MSVCP_Xinvalid_argument(const char* msg) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Xinvalid_argument@std@@YAXPEBD@Z");
    std::fprintf(stderr, "[MSVCP140] std::_Xinvalid_argument: %s\n", msg ? msg : "(null)");
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

void SCARLETT_MS_ABI HLE_MSVCP_Throw_C_error(int err) noexcept {
    scarlett::cpu::RecordRecentHleCall("msvcp140.dll", "?_Throw_C_error@std@@YAXH@Z");
    std::fprintf(stderr, "[MSVCP140] std::_Throw_C_error(%d: %s)\n", err, HLE_MSVCP_Syserror_map(err));
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 0U, nullptr);
}

int SCARLETT_MS_ABI HLE__purecall() noexcept {
    scarlett::cpu::RecordRecentHleCall("vcruntime140.dll", "_purecall");
    const PurecallHandlerFn handler = g_purecall_handler.load(std::memory_order_acquire);
    if (handler) {
        handler();
        return 0;
    }
    std::fprintf(stderr, "[VCRUNTIME140] Pure virtual function call (_purecall)!\n");
    scarlett::cpu::HleMsAbi_RaiseException(0xC0000025U, 1U, 0U, nullptr);
    return 0;
}

PurecallHandlerFn SCARLETT_MS_ABI HLE__set_purecall_handler(PurecallHandlerFn handler) noexcept {
    return g_purecall_handler.exchange(handler, std::memory_order_acq_rel);
}

// --- Win32 Debug, Error, File, Time, Locale, FormatMessage & VM Queries ---

BOOL SCARLETT_MS_ABI HLE_IsDebuggerPresent() noexcept {
    return FALSE;
}

LONG SCARLETT_MS_ABI HLE_UnhandledExceptionFilter(PEXCEPTION_POINTERS ExceptionInfo) noexcept {
    uint32_t code = 0U;
    void* addr = nullptr;
    if (ExceptionInfo && ExceptionInfo->ExceptionRecord) {
        code = static_cast<uint32_t>(ExceptionInfo->ExceptionRecord->ExceptionCode);
        addr = ExceptionInfo->ExceptionRecord->ExceptionAddress;
    }
    std::fprintf(stderr, "[WIN32] UnhandledExceptionFilter(code=0x%08X, addr=%p)\n", code, addr);
    return EXCEPTION_EXECUTE_HANDLER;
}

BOOL SCARLETT_MS_ABI HLE_TerminateProcess(HANDLE hProcess, uint32_t uExitCode) noexcept {
    scarlett::cpu::RecordRecentHleCall("kernel32.dll", "TerminateProcess");
    const HANDLE self = HLE_GetCurrentProcess();
    if (hProcess == self || hProcess == reinterpret_cast<HANDLE>(static_cast<uintptr_t>(-1))) {
        std::fprintf(stderr, "[WIN32] TerminateProcess(self, exit_code=%u)\n", uExitCode);
        std::fflush(stderr);
        std::_Exit(static_cast<int>(uExitCode));
    }
    tl_win32_last_error = 6U; // ERROR_INVALID_HANDLE
    return FALSE;
}

BOOL SCARLETT_MS_ABI HLE_DeleteFileW(LPCWSTR lpFileName) noexcept {
    if (!lpFileName) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    const std::string host = TranslateGuestPathUtf8Safe(lpFileName);
    if (::unlink(host.c_str()) == 0) {
        return TRUE;
    }
    tl_win32_last_error = HostErrnoToWin32(errno);
    return FALSE;
}

BOOL SCARLETT_MS_ABI HLE_FlushFileBuffers(HANDLE hFile) noexcept {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    if (fd < 0) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    if (::fsync(fd) == 0 || errno == EINVAL) {
        return TRUE;
    }
    tl_win32_last_error = HostErrnoToWin32(errno);
    return FALSE;
}

BOOL SCARLETT_MS_ABI HLE_GetDiskFreeSpaceExW(
    LPCWSTR lpDirectoryName,
    uint64_t* lpFreeBytesAvailableToCaller,
    uint64_t* lpTotalNumberOfBytes,
    uint64_t* lpTotalNumberOfFreeBytes) noexcept {
    std::string host = lpDirectoryName ? TranslateGuestPathUtf8Safe(lpDirectoryName)
                                       : TranslateGuestPathUtf8Safe(u"G:\\");
    struct statvfs vfs{};
    if (::statvfs(host.c_str(), &vfs) != 0) {
        if (::statvfs(".", &vfs) != 0) {
            constexpr uint64_t kFallbackTotal = 256ULL * 1024ULL * 1024ULL * 1024ULL;
            constexpr uint64_t kFallbackFree  = 128ULL * 1024ULL * 1024ULL * 1024ULL;
            if (lpFreeBytesAvailableToCaller) *lpFreeBytesAvailableToCaller = kFallbackFree;
            if (lpTotalNumberOfBytes)         *lpTotalNumberOfBytes         = kFallbackTotal;
            if (lpTotalNumberOfFreeBytes)     *lpTotalNumberOfFreeBytes     = kFallbackFree;
            return TRUE;
        }
    }
    const uint64_t unit = vfs.f_frsize != 0 ? static_cast<uint64_t>(vfs.f_frsize)
                                            : static_cast<uint64_t>(vfs.f_bsize);
    const uint64_t avail = static_cast<uint64_t>(vfs.f_bavail) * unit;
    const uint64_t total = static_cast<uint64_t>(vfs.f_blocks) * unit;
    const uint64_t freeb = static_cast<uint64_t>(vfs.f_bfree) * unit;
    if (lpFreeBytesAvailableToCaller) *lpFreeBytesAvailableToCaller = avail;
    if (lpTotalNumberOfBytes)         *lpTotalNumberOfBytes         = total;
    if (lpTotalNumberOfFreeBytes)     *lpTotalNumberOfFreeBytes     = freeb;
    return TRUE;
}

uint32_t SCARLETT_MS_ABI HLE_GetFileAttributesA(LPCSTR lpFileName) noexcept {
    if (!lpFileName) {
        tl_win32_last_error = 87U;
        return INVALID_FILE_ATTRIBUTES;
    }
    const std::u16string path_w = utf::ToUtf16(lpFileName);
    return scarlett::xstorage::VirtualVolumeRouter::HLE_GetFileAttributesW(path_w.c_str());
}

BOOL SCARLETT_MS_ABI HLE_GetFileTime(
    HANDLE hFile,
    FILETIME* lpCreationTime,
    FILETIME* lpLastAccessTime,
    FILETIME* lpLastWriteTime) noexcept {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    struct stat st{};
    if (fd < 0 || ::fstat(fd, &st) != 0) {
        tl_win32_last_error = HostErrnoToWin32(errno);
        return FALSE;
    }
    if (lpCreationTime)   *lpCreationTime   = UnixTimespecToFileTime(st.st_mtim);
    if (lpLastAccessTime) *lpLastAccessTime = UnixTimespecToFileTime(st.st_atim);
    if (lpLastWriteTime)  *lpLastWriteTime  = UnixTimespecToFileTime(st.st_mtim);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_SetEndOfFile(HANDLE hFile) noexcept {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    if (fd < 0) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    const off_t pos = ::lseek(fd, 0, SEEK_CUR);
    if (pos == static_cast<off_t>(-1) || ::ftruncate(fd, pos) != 0) {
        tl_win32_last_error = HostErrnoToWin32(errno);
        return FALSE;
    }
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_SetFileAttributesW(LPCWSTR lpFileName, uint32_t dwFileAttributes) noexcept {
    if (!lpFileName) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    const std::string host = TranslateGuestPathUtf8Safe(lpFileName);
    struct stat st{};
    if (::stat(host.c_str(), &st) != 0) {
        tl_win32_last_error = HostErrnoToWin32(errno);
        return FALSE;
    }
    mode_t mode = st.st_mode & 07777;
    if ((dwFileAttributes & 0x1U) != 0U) { // FILE_ATTRIBUTE_READONLY
        mode &= ~mode_t(0222);
    } else {
        mode |= mode_t(0200);
    }
    (void)::chmod(host.c_str(), mode);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_SetFileTime(
    HANDLE hFile,
    const FILETIME* /*lpCreationTime*/,
    const FILETIME* lpLastAccessTime,
    const FILETIME* lpLastWriteTime) noexcept {
    if (!hFile || hFile == INVALID_HANDLE_VALUE) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    const int fd = static_cast<int>(reinterpret_cast<intptr_t>(hFile));
    if (fd < 0) {
        tl_win32_last_error = 6U;
        return FALSE;
    }
    struct timespec times[2]{};
    if (lpLastAccessTime) {
        if (!FileTimeToUnixTimespec(*lpLastAccessTime, &times[0])) {
            tl_win32_last_error = 87U;
            return FALSE;
        }
    } else {
        times[0].tv_nsec = UTIME_OMIT;
    }
    if (lpLastWriteTime) {
        if (!FileTimeToUnixTimespec(*lpLastWriteTime, &times[1])) {
            tl_win32_last_error = 87U;
            return FALSE;
        }
    } else {
        times[1].tv_nsec = UTIME_OMIT;
    }
    if (::futimens(fd, times) != 0) {
        tl_win32_last_error = HostErrnoToWin32(errno);
        return FALSE;
    }
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_MoveFileExW(
    LPCWSTR lpExistingFileName,
    LPCWSTR lpNewFileName,
    uint32_t dwFlags) noexcept {
    if (!lpExistingFileName || !lpNewFileName) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    const std::string src = TranslateGuestPathUtf8Safe(lpExistingFileName);
    const std::string dst = TranslateGuestPathUtf8Safe(lpNewFileName);
    constexpr uint32_t kMoveFileReplaceExisting = 0x1U;
    if ((dwFlags & kMoveFileReplaceExisting) == 0U && ::access(dst.c_str(), F_OK) == 0) {
        tl_win32_last_error = 183U; // ERROR_ALREADY_EXISTS
        return FALSE;
    }
    if (::rename(src.c_str(), dst.c_str()) == 0) {
        return TRUE;
    }
    tl_win32_last_error = HostErrnoToWin32(errno);
    return FALSE;
}

BOOL SCARLETT_MS_ABI HLE_FileTimeToLocalFileTime(const FILETIME* lpFileTime, FILETIME* lpLocalFileTime) noexcept {
    if (!lpFileTime || !lpLocalFileTime) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct timespec ts{};
    if (!FileTimeToUnixTimespec(*lpFileTime, &ts)) {
        *lpLocalFileTime = *lpFileTime;
        return TRUE;
    }
    struct tm local_tm{};
    if (!::localtime_r(&ts.tv_sec, &local_tm)) {
        *lpLocalFileTime = *lpFileTime;
        return TRUE;
    }
    const int64_t val =
        (static_cast<int64_t>(ts.tv_sec) + static_cast<int64_t>(local_tm.tm_gmtoff)) * 10'000'000LL +
        static_cast<int64_t>(ts.tv_nsec) / 100LL +
        static_cast<int64_t>(kWin32FileTimeEpochDiff100Ns);
    const uint64_t uval = val > 0 ? static_cast<uint64_t>(val) : 0ULL;
    lpLocalFileTime->dwLowDateTime  = static_cast<DWORD>(uval & 0xFFFFFFFFULL);
    lpLocalFileTime->dwHighDateTime = static_cast<DWORD>(uval >> 32);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_LocalFileTimeToFileTime(const FILETIME* lpLocalFileTime, FILETIME* lpFileTime) noexcept {
    if (!lpLocalFileTime || !lpFileTime) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct timespec ts{};
    if (!FileTimeToUnixTimespec(*lpLocalFileTime, &ts)) {
        *lpFileTime = *lpLocalFileTime;
        return TRUE;
    }
    struct tm local_tm{};
    if (!::localtime_r(&ts.tv_sec, &local_tm)) {
        *lpFileTime = *lpLocalFileTime;
        return TRUE;
    }
    const int64_t val =
        (static_cast<int64_t>(ts.tv_sec) - static_cast<int64_t>(local_tm.tm_gmtoff)) * 10'000'000LL +
        static_cast<int64_t>(ts.tv_nsec) / 100LL +
        static_cast<int64_t>(kWin32FileTimeEpochDiff100Ns);
    const uint64_t uval = val > 0 ? static_cast<uint64_t>(val) : 0ULL;
    lpFileTime->dwLowDateTime  = static_cast<DWORD>(uval & 0xFFFFFFFFULL);
    lpFileTime->dwHighDateTime = static_cast<DWORD>(uval >> 32);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_FileTimeToSystemTime(const FILETIME* lpFileTime, GuestSystemTime* lpSystemTime) noexcept {
    if (!lpFileTime || !lpSystemTime) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct timespec ts{};
    if (!FileTimeToUnixTimespec(*lpFileTime, &ts)) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct tm utc_tm{};
    if (!::gmtime_r(&ts.tv_sec, &utc_tm)) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    const uint16_t ms = static_cast<uint16_t>((ts.tv_nsec / 1'000'000L) % 1000L);
    FillSystemTimeFromTm(utc_tm, ms, lpSystemTime);
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_SystemTimeToFileTime(const GuestSystemTime* lpSystemTime, FILETIME* lpFileTime) noexcept {
    if (!lpSystemTime || !lpFileTime) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    if (lpSystemTime->wYear < 1601 || lpSystemTime->wMonth < 1 || lpSystemTime->wMonth > 12 ||
        lpSystemTime->wDay < 1 || lpSystemTime->wDay > 31 || lpSystemTime->wHour > 23 ||
        lpSystemTime->wMinute > 59 || lpSystemTime->wSecond > 59 || lpSystemTime->wMilliseconds > 999) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct tm utc_tm{};
    utc_tm.tm_year = static_cast<int>(lpSystemTime->wYear) - 1900;
    utc_tm.tm_mon  = static_cast<int>(lpSystemTime->wMonth) - 1;
    utc_tm.tm_mday = static_cast<int>(lpSystemTime->wDay);
    utc_tm.tm_hour = static_cast<int>(lpSystemTime->wHour);
    utc_tm.tm_min  = static_cast<int>(lpSystemTime->wMinute);
    utc_tm.tm_sec  = static_cast<int>(lpSystemTime->wSecond);
    const time_t sec = ::timegm(&utc_tm);
    if (sec == static_cast<time_t>(-1)) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    struct timespec ts{};
    ts.tv_sec  = sec;
    ts.tv_nsec = static_cast<long>(lpSystemTime->wMilliseconds) * 1'000'000L;
    *lpFileTime = UnixTimespecToFileTime(ts);
    return TRUE;
}

int SCARLETT_MS_ABI HLE_GetUserDefaultLocaleName(LPWSTR lpLocaleName, int cchLocaleName) noexcept {
    constexpr char16_t kDefaultLocale[] = u"en-US";
    constexpr int kLenWithNul = 6;
    if (cchLocaleName == 0) {
        return kLenWithNul;
    }
    if (!lpLocaleName || cchLocaleName < kLenWithNul) {
        tl_win32_last_error = 122U; // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    std::memcpy(lpLocaleName, kDefaultLocale, sizeof(kDefaultLocale));
    return kLenWithNul;
}

uint32_t SCARLETT_MS_ABI HLE_LocaleNameToLCID(LPCWSTR lpName, uint32_t /*dwFlags*/) noexcept {
    if (!lpName || lpName[0] == u'\0') {
        return 0x007FU; // LOCALE_INVARIANT
    }
    if (HLE__wcsnicmp(lpName, u"en", 2) == 0) {
        return 0x0409U; // en-US
    }
    return 0x0409U;
}

uint32_t SCARLETT_MS_ABI HLE_FormatMessageA(
    uint32_t dwFlags,
    const void* /*lpSource*/,
    uint32_t dwMessageId,
    uint32_t /*dwLanguageId*/,
    char* lpBuffer,
    uint32_t nSize,
    void* /*Arguments*/) noexcept {
    constexpr uint32_t kFormatAllocateBuffer = 0x00000100U;
    if (!lpBuffer) {
        tl_win32_last_error = 87U;
        return 0U;
    }

    char msg[256]{};
    const char* text = nullptr;
    switch (dwMessageId) {
        case 0U:   text = "The operation completed successfully."; break;
        case 2U:   text = "The system cannot find the file specified."; break;
        case 3U:   text = "The system cannot find the path specified."; break;
        case 5U:   text = "Access is denied."; break;
        case 6U:   text = "The handle is invalid."; break;
        case 8U:   text = "Not enough memory resources are available."; break;
        case 87U:  text = "The parameter is incorrect."; break;
        case 183U: text = "Cannot create a file when that file already exists."; break;
        default: {
            std::snprintf(msg, sizeof(msg), "System error 0x%08X (%u).", dwMessageId, dwMessageId);
            text = msg;
            break;
        }
    }

    const size_t len = std::strlen(text);
    if ((dwFlags & kFormatAllocateBuffer) != 0U) {
        auto* out_buf = static_cast<char*>(GuestHeapAlloc(len + 1U));
        if (!out_buf) {
            tl_win32_last_error = 8U;
            return 0U;
        }
        std::memcpy(out_buf, text, len + 1U);
        *reinterpret_cast<char**>(lpBuffer) = out_buf;
        return static_cast<uint32_t>(len);
    }

    if (nSize == 0U) {
        tl_win32_last_error = 122U;
        return 0U;
    }
    const size_t copy_len = std::min<size_t>(len, static_cast<size_t>(nSize) - 1U);
    std::memcpy(lpBuffer, text, copy_len);
    lpBuffer[copy_len] = '\0';
    return static_cast<uint32_t>(copy_len);
}

void* SCARLETT_MS_ABI HLE_LocalFree(void* hMem) noexcept {
    GuestHeapFree(hMem);
    return nullptr;
}

uint64_t SCARLETT_MS_ABI HLE_VirtualQueryEx(
    HANDLE /*hProcess*/,
    const void* lpAddress,
    GuestMemoryBasicInfo* lpBuffer,
    uint64_t dwLength) noexcept {
    if (!lpBuffer || dwLength < sizeof(GuestMemoryBasicInfo)) {
        tl_win32_last_error = 87U;
        return 0ULL;
    }
    const uintptr_t query_addr = reinterpret_cast<uintptr_t>(lpAddress) & ~uintptr_t(0xFFFULL);
    std::memset(lpBuffer, 0, sizeof(GuestMemoryBasicInfo));

    FILE* fp = std::fopen("/proc/self/maps", "r");
    if (!fp) {
        tl_win32_last_error = 87U;
        return 0ULL;
    }

    char line[512]{};
    uintptr_t next_start = 0;
    bool found = false;
    while (std::fgets(line, sizeof(line), fp) != nullptr) {
        unsigned long long s = 0, e = 0;
        char perms[8]{};
        if (std::sscanf(line, "%llx-%llx %4s", &s, &e, perms) != 3) {
            continue;
        }
        const uintptr_t start = static_cast<uintptr_t>(s);
        const uintptr_t end   = static_cast<uintptr_t>(e);
        if (query_addr >= start && query_addr < end) {
            const bool r = (perms[0] == 'r');
            const bool w = (perms[1] == 'w');
            const bool x = (perms[2] == 'x');
            const uint32_t prot = UnixPermsToWin32Protect(r, w, x);
            lpBuffer->BaseAddress       = reinterpret_cast<void*>(query_addr);
            lpBuffer->AllocationBase    = reinterpret_cast<void*>(start);
            lpBuffer->AllocationProtect = prot;
            lpBuffer->RegionSize        = static_cast<uint64_t>(end - query_addr);
            lpBuffer->State             = (!r && !w && !x) ? 0x2000U : 0x1000U; // MEM_RESERVE vs MEM_COMMIT
            lpBuffer->Protect           = prot;
            lpBuffer->Type              = 0x20000U; // MEM_PRIVATE
            found = true;
            break;
        }
        if (start > query_addr) {
            next_start = start;
            break;
        }
    }
    std::fclose(fp);

    if (!found) {
        lpBuffer->BaseAddress       = reinterpret_cast<void*>(query_addr);
        lpBuffer->AllocationBase    = nullptr;
        lpBuffer->AllocationProtect = 0U;
        lpBuffer->RegionSize        = (next_start > query_addr)
                                          ? static_cast<uint64_t>(next_start - query_addr)
                                          : 0x10000ULL;
        lpBuffer->State             = 0x10000U; // MEM_FREE
        lpBuffer->Protect           = 0x01U;    // PAGE_NOACCESS
        lpBuffer->Type              = 0U;
    }
    return sizeof(GuestMemoryBasicInfo);
}

// --- UCRT Conversion, Ctype, String, Locale & Math Extensions ---

int32_t SCARLETT_MS_ABI HLE_atoi(const char* str) noexcept {
    if (!str) return 0;
    return static_cast<int32_t>(std::strtol(str, nullptr, 10));
}

int64_t SCARLETT_MS_ABI HLE_atoll(const char* str) noexcept {
    if (!str) return 0;
    return static_cast<int64_t>(std::strtoll(str, nullptr, 10));
}

double SCARLETT_MS_ABI HLE_atof(const char* str) noexcept {
    if (!str) return 0.0;
    return std::strtod(str, nullptr);
}

char* SCARLETT_MS_ABI HLE__itoa(int32_t value, char* buffer, int radix) noexcept {
    if (!buffer || radix < 2 || radix > 36) return nullptr;
    char tmp[36]{};
    int idx = 0;
    uint32_t uval = 0;
    bool neg = false;
    if (radix == 10 && value < 0) {
        neg = true;
        uval = static_cast<uint32_t>(-static_cast<int64_t>(value));
    } else {
        uval = static_cast<uint32_t>(value);
    }
    do {
        const uint32_t rem = uval % static_cast<uint32_t>(radix);
        tmp[idx++] = static_cast<char>(rem < 10U ? ('0' + rem) : ('a' + (rem - 10U)));
        uval /= static_cast<uint32_t>(radix);
    } while (uval != 0U);
    if (neg) tmp[idx++] = '-';

    int out = 0;
    while (idx > 0) {
        buffer[out++] = tmp[--idx];
    }
    buffer[out] = '\0';
    return buffer;
}

int32_t SCARLETT_MS_ABI HLE_strtol(const char* str, char** endptr, int base) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0;
    }
    errno = 0;
    const long val = std::strtol(str, endptr, base);
    if (errno == ERANGE || val > std::numeric_limits<int32_t>::max()) {
        tl_crt_errno = ERANGE;
        return std::numeric_limits<int32_t>::max();
    }
    if (val < std::numeric_limits<int32_t>::min()) {
        tl_crt_errno = ERANGE;
        return std::numeric_limits<int32_t>::min();
    }
    return static_cast<int32_t>(val);
}

int64_t SCARLETT_MS_ABI HLE_strtoll(const char* str, char** endptr, int base) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0;
    }
    errno = 0;
    const long long val = std::strtoll(str, endptr, base);
    if (errno != 0) tl_crt_errno = errno;
    return static_cast<int64_t>(val);
}

uint32_t SCARLETT_MS_ABI HLE_strtoul(const char* str, char** endptr, int base) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0U;
    }
    errno = 0;
    const unsigned long val = std::strtoul(str, endptr, base);
    if (errno == ERANGE || val > std::numeric_limits<uint32_t>::max()) {
        tl_crt_errno = ERANGE;
        return std::numeric_limits<uint32_t>::max();
    }
    return static_cast<uint32_t>(val);
}

uint64_t SCARLETT_MS_ABI HLE_strtoull(const char* str, char** endptr, int base) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0ULL;
    }
    errno = 0;
    const unsigned long long val = std::strtoull(str, endptr, base);
    if (errno != 0) tl_crt_errno = errno;
    return static_cast<uint64_t>(val);
}

int64_t SCARLETT_MS_ABI HLE__strtoi64(const char* str, char** endptr, int base) noexcept {
    return HLE_strtoll(str, endptr, base);
}

uint64_t SCARLETT_MS_ABI HLE__strtoui64(const char* str, char** endptr, int base) noexcept {
    return HLE_strtoull(str, endptr, base);
}

float SCARLETT_MS_ABI HLE_strtof(const char* str, char** endptr) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0.0f;
    }
    errno = 0;
    const float val = std::strtof(str, endptr);
    if (errno != 0) tl_crt_errno = errno;
    return val;
}

double SCARLETT_MS_ABI HLE_strtod(const char* str, char** endptr) noexcept {
    if (!str) {
        if (endptr) *endptr = nullptr;
        tl_crt_errno = EINVAL;
        return 0.0;
    }
    errno = 0;
    const double val = std::strtod(str, endptr);
    if (errno != 0) tl_crt_errno = errno;
    return val;
}

int SCARLETT_MS_ABI HLE_isalnum(int c) noexcept  { return (c == -1) ? 0 : std::isalnum(c & 0xFF); }
int SCARLETT_MS_ABI HLE_isalpha(int c) noexcept  { return (c == -1) ? 0 : std::isalpha(c & 0xFF); }
int SCARLETT_MS_ABI HLE_isdigit(int c) noexcept  { return (c == -1) ? 0 : std::isdigit(c & 0xFF); }
int SCARLETT_MS_ABI HLE_islower(int c) noexcept  { return (c == -1) ? 0 : std::islower(c & 0xFF); }
int SCARLETT_MS_ABI HLE_isspace(int c) noexcept  { return (c == -1) ? 0 : std::isspace(c & 0xFF); }
int SCARLETT_MS_ABI HLE_isxdigit(int c) noexcept { return (c == -1) ? 0 : std::isxdigit(c & 0xFF); }
int SCARLETT_MS_ABI HLE_tolower(int c) noexcept  { return (c == -1) ? -1 : std::tolower(c & 0xFF); }
int SCARLETT_MS_ABI HLE_toupper(int c) noexcept  { return (c == -1) ? -1 : std::toupper(c & 0xFF); }

size_t SCARLETT_MS_ABI HLE_strcspn(const char* str1, const char* str2) noexcept {
    if (!str1 || !str2) return 0U;
    return std::strcspn(str1, str2);
}

const char* SCARLETT_MS_ABI HLE_strpbrk(const char* str1, const char* str2) noexcept {
    if (!str1 || !str2) return nullptr;
    return std::strpbrk(str1, str2);
}

char* SCARLETT_MS_ABI HLE_strtok(char* str, const char* delim) noexcept {
    static thread_local char* tl_strtok_ctx = nullptr;
    return HLE_strtok_s(str, delim, &tl_strtok_ctx);
}

char* SCARLETT_MS_ABI HLE_strtok_s(char* str, const char* delim, char** context) noexcept {
    if (!delim || !context) return nullptr;
    return ::strtok_r(str, delim, context);
}

char* SCARLETT_MS_ABI HLE_strncat(char* dst, const char* src, size_t count) noexcept {
    if (!dst || !src) return dst;
    return std::strncat(dst, src, count);
}

int SCARLETT_MS_ABI HLE__wcsnicmp(const char16_t* s1, const char16_t* s2, size_t count) noexcept {
    if (count == 0U || s1 == s2) return 0;
    if (!s1) return -1;
    if (!s2) return 1;
    for (size_t i = 0; i < count; ++i) {
        const char16_t c1 = Utf16ToLowerAscii(s1[i]);
        const char16_t c2 = Utf16ToLowerAscii(s2[i]);
        if (c1 != c2) return static_cast<int>(c1) - static_cast<int>(c2);
        if (c1 == u'\0') return 0;
    }
    return 0;
}

int SCARLETT_MS_ABI HLE__wcsicoll(const char16_t* s1, const char16_t* s2) noexcept {
    if (s1 == s2) return 0;
    if (!s1) return -1;
    if (!s2) return 1;
    for (size_t i = 0;; ++i) {
        const char16_t c1 = Utf16ToLowerAscii(s1[i]);
        const char16_t c2 = Utf16ToLowerAscii(s2[i]);
        if (c1 != c2) return static_cast<int>(c1) - static_cast<int>(c2);
        if (c1 == u'\0') return 0;
    }
}

GuestLconv* SCARLETT_MS_ABI HLE_localeconv() noexcept {
    static char s_dot[]   = ".";
    static char s_empty[] = "";
    static GuestLconv s_lconv{
        s_dot,   // decimal_point
        s_empty, // thousands_sep
        s_empty, // grouping
        s_empty, // int_curr_symbol
        s_empty, // currency_symbol
        s_empty, // mon_decimal_point
        s_empty, // mon_thousands_sep
        s_empty, // mon_grouping
        s_empty, // positive_sign
        s_empty, // negative_sign
        CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX,
        CHAR_MAX, CHAR_MAX, CHAR_MAX, CHAR_MAX
    };
    return &s_lconv;
}

float SCARLETT_MS_ABI HLE_nextafterf(float x, float y) noexcept {
    return std::nextafterf(x, y);
}

float SCARLETT_MS_ABI HLE_remainderf(float x, float y) noexcept {
    return std::remainderf(x, y);
}

float SCARLETT_MS_ABI HLE_sinhf(float x) noexcept {
    return std::sinhf(x);
}

int16_t SCARLETT_MS_ABI HLE__dtest(double* px) noexcept {
    if (!px) return 0;
    return ClassifyFp(std::fpclassify(*px));
}

int16_t SCARLETT_MS_ABI HLE__fdtest(float* px) noexcept {
    if (!px) return 0;
    return ClassifyFp(std::fpclassify(*px));
}

int32_t SCARLETT_MS_ABI HLE__fdsign(float x) noexcept {
    return std::signbit(x) ? 0x8000 : 0;
}

// --- Stage 22 Win32 RTL, PSM, String, Loc, WER, ProcessThreads & Directory ---

void SCARLETT_MS_ABI HLE_RtlCaptureContext(void* ContextRecord) noexcept {
    if (!ContextRecord) return;
    std::memset(ContextRecord, 0, 1232U); // Win64 sizeof(CONTEXT)
    auto* words = static_cast<uint64_t*>(ContextRecord);
    words[6]  = 0x0010001FUL; // ContextFlags = CONTEXT_AMD64 | CONTEXT_FULL
    words[19] = reinterpret_cast<uint64_t>(__builtin_frame_address(0)); // Rsp approximation
    words[31] = reinterpret_cast<uint64_t>(__builtin_return_address(0)); // Rip
}

void* SCARLETT_MS_ABI HLE_RtlLookupFunctionEntry(uint64_t, uint64_t* ImageBase, void*) noexcept {
    if (ImageBase) {
        *ImageBase = reinterpret_cast<uint64_t>(scarlett::cpu::HleMsAbi_GetModuleHandleW(nullptr));
    }
    return nullptr;
}

void* SCARLETT_MS_ABI HLE_RtlVirtualUnwind(
    DWORD, uint64_t, uint64_t, void*, void*, void** HandlerData, uint64_t* EstablisherFrame, void*) noexcept {
    if (HandlerData) *HandlerData = nullptr;
    if (EstablisherFrame) *EstablisherFrame = 0ULL;
    return nullptr;
}

namespace {
std::atomic<uint64_t> g_psm_cookie{0x50534D00ULL};
} // namespace

DWORD SCARLETT_MS_ABI HLE_RegisterAppStateChangeNotification(void*, void*, void** Registration) noexcept {
    if (Registration) {
        *Registration = reinterpret_cast<void*>(static_cast<uintptr_t>(g_psm_cookie.fetch_add(8ULL, std::memory_order_relaxed)));
    }
    return 0U;
}

void SCARLETT_MS_ABI HLE_UnregisterAppStateChangeNotification(void*) noexcept {}

DWORD SCARLETT_MS_ABI HLE_RegisterAppConstrainedChangeNotification(void*, void*, void** Registration) noexcept {
    if (Registration) {
        *Registration = reinterpret_cast<void*>(static_cast<uintptr_t>(g_psm_cookie.fetch_add(8ULL, std::memory_order_relaxed)));
    }
    return 0U;
}

void SCARLETT_MS_ABI HLE_UnregisterAppConstrainedChangeNotification(void*) noexcept {}

int SCARLETT_MS_ABI HLE_lstrcmpW(LPCWSTR lpString1, LPCWSTR lpString2) noexcept {
    return scarlett::utf::Cmp16(lpString1, lpString2);
}

int SCARLETT_MS_ABI HLE_GetUserDefaultGeoName(LPWSTR geoName, int geoNameCount) noexcept {
    constexpr char16_t kUs[] = u"US";
    constexpr int kCharsWithNul = 3;
    if (geoNameCount == 0) return kCharsWithNul;
    if (!geoName || geoNameCount < kCharsWithNul) {
        tl_win32_last_error = 122U; // ERROR_INSUFFICIENT_BUFFER
        return 0;
    }
    std::memcpy(geoName, kUs, sizeof(kUs));
    return kCharsWithNul;
}

HRESULT SCARLETT_MS_ABI HLE_WerRegisterFile(LPCWSTR, int, DWORD) noexcept {
    return S_OK;
}

BOOL SCARLETT_MS_ABI HLE_SetProcessPriorityBoost(HANDLE, BOOL) noexcept {
    return TRUE;
}

BOOL SCARLETT_MS_ABI HLE_RemoveDirectoryW(LPCWSTR lpPathName) noexcept {
    if (!lpPathName) {
        tl_win32_last_error = 87U;
        return FALSE;
    }
    const std::string host = TranslateGuestPathUtf8Safe(lpPathName);
    if (::rmdir(host.c_str()) == 0) {
        return TRUE;
    }
    tl_win32_last_error = HostErrnoToWin32(errno);
    return FALSE;
}

// --- Stage 22 VCRUNTIME140 / VCRUNTIME140_1 ---

namespace {
thread_local void* tl_current_exception_ptr = nullptr;
thread_local void* tl_current_exception_ctx = nullptr;
} // namespace

int32_t SCARLETT_MS_ABI HLE___C_specific_handler(void*, void*, void*, void*) noexcept {
    return 1; // ExceptionContinueSearch
}

int32_t SCARLETT_MS_ABI HLE___CxxFrameHandler3(void*, uint64_t, void*, void*) noexcept {
    return 1; // ExceptionContinueSearch
}

int32_t SCARLETT_MS_ABI HLE___CxxFrameHandler4(void*, uint64_t, void*, void*) noexcept {
    return 1; // ExceptionContinueSearch
}

void SCARLETT_MS_ABI HLE___std_exception_copy(const void* from, void* to) noexcept {
    if (!from || !to) return;
    struct StdExceptionData {
        const char* what;
        bool        do_free;
    };
    const auto* src = static_cast<const StdExceptionData*>(from);
    auto* dst       = static_cast<StdExceptionData*>(to);
    dst->what       = nullptr;
    dst->do_free    = false;
    if (src->what) {
        if (src->do_free) {
            const size_t len = std::strlen(src->what);
            char* copy = static_cast<char*>(GuestHeapAlloc(len + 1U));
            if (copy) {
                std::memcpy(copy, src->what, len + 1U);
                dst->what    = copy;
                dst->do_free = true;
            }
        } else {
            dst->what    = src->what;
            dst->do_free = false;
        }
    }
}

void SCARLETT_MS_ABI HLE___std_exception_destroy(void* data) noexcept {
    if (!data) return;
    struct StdExceptionData {
        const char* what;
        bool        do_free;
    };
    auto* d = static_cast<StdExceptionData*>(data);
    if (d->do_free && d->what) {
        GuestHeapFree(const_cast<char*>(d->what));
    }
    d->what    = nullptr;
    d->do_free = false;
}

int SCARLETT_MS_ABI HLE___std_type_info_compare(const void* lhs, const void* rhs) noexcept {
    if (lhs == rhs) return 0;
    if (!lhs) return -1;
    if (!rhs) return 1;
    const char* name_a = static_cast<const char*>(lhs) + 8;
    const char* name_b = static_cast<const char*>(rhs) + 8;
    return std::strcmp(name_a, name_b);
}

[[noreturn]] void SCARLETT_MS_ABI HLE___std_terminate() noexcept {
    std::fprintf(stderr, "[VCRUNTIME140] __std_terminate invoked! Terminating.\n");
    std::fflush(stderr);
    std::_Exit(3);
}

void** SCARLETT_MS_ABI HLE___current_exception() noexcept {
    return &tl_current_exception_ptr;
}

void** SCARLETT_MS_ABI HLE___current_exception_context() noexcept {
    return &tl_current_exception_ctx;
}

void SCARLETT_MS_ABI HLE__CxxThrowException(void* pExceptionObject, void* pThrowInfo) noexcept {
    scarlett::cpu::RecordRecentHleCall("vcruntime140.dll", "_CxxThrowException");
    ULONG_PTR params[3] = {
        0x19930520ULL,
        reinterpret_cast<ULONG_PTR>(pExceptionObject),
        reinterpret_cast<ULONG_PTR>(pThrowInfo)
    };
    scarlett::cpu::HleMsAbi_RaiseException(0xE06D7363U, 1U, 3U, params);
}

void* SCARLETT_MS_ABI HLE___RTDynamicCast(
    void* inptr, int32_t /*VfDelta*/, void* /*SrcType*/, void* /*TargetType*/, int32_t /*isReference*/) noexcept {
    return inptr;
}

int SCARLETT_MS_ABI HLE___intrinsic_setjmp(void* buf) noexcept {
    if (buf) std::memset(buf, 0, 256U);
    return 0;
}

[[noreturn]] void SCARLETT_MS_ABI HLE_longjmp(void*, int value) noexcept {
    std::fprintf(stderr, "[VCRUNTIME140] longjmp(%d) invoked!\n", value);
    std::fflush(stderr);
    std::_Exit(value != 0 ? value : 1);
}

// --- Stage 22 UCRT File / Stdio / Stat ---

namespace {

std::mutex g_stdio_file_mtx;

std::string NormalizeFopenMode(const char* raw_mode) {
    if (!raw_mode) return "rb";
    std::string clean;
    clean.reserve(8);
    for (const char* p = raw_mode; *p != '\0'; ++p) {
        if (*p == 't' || *p == 'c' || *p == 'n' || *p == 'S' || *p == 'R' || *p == 'T' || *p == 'D') {
            continue;
        }
        clean.push_back(*p);
    }
    return clean.empty() ? "rb" : clean;
}

int ScanMsVaList(const char* input, const char* format, const uint64_t* args) noexcept {
    if (!input || !format) return -1;
    const char* s = input;
    const char* f = format;
    size_t arg_idx = 0U;
    int assigned = 0;

    while (*f != '\0') {
        if (std::isspace(static_cast<unsigned char>(*f))) {
            while (*f && std::isspace(static_cast<unsigned char>(*f))) ++f;
            while (*s && std::isspace(static_cast<unsigned char>(*s))) ++s;
            continue;
        }
        if (*f != '%') {
            if (*s != *f) return assigned > 0 ? assigned : ((*s == '\0') ? -1 : assigned);
            ++s;
            ++f;
            continue;
        }
        ++f;
        if (*f == '%') {
            if (*s != '%') return assigned;
            ++s;
            ++f;
            continue;
        }

        bool suppress = false;
        if (*f == '*') {
            suppress = true;
            ++f;
        }
        size_t max_w = SIZE_MAX;
        if (*f >= '0' && *f <= '9') {
            max_w = 0U;
            while (*f >= '0' && *f <= '9') {
                max_w = max_w * 10U + static_cast<size_t>(*f - '0');
                ++f;
            }
        }
        int l_count = 0;
        while (*f == 'l' || *f == 'h') {
            if (*f == 'l') ++l_count;
            ++f;
        }
        const char spec = *f;
        if (spec == '\0') break;
        ++f;

        if (spec == 'n') {
            if (!suppress && args) {
                *reinterpret_cast<int*>(args[arg_idx++]) = static_cast<int>(s - input);
            }
            continue;
        }
        if (spec != 'c') {
            while (*s && std::isspace(static_cast<unsigned char>(*s))) ++s;
        }
        if (*s == '\0') {
            return assigned > 0 ? assigned : -1;
        }

        auto next_ptr = [&]() -> void* {
            return (!suppress && args) ? reinterpret_cast<void*>(args[arg_idx++]) : nullptr;
        };

        if (spec == 'd' || spec == 'i' || spec == 'u' || spec == 'x' || spec == 'X') {
            int base = (spec == 'x' || spec == 'X') ? 16 : ((spec == 'i') ? 0 : 10);
            char tok[128]{};
            size_t len = 0U;
            while (s[len] != '\0' && len + 1U < sizeof(tok) && len < max_w &&
                   !std::isspace(static_cast<unsigned char>(s[len]))) {
                tok[len] = s[len];
                ++len;
            }
            tok[len] = '\0';
            char* endp = nullptr;
            const bool is_signed = (spec == 'd' || spec == 'i');
            if (is_signed) {
                const long long v = std::strtoll(tok, &endp, base);
                if (endp == tok) break;
                s += (endp - tok);
                void* outp = next_ptr();
                if (outp) {
                    if (l_count >= 2) *static_cast<int64_t*>(outp) = static_cast<int64_t>(v);
                    else *static_cast<int32_t*>(outp) = static_cast<int32_t>(v);
                    ++assigned;
                }
            } else {
                const unsigned long long v = std::strtoull(tok, &endp, base);
                if (endp == tok) break;
                s += (endp - tok);
                void* outp = next_ptr();
                if (outp) {
                    if (l_count >= 2) *static_cast<uint64_t*>(outp) = static_cast<uint64_t>(v);
                    else *static_cast<uint32_t*>(outp) = static_cast<uint32_t>(v);
                    ++assigned;
                }
            }
        } else if (spec == 'f' || spec == 'g' || spec == 'e') {
            char* endp = nullptr;
            const double v = std::strtod(s, &endp);
            if (endp == s) break;
            s = endp;
            void* outp = next_ptr();
            if (outp) {
                if (l_count >= 1) *static_cast<double*>(outp) = v;
                else *static_cast<float*>(outp) = static_cast<float>(v);
                ++assigned;
            }
        } else if (spec == 's') {
            char* dst = static_cast<char*>(next_ptr());
            size_t cnt = 0U;
            while (*s != '\0' && !std::isspace(static_cast<unsigned char>(*s)) && cnt < max_w) {
                if (dst) dst[cnt] = *s;
                ++s;
                ++cnt;
            }
            if (cnt == 0U) break;
            if (dst) {
                dst[cnt] = '\0';
                ++assigned;
            }
        } else if (spec == 'c') {
            const size_t n = (max_w == SIZE_MAX) ? 1U : max_w;
            char* dst = static_cast<char*>(next_ptr());
            size_t cnt = 0U;
            while (*s != '\0' && cnt < n) {
                if (dst) dst[cnt] = *s;
                ++s;
                ++cnt;
            }
            if (cnt < n) break;
            if (dst) ++assigned;
        } else {
            break;
        }
    }
    return assigned;
}

} // namespace

std::FILE* SCARLETT_MS_ABI HLE_fopen(const char* filename, const char* mode) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-stdio-l1-1-0.dll", "fopen");
    if (!filename || !mode) {
        tl_crt_errno = EINVAL;
        return nullptr;
    }
    const std::string host = scarlett::xstorage::VirtualVolumeRouter::IsInitialized()
        ? scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8(filename)
        : std::string(filename);
    const std::string norm_mode = NormalizeFopenMode(mode);
    std::FILE* f = std::fopen(host.c_str(), norm_mode.c_str());
    if (!f) tl_crt_errno = errno;
    return f;
}

std::FILE* SCARLETT_MS_ABI HLE__wfopen(const char16_t* filename, const char16_t* mode) noexcept {
    scarlett::cpu::RecordRecentHleCall("api-ms-win-crt-stdio-l1-1-0.dll", "_wfopen");
    if (!filename || !mode) {
        tl_crt_errno = EINVAL;
        return nullptr;
    }
    const std::string host = TranslateGuestPathUtf8Safe(filename);
    const std::string norm_mode = NormalizeFopenMode(utf::ToUtf8(mode).c_str());
    std::FILE* f = std::fopen(host.c_str(), norm_mode.c_str());
    if (!f) tl_crt_errno = errno;
    return f;
}

size_t SCARLETT_MS_ABI HLE_fread(void* buffer, size_t size, size_t count, std::FILE* stream) noexcept {
    if (!buffer || !stream) return 0U;
    return std::fread(buffer, size, count, stream);
}

size_t SCARLETT_MS_ABI HLE_fwrite(const void* buffer, size_t size, size_t count, std::FILE* stream) noexcept {
    if (!buffer || !stream) return 0U;
    return std::fwrite(buffer, size, count, stream);
}

int SCARLETT_MS_ABI HLE_fseek(std::FILE* stream, int32_t offset, int origin) noexcept {
    if (!stream) return -1;
    return ::fseeko(stream, static_cast<off_t>(offset), origin);
}

int SCARLETT_MS_ABI HLE__fseeki64(std::FILE* stream, int64_t offset, int origin) noexcept {
    if (!stream) return -1;
    return ::fseeko(stream, static_cast<off_t>(offset), origin);
}

int32_t SCARLETT_MS_ABI HLE_ftell(std::FILE* stream) noexcept {
    if (!stream) return -1;
    return static_cast<int32_t>(::ftello(stream));
}

int64_t SCARLETT_MS_ABI HLE__ftelli64(std::FILE* stream) noexcept {
    if (!stream) return -1LL;
    return static_cast<int64_t>(::ftello(stream));
}

int SCARLETT_MS_ABI HLE_fgetpos(std::FILE* stream, int64_t* pos) noexcept {
    if (!stream || !pos) return -1;
    const off_t cur = ::ftello(stream);
    if (cur < 0) return -1;
    *pos = static_cast<int64_t>(cur);
    return 0;
}

int SCARLETT_MS_ABI HLE_fsetpos(std::FILE* stream, const int64_t* pos) noexcept {
    if (!stream || !pos) return -1;
    return ::fseeko(stream, static_cast<off_t>(*pos), SEEK_SET);
}

int SCARLETT_MS_ABI HLE_fflush(std::FILE* stream) noexcept {
    return std::fflush(stream);
}

int SCARLETT_MS_ABI HLE_fclose(std::FILE* stream) noexcept {
    if (!stream) return EOF;
    return std::fclose(stream);
}

void SCARLETT_MS_ABI HLE_rewind(std::FILE* stream) noexcept {
    if (stream) std::rewind(stream);
}

int SCARLETT_MS_ABI HLE_setvbuf(std::FILE* stream, char* buffer, int mode, size_t size) noexcept {
    if (!stream) return -1;
    return std::setvbuf(stream, buffer, mode, size);
}

int SCARLETT_MS_ABI HLE_fgetc(std::FILE* stream) noexcept {
    return stream ? std::fgetc(stream) : EOF;
}

int SCARLETT_MS_ABI HLE_fputc(int ch, std::FILE* stream) noexcept {
    return stream ? std::fputc(ch, stream) : EOF;
}

int SCARLETT_MS_ABI HLE_ungetc(int ch, std::FILE* stream) noexcept {
    return stream ? std::ungetc(ch, stream) : EOF;
}

void SCARLETT_MS_ABI HLE__lock_file(std::FILE*) noexcept {
    g_stdio_file_mtx.lock();
}

void SCARLETT_MS_ABI HLE__unlock_file(std::FILE*) noexcept {
    g_stdio_file_mtx.unlock();
}

int SCARLETT_MS_ABI HLE__wstat64(const char16_t* path, GuestStat64* buffer) noexcept {
    if (!path || !buffer) {
        tl_crt_errno = EINVAL;
        return -1;
    }
    const std::string host = TranslateGuestPathUtf8Safe(path);
    struct stat st{};
    if (::stat(host.c_str(), &st) != 0) {
        tl_crt_errno = errno;
        return -1;
    }
    std::memset(buffer, 0, sizeof(GuestStat64));
    buffer->st_dev   = static_cast<uint32_t>(st.st_dev);
    buffer->st_ino   = static_cast<uint16_t>(st.st_ino & 0xFFFFU);
    buffer->st_mode  = S_ISDIR(st.st_mode) ? (0040000U | 0777U) : (0100000U | 0666U);
    buffer->st_nlink = static_cast<int16_t>(st.st_nlink);
    buffer->st_rdev  = static_cast<uint32_t>(st.st_rdev);
    buffer->st_size      = static_cast<int64_t>(st.st_size);
    buffer->st_atime_sec = static_cast<int64_t>(st.st_atim.tv_sec);
    buffer->st_mtime_sec = static_cast<int64_t>(st.st_mtim.tv_sec);
    buffer->st_ctime_sec = static_cast<int64_t>(st.st_ctim.tv_sec);
    return 0;
}

int SCARLETT_MS_ABI HLE_remove(const char* pathname) noexcept {
    if (!pathname) {
        tl_crt_errno = EINVAL;
        return -1;
    }
    const std::string host = scarlett::xstorage::VirtualVolumeRouter::IsInitialized()
        ? scarlett::xstorage::VirtualVolumeRouter::TranslateGuestPathUtf8(pathname)
        : std::string(pathname);
    if (std::remove(host.c_str()) != 0) {
        tl_crt_errno = errno;
        return -1;
    }
    return 0;
}

int SCARLETT_MS_ABI HLE___stdio_common_vsscanf(
    uint64_t, const char* buffer, size_t bufferCount, const char* format, void*, const uint64_t* arglist) noexcept {
    if (!buffer || !format) return -1;
    std::string bounded;
    if (bufferCount != kTruncate && bufferCount < 65536U) {
        bounded.assign(buffer, ::strnlen(buffer, bufferCount));
        return ScanMsVaList(bounded.c_str(), format, arglist);
    }
    return ScanMsVaList(buffer, format, arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vswscanf(
    uint64_t, const char16_t* buffer, size_t bufferCount, const char16_t* format, void*, const uint64_t* arglist) noexcept {
    if (!buffer || !format) return -1;
    std::string b8 = utf::ToUtf8(buffer);
    if (bufferCount != kTruncate && b8.size() > bufferCount) b8.resize(bufferCount);
    const std::string f8 = utf::ToUtf8(format);
    return ScanMsVaList(b8.c_str(), f8.c_str(), arglist);
}

int SCARLETT_MS_ABI HLE___stdio_common_vfwprintf(
    uint64_t, std::FILE* stream, const char16_t* format, void*, const uint64_t* arglist) noexcept {
    char16_t wbuf[2048]{};
    const int n = FormatMsVaList<char16_t>(wbuf, std::size(wbuf), kTruncate, format, arglist);
    if (n > 0) {
        const std::string utf8 = utf::ToUtf8(wbuf);
        std::FILE* target = (stream == stderr) ? stderr : ((stream && stream != stdin && stream != stdout) ? stream : stdout);
        std::fwrite(utf8.data(), 1U, utf8.size(), target);
        std::fflush(target);
    }
    return n;
}

// --- Stage 22 MSVCP140.dll Locale / Facet / Iostream ---

namespace {

struct GuestMsvcpObjectStub {
    void*    vptr_or_refs;
    uint64_t state[8];
};

alignas(16) uint8_t g_classic_locimp_buf[128]{};
struct GuestLocaleWrapper {
    void* _Ptr = g_classic_locimp_buf;
};
GuestLocaleWrapper g_global_locale{};
GuestMsvcpObjectStub g_classic_ctype_facet{};
GuestMsvcpObjectStub g_classic_codecvt_facet{};
std::recursive_mutex g_lockit_mutexes[8];

} // namespace

void* SCARLETT_MS_ABI HLE_MSVCP_Locale_Init(bool /*doInit*/) noexcept {
    return g_global_locale._Ptr;
}

void* SCARLETT_MS_ABI HLE_MSVCP_Locale_Getgloballocale() noexcept {
    return g_global_locale._Ptr;
}

void* SCARLETT_MS_ABI HLE_MSVCP_Locimp_Makeloc(const void*, int, void* ptrimp, const void*) noexcept {
    return ptrimp ? ptrimp : g_classic_locimp_buf;
}

void* SCARLETT_MS_ABI HLE_MSVCP_Locimp_New_Locimp(bool /*transparent*/) noexcept {
    void* mem = GuestHeapAlloc(sizeof(g_classic_locimp_buf));
    if (mem) std::memset(mem, 0, sizeof(g_classic_locimp_buf));
    return mem ? mem : g_classic_locimp_buf;
}

const void* SCARLETT_MS_ABI HLE_MSVCP_Locale_classic() noexcept {
    static GuestLocaleWrapper s_classic{g_classic_locimp_buf};
    return &s_classic;
}

void* SCARLETT_MS_ABI HLE_MSVCP_Locinfo_Ctor(void* self, const char* /*locname*/) noexcept {
    if (self) std::memset(self, 0, 128U);
    return self;
}

void SCARLETT_MS_ABI HLE_MSVCP_Locinfo_Dtor(void* /*self*/) noexcept {}

void* SCARLETT_MS_ABI HLE_MSVCP_Lockit_Ctor(void* self, int kind) noexcept {
    const int idx = (kind >= 0 && kind < 8) ? kind : 0;
    if (self) {
        *static_cast<int*>(self) = idx;
    }
    g_lockit_mutexes[idx].lock();
    return self;
}

void SCARLETT_MS_ABI HLE_MSVCP_Lockit_Dtor(void* self) noexcept {
    const int idx = self ? *static_cast<const int*>(self) : 0;
    g_lockit_mutexes[(idx >= 0 && idx < 8) ? idx : 0].unlock();
}

size_t SCARLETT_MS_ABI HLE_MSVCP_CtypeW_Getcat(const void** pf, const void*) noexcept {
    if (pf) *pf = &g_classic_ctype_facet;
    return 2U; // LC_CTYPE mask
}

size_t SCARLETT_MS_ABI HLE_MSVCP_Codecvt_Getcat(const void** pf, const void*) noexcept {
    if (pf) *pf = &g_classic_codecvt_facet;
    return 2U;
}

void* SCARLETT_MS_ABI HLE_MSVCP_ObjCtor(void* self) noexcept {
    if (self) std::memset(self, 0, 64U);
    return self;
}

void* SCARLETT_MS_ABI HLE_MSVCP_ObjCtorArg1(void* self, void* arg1) noexcept {
    if (self) {
        std::memset(self, 0, 64U);
        static_cast<void**>(self)[1] = arg1;
    }
    return self;
}

void* SCARLETT_MS_ABI HLE_MSVCP_ObjCtorArg2(void* self, void* arg1, int) noexcept {
    return HLE_MSVCP_ObjCtorArg1(self, arg1);
}

void SCARLETT_MS_ABI HLE_MSVCP_ObjDtor(void*) noexcept {}
void SCARLETT_MS_ABI HLE_MSVCP_VoidOp(void*) noexcept {}
void SCARLETT_MS_ABI HLE_MSVCP_IosClear(void* self, int state, bool) noexcept {
    if (self) static_cast<int*>(self)[2] = state;
}
int32_t SCARLETT_MS_ABI HLE_MSVCP_StreambufSputc(void*, char ch) noexcept {
    return static_cast<unsigned char>(ch);
}
int64_t SCARLETT_MS_ABI HLE_MSVCP_StreambufSputn(void*, const char*, int64_t count) noexcept {
    return count;
}
int64_t SCARLETT_MS_ABI HLE_MSVCP_StreambufShowmanyc(void*) noexcept {
    return 0;
}

} // namespace scarlett::kernelx
