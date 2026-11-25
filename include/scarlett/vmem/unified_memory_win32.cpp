#include "scarlett/vmem/unified_memory.hpp"
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <memoryapi.h>
#include <cassert>

namespace scarlett::vmem {

UnifiedMemoryManager::~UnifiedMemoryManager() {
    std::scoped_lock lock(mutex_);
    for (auto& r : vma_list_) {
        if (r.is_mapped) {
            UnmapViewOfFile2(GetCurrentProcess(), reinterpret_cast<void*>(r.base), MEM_PRESERVE_PLACEHOLDER);
        }
    }
    for (auto& [id, alloc] : phys_allocs_) {
        if (alloc.os_section_handle) {
            CloseHandle(static_cast<HANDLE>(alloc.os_section_handle));
        }
    }
    if (arena_base_) {
        VirtualFree(arena_base_, 0, MEM_RELEASE);
    }
}

std::expected<void, MemoryError> UnifiedMemoryManager::Initialize() {
    std::scoped_lock lock(mutex_);

    // Reserve a deterministic 64 GB placeholder arena starting at a clean Gen9-friendly high base
    void* desired_base = reinterpret_cast<void*>(0x0000020000000000ULL);
    arena_base_ = VirtualAlloc2(
        GetCurrentProcess(),
        desired_base,
        kVirtualArenaSize,
        MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
        PAGE_NOACCESS,
        nullptr, 0);

    if (!arena_base_) {
        // Fallback to OS-chosen base if 0x200'0000'0000 is occupied
        arena_base_ = VirtualAlloc2(
            GetCurrentProcess(),
            nullptr,
            kVirtualArenaSize,
            MEM_RESERVE | MEM_RESERVE_PLACEHOLDER,
            PAGE_NOACCESS,
            nullptr, 0);
    }

    if (!arena_base_) {
        return std::unexpected(MemoryError::OutOfVirtualSpace);
    }

    vma_list_.push_back(VirtualRegion{
        .base           = reinterpret_cast<uintptr_t>(arena_base_),
        .size           = kVirtualArenaSize,
        .is_mapped      = false,
        .mapped_phys_id = 0
    });

    return {};
}

std::expected<void*, MemoryError> UnifiedMemoryManager::ReserveVirtualRange(
    void* preferred_addr, size_t size, size_t alignment) {
    std::scoped_lock lock(mutex_);

    if (alignment < kGranularity64K || (alignment & (alignment - 1)) != 0) {
        alignment = kGranularity64K;
    }
    size = (size + kGranularity64K - 1) & ~(kGranularity64K - 1);

    uintptr_t req_base = reinterpret_cast<uintptr_t>(preferred_addr);

    for (auto it = vma_list_.begin(); it != vma_list_.end(); ++it) {
        if (it->is_mapped || it->size < size) continue;

        uintptr_t aligned_start = (it->base + alignment - 1) & ~(alignment - 1);
        if (req_base != 0) {
            if (req_base < it->base || (req_base + size) > (it->base + it->size)) continue;
            aligned_start = req_base;
        }

        if (aligned_start + size > it->base + it->size) continue;

        // Split leading free space if needed
        if (aligned_start > it->base) {
            size_t prefix_len = aligned_start - it->base;
            if (!VirtualFree(reinterpret_cast<void*>(it->base), prefix_len,
                             MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                return std::unexpected(MemoryError::PlaceholderSplitFailed);
            }
            uintptr_t orig_base = it->base;
            it->base = aligned_start;
            it->size -= prefix_len;
            it = vma_list_.insert(it, VirtualRegion{orig_base, prefix_len, false, 0});
            ++it;
        }

        // Split trailing free space if needed
        if (it->size > size) {
            if (!VirtualFree(reinterpret_cast<void*>(it->base), size,
                             MEM_RELEASE | MEM_PRESERVE_PLACEHOLDER)) {
                return std::unexpected(MemoryError::PlaceholderSplitFailed);
            }
            uintptr_t suffix_base = it->base + size;
            size_t suffix_len     = it->size - size;
            it->size = size;
            vma_list_.insert(std::next(it), VirtualRegion{suffix_base, suffix_len, false, 0});
        }

        return reinterpret_cast<void*>(it->base);
    }

    return std::unexpected(MemoryError::OutOfVirtualSpace);
}

std::expected<uint64_t, MemoryError> UnifiedMemoryManager::AllocatePhysicalPages(
    size_t size, size_t alignment, uint32_t /*flags*/) {
    std::scoped_lock lock(mutex_);

    size = (size + kGranularity64K - 1) & ~(kGranularity64K - 1);

    HANDLE section = CreateFileMapping2(
        INVALID_HANDLE_VALUE,
        nullptr,
        FILE_MAP_ALL_ACCESS,
        PAGE_READWRITE,
        SEC_COMMIT,
        size,
        nullptr,
        nullptr, 0);

    if (!section) {
        return std::unexpected(MemoryError::OutOfPhysicalMemory);
    }

    uint64_t id = next_phys_id_++;
    phys_allocs_.emplace(id, PhysicalAllocation{
        .phys_handle       = id,
        .size_bytes        = size,
        .alignment         = static_cast<uint32_t>(alignment),
        .os_section_handle = section
    });

    return id;
}

std::expected<void*, MemoryError> UnifiedMemoryManager::MapVirtualPages(
    void* virtual_addr, size_t size, uint64_t phys_handle, uint64_t phys_offset, uint32_t page_flags) {
    std::scoped_lock lock(mutex_);

    auto phys_it = phys_allocs_.find(phys_handle);
    if (phys_it == phys_allocs_.end()) {
        return std::unexpected(MemoryError::InvalidHandle);
    }

    uintptr_t target_va = reinterpret_cast<uintptr_t>(virtual_addr);
    for (auto& r : vma_list_) {
        if (r.base == target_va && r.size == size && !r.is_mapped) {
            ULONG prot = PAGE_READWRITE;
            if (page_flags & kPageReadOnly) prot = PAGE_READONLY;
            else if (page_flags & kPageExecuteRead) prot = PAGE_EXECUTE_READ;

            void* mapped = MapViewOfFile3(
                 static_cast<HANDLE>(phys_it->second.os_section_handle),
                GetCurrentProcess(),
                virtual_addr,
                phys_offset,
                size,
                MEM_REPLACE_PLACEHOLDER,
                prot,
                nullptr, 0);

            if (!mapped) {
                return std::unexpected(MemoryError::MapViewFailed);
            }

            r.is_mapped      = true;
            r.mapped_phys_id = phys_handle;
            return mapped;
        }
    }

    return std::unexpected(MemoryError::MapViewFailed);
}

std::expected<void, MemoryError> UnifiedMemoryManager::UnmapVirtualPages(void* virtual_addr, size_t size) {
    std::scoped_lock lock(mutex_);
    uintptr_t target_va = reinterpret_cast<uintptr_t>(virtual_addr);

    for (auto& r : vma_list_) {
        if (r.base == target_va && r.size == size && r.is_mapped) {
            if (!UnmapViewOfFile2(GetCurrentProcess(), virtual_addr, MEM_PRESERVE_PLACEHOLDER)) {
                return std::unexpected(MemoryError::MapViewFailed);
            }
            r.is_mapped      = false;
            r.mapped_phys_id = 0;
            return {};
        }
    }
    return std::unexpected(MemoryError::InvalidHandle);
}

}