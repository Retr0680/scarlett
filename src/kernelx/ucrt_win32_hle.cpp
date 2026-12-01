#include "scarlett/kernelx/ucrt_win32_hle.hpp"
#include "scarlett/cpu/guest_thread_bridge.hpp"
#include "scarlett/loader/pe_xvc_loader.hpp"
#include <algorithm>
#include <asm/prctl.h>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <fcntl.h>
#include <memory>
#include <mutex>
#include <pthread.h>
#include <random>
#include <sys/mman.h>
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

void SCARLETT_MS_ABI HLE_free(void* ptr) noexcept {
    GuestHeapFree(ptr);
}

void* SCARLETT_MS_ABI HLE_memcpy(void* dst, const void* src, size_t n) noexcept {
    return (dst && src && n > 0U) ? std::memcpy(dst, src, n) : dst;
}

void* SCARLETT_MS_ABI HLE_memmove(void* dst, const void* src, size_t n) noexcept {
    return (dst && src && n > 0U) ? std::memmove(dst, src, n) : dst;
}

void* SCARLETT_MS_ABI HLE_memset(void* dst, int ch, size_t n) noexcept {
    return (dst && n > 0U) ? std::memset(dst, ch, n) : dst;
}

int SCARLETT_MS_ABI HLE_memcmp(const void* a, const void* b, size_t n) noexcept {
    return (n == 0U || a == b) ? 0 : std::memcmp(a, b, n);
}

const void* SCARLETT_MS_ABI HLE_memchr(const void* ptr, int ch, size_t n) noexcept {
    return (ptr && n > 0U) ? std::memchr(ptr, ch, n) : nullptr;
}

size_t SCARLETT_MS_ABI HLE_strlen(const char* s) noexcept {
    return s ? std::strlen(s) : 0U;
}

int SCARLETT_MS_ABI HLE_strcmp(const char* a, const char* b) noexcept {
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
    return std::strcmp(a, b);
}

int SCARLETT_MS_ABI HLE_strncmp(const char* a, const char* b, size_t n) noexcept {
    if (n == 0U || a == b) return 0;
    if (!a || !b) return a ? 1 : -1;
    return std::strncmp(a, b, n);
}

int SCARLETT_MS_ABI HLE__stricmp(const char* a, const char* b) noexcept {
    if (!a || !b) return (a == b) ? 0 : (a ? 1 : -1);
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
    if (!a || !b) return a ? 1 : -1;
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
    return (dst && src) ? std::strcpy(dst, src) : dst;
}

int SCARLETT_MS_ABI HLE_strcpy_s(char* dst, size_t dst_sz, const char* src) noexcept {
    if (!dst || dst_sz == 0U || !src) {
        if (dst && dst_sz > 0U) dst[0] = '\0';
        return 22;
    }
    const size_t slen = std::strlen(src);
    if (slen + 1U > dst_sz) {
        dst[0] = '\0';
        return 34; // ERANGE
    }
    std::memcpy(dst, src, slen + 1U);
    return 0;
}

char* SCARLETT_MS_ABI HLE_strncpy(char* dst, const char* src, size_t n) noexcept {
    return (dst && src) ? std::strncpy(dst, src, n) : dst;
}

int SCARLETT_MS_ABI HLE_strncpy_s(char* dst, size_t dst_sz, const char* src, size_t count) noexcept {
    if (!dst || dst_sz == 0U || (!src && count > 0U)) return 22;
    if (!src || count == 0U) {
        dst[0] = '\0';
        return 0;
    }
    const size_t slen = std::strlen(src);
    size_t copy_len = (count == kTruncate) ? std::min(slen, dst_sz - 1U) : std::min(slen, count);
    if (copy_len + 1U > dst_sz) {
        dst[0] = '\0';
        return 34;
    }
    std::memcpy(dst, src, copy_len);
    dst[copy_len] = '\0';
    return 0;
}

char* SCARLETT_MS_ABI HLE_strcat(char* dst, const char* src) noexcept {
    return (dst && src) ? std::strcat(dst, src) : dst;
}

int SCARLETT_MS_ABI HLE_strcat_s(char* dst, size_t dst_sz, const char* src) noexcept {
    if (!dst || dst_sz == 0U || !src) return 22;
    const size_t dlen = std::strlen(dst);
    const size_t slen = std::strlen(src);
    if (dlen + slen + 1U > dst_sz) {
        dst[0] = '\0';
        return 34;
    }
    std::memcpy(dst + dlen, src, slen + 1U);
    return 0;
}

const char* SCARLETT_MS_ABI HLE_strchr(const char* s, int ch) noexcept {
    return s ? std::strchr(s, ch) : nullptr;
}

const char* SCARLETT_MS_ABI HLE_strrchr(const char* s, int ch) noexcept {
    return s ? std::strrchr(s, ch) : nullptr;
}

const char* SCARLETT_MS_ABI HLE_strstr(const char* haystack, const char* needle) noexcept {
    return (haystack && needle) ? std::strstr(haystack, needle) : nullptr;
}

size_t SCARLETT_MS_ABI HLE_wcslen(const char16_t* s) noexcept {
    return scarlett::utf::Len16(s);
}

int SCARLETT_MS_ABI HLE_wcscmp(const char16_t* a, const char16_t* b) noexcept {
    return scarlett::utf::Cmp16(a, b);
}

char16_t* SCARLETT_MS_ABI HLE_wcsncpy(char16_t* dst, const char16_t* src, size_t n) noexcept {
    if (!dst || !src || n == 0U) return dst;
    size_t i = 0U;
    for (; i < n && src[i] != u'\0'; ++i) dst[i] = src[i];
    for (; i < n; ++i) dst[i] = u'\0';
    return dst;
}

int SCARLETT_MS_ABI HLE_wcscat_s(char16_t* dst, size_t dst_elems, const char16_t* src) noexcept {
    if (!dst || dst_elems == 0U || !src) return 22;
    const size_t dlen = scarlett::utf::Len16(dst);
    const size_t slen = scarlett::utf::Len16(src);
    if (dlen + slen + 1U > dst_elems) {
        dst[0] = u'\0';
        return 34;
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
        std::FILE* target = (stream == stderr) ? stderr : stdout;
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

HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExA(LPCSTR lpLibFileName, HANDLE, DWORD) {
    return scarlett::cpu::HleMsAbi_LoadLibraryA(lpLibFileName);
}

HMODULE SCARLETT_MS_ABI HLE_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE, DWORD) {
    return scarlett::cpu::HleMsAbi_LoadLibraryW(lpLibFileName);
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

void* SCARLETT_MS_ABI HLE_XMemAlloc(SIZE_T dwSize, UINT64 /*dwAllocAttributes*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemAlloc");
    void* p = GuestHeapAlloc(dwSize);
    if (p && dwSize > 0U) std::memset(p, 0, dwSize);
    return p;
}

void SCARLETT_MS_ABI HLE_XMemFree(void* pAddress, UINT64 /*dwAllocAttributes*/) noexcept {
    GuestHeapFree(pAddress);
}

void* SCARLETT_MS_ABI HLE_XMemVirtualAlloc(void* lpAddress, SIZE_T dwSize, DWORD flAllocationType, DWORD flProtect) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemVirtualAlloc");
    if (!lpAddress && dwSize > 0U) {
        void* p = GuestHeapAlloc(dwSize);
        if (p) std::memset(p, 0, dwSize);
        return p;
    }
    return ::VirtualAlloc(lpAddress, dwSize, flAllocationType, flProtect);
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

HRESULT SCARLETT_MS_ABI HLE_XMemAllocatePhysicalPages(
    SIZE_T pageSize,
    SIZE_T numberOfPages,
    ULONG_PTR* pPageArray,
    UINT64 /*dwAllocAttributes*/) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemAllocatePhysicalPages");
    if (numberOfPages == 0U || !pPageArray) return E_INVALIDARG;

    const SIZE_T actual_page_sz = (pageSize == 0U) ? 0x10000U : pageSize;
    if ((actual_page_sz & 0xFFFULL) != 0ULL) return E_INVALIDARG;

    const uint64_t align = (actual_page_sz >= 0x200000U) ? 0x200000ULL : 0x10000ULL;
    const size_t total_bytes = actual_page_sz * numberOfPages;

    const int fd = static_cast<int>(syscall(SYS_memfd_create, "scarlett_xmem_phys", MFD_CLOEXEC));
    if (fd < 0) return E_OUTOFMEMORY;
    if (::ftruncate(fd, static_cast<off_t>(total_bytes)) != 0) {
        ::close(fd);
        return E_OUTOFMEMORY;
    }

    auto grp = std::make_shared<PhysFdGroup>();
    grp->fd          = fd;
    grp->total_bytes = total_bytes;
    grp->active_pages.store(static_cast<uint32_t>(numberOfPages), std::memory_order_relaxed);

    uint64_t base_va = 0ULL;
    {
        std::scoped_lock lock(g_phys_mtx);
        const uint64_t aligned_cur = (g_phys_pool_cursor + align - 1ULL) & ~(align - 1ULL);
        if (aligned_cur + total_bytes > kPhysPagePoolEndVa) {
            ::close(fd);
            return E_OUTOFMEMORY;
        }
        void* mapped = ::mmap(
            reinterpret_cast<void*>(aligned_cur),
            total_bytes,
            PROT_READ | PROT_WRITE,
            MAP_FIXED | MAP_SHARED,
            fd,
            0);
        if (mapped == MAP_FAILED) {
            ::close(fd);
            return E_OUTOFMEMORY;
        }
        std::memset(mapped, 0, total_bytes);
        base_va = aligned_cur;
        g_phys_pool_cursor = aligned_cur + total_bytes;

        for (SIZE_T i = 0; i < numberOfPages; ++i) {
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

HRESULT SCARLETT_MS_ABI HLE_XMemMapPhysicalPages(
    void* pVirtualAddress,
    SIZE_T numberOfPages,
    ULONG pageSize,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemMapPhysicalPages");
    if (!pVirtualAddress || numberOfPages == 0U || !pPageArray) return E_INVALIDARG;
    const size_t fallback_sz = (pageSize == 0U) ? 0x10000U : static_cast<size_t>(pageSize);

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
            MAP_FIXED | MAP_SHARED,
            it->second.group->fd,
            static_cast<off_t>(it->second.offset));
        if (m == MAP_FAILED) {
            return E_FAIL;
        }
        dst_cursor += psz;
    }
    return S_OK;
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
    ULONG /*pageSize*/,
    SIZE_T numberOfPages,
    const ULONG_PTR* pPageArray) noexcept {
    scarlett::cpu::RecordRecentHleCall("xmem.dll", "XMemFreePhysicalPages");
    if (numberOfPages == 0U || !pPageArray) return E_INVALIDARG;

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
        if (pool_va != 0ULL && psz > 0U) {
            ::mmap(reinterpret_cast<void*>(pool_va), psz, PROT_NONE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        }
        if (grp && grp->active_pages.fetch_sub(1U, std::memory_order_acq_rel) == 1U) {
            if (grp->fd >= 0) {
                ::close(grp->fd);
                grp->fd = -1;
            }
        }
    }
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
    if (sizeBytes > 0U) std::memmove(pDst, pSrc, sizeBytes);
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

} // namespace scarlett::kernelx
