#pragma once
#include <cstdint>
#include <cstddef>
#include <expected>
#include <mutex>
#include <unordered_map>
#include <vector>

namespace scarlett::vmem {

enum class MemoryError : uint32_t {
    OutOfPhysicalMemory,
    OutOfVirtualSpace,
    InvalidAlignment,
    PlaceholderSplitFailed,
    MapViewFailed,
    InvalidHandle
};

// Matches Xbox Game Core XMem / VirtualAllocEx page flags
enum PageFlags : uint32_t {
    kPageReadOnly       = 1 << 0,
    kPageReadWrite      = 1 << 1,
    kPageExecuteRead    = 1 << 2,
    kPageGraphics       = 1 << 3, // MEM_GRAPHICS: Coherent CPU+GPU visibility
    kPageLarge64K       = 1 << 4,
    kPageHuge4M         = 1 << 5,
};

struct PhysicalAllocation {
    uint64_t phys_handle;      // Offset into our backing section or OS section handle
    size_t   size_bytes;
    uint32_t alignment;
    void*    os_section_handle;
};

class UnifiedMemoryManager {
public:
    static constexpr size_t kTotalPhysicalPoolSize = 16ULL * 1024 * 1024 * 1024; // 16 GB Scarlett Pool
    static constexpr size_t kVirtualArenaSize      = 64ULL * 1024 * 1024 * 1024; // 64 GB Guest VA Space
    static constexpr size_t kGranularity64K        = 64ULL * 1024;
    static constexpr size_t kGranularity4M         = 4ULL * 1024 * 1024;

    UnifiedMemoryManager() = default;
    ~UnifiedMemoryManager();

    UnifiedMemoryManager(const UnifiedMemoryManager&) = delete;
    UnifiedMemoryManager& operator=(const UnifiedMemoryManager&) = delete;

    std::expected<void, MemoryError> Initialize();

    // Reserves a virtual range inside the 64 GB placeholder arena
    std::expected<void*, MemoryError> ReserveVirtualRange(
        void* preferred_addr, size_t size, size_t alignment);

    // Allocates backing physical pages (emulates XMemAllocatePhysicalPages / AllocateTitlePhysicalPages)
    std::expected<uint64_t, MemoryError> AllocatePhysicalPages(
        size_t size, size_t alignment, uint32_t flags);

    // Maps physical pages into a reserved virtual placeholder (supports N:1 aliasing & ring wrap-around)
    std::expected<void*, MemoryError> MapVirtualPages(
        void* virtual_addr, size_t size, uint64_t phys_handle, uint64_t phys_offset, uint32_t page_flags);

    std::expected<void, MemoryError> UnmapVirtualPages(void* virtual_addr, size_t size);

    [[nodiscard]] void* GetArenaBase() const noexcept { return arena_base_; }

private:
    void*    arena_base_ = nullptr;
    std::mutex mutex_;
    uint64_t next_phys_id_ = 1;

    struct VirtualRegion {
        uintptr_t base;
        size_t    size;
        bool      is_mapped;
        uint64_t  mapped_phys_id;
    };

    std::vector<VirtualRegion> vma_list_;
    std::unordered_map<uint64_t, PhysicalAllocation> phys_allocs_;
};

}