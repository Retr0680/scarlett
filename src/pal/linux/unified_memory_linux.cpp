#include "scarlett/vmem/unified_memory.hpp"
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#include <fcntl.h>
#include <cstdio>
#include <cstring>
#include <cerrno>

namespace scarlett::vmem {

UnifiedMemoryManager::~UnifiedMemoryManager() {
    std::scoped_lock lock(mutex_);
    for (auto& r : vma_list_) {
        if (r.is_mapped) {
            munmap(reinterpret_cast<void*>(r.base), r.size);
        }
    }
    for (auto& [id, alloc] : phys_allocs_) {
        if (alloc.os_section_handle) {
            close(reinterpret_cast<intptr_t>(alloc.os_section_handle));
        }
    }
    if (arena_base_) {
        munmap(arena_base_, kVirtualArenaSize);
    }
}

std::expected<void, MemoryError> UnifiedMemoryManager::Initialize() {
    std::scoped_lock lock(mutex_);

    // Reserve a contiguous, private 64 GB virtual address space on Linux
    void* desired_base = reinterpret_cast<void*>(0x0000020000000000ULL);
    arena_base_ = mmap(
        desired_base,
        kVirtualArenaSize,
        PROT_NONE,
        MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
        -1, 0);

    if (arena_base_ == MAP_FAILED) {
        std::fprintf(stderr, "[VMEM] Failed to reserve 64 GB virtual arena base: %s\n", std::strerror(errno));
        return std::unexpected(MemoryError::OutOfVirtualSpace);
    }

    vma_list_.push_back(VirtualRegion{
        .base           = reinterpret_cast<uintptr_t>(arena_base_),
        .size           = kVirtualArenaSize,
        .is_mapped      = false,
        .mapped_phys_id = 0
    });

    std::fprintf(stdout, "[VMEM] Linux Unified Memory Manager initialized. Arena base: 0x%p\n", arena_base_);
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
            uintptr_t orig_base = it->base;
            it->base = aligned_start;
            it->size -= prefix_len;
            it = vma_list_.insert(it, VirtualRegion{orig_base, prefix_len, false, 0});
            ++it;
        }

        // Split trailing free space if needed
        if (it->size > size) {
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

    // Create an anonymous, in-memory file descriptor via memfd_create
    int mem_fd = syscall(SYS_memfd_create, "scarlett_graphics_mem", MFD_CLOEXEC);
    if (mem_fd < 0) {
        std::fprintf(stderr, "[VMEM] memfd_create failed: %s\n", std::strerror(errno));
        return std::unexpected(MemoryError::OutOfPhysicalMemory);
    }

    // Truncate file descriptor to allocate physical pages immediately
    if (ftruncate(mem_fd, size) < 0) {
        close(mem_fd);
        return std::unexpected(MemoryError::OutOfPhysicalMemory);
    }

    uint64_t id = next_phys_id_++;
    phys_allocs_.emplace(id, PhysicalAllocation{
        .phys_handle       = id,
        .size_bytes        = size,
        .alignment         = static_cast<uint32_t>(alignment),
        .os_section_handle = reinterpret_cast<void*>(static_cast<intptr_t>(mem_fd))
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
            int prot = PROT_READ | PROT_WRITE;
            if (page_flags & kPageReadOnly) prot = PROT_READ;
            else if (page_flags & kPageExecuteRead) prot = PROT_READ | PROT_EXEC;

            // Perform physical-to-virtual aliasing map
            int mem_fd = static_cast<int>(reinterpret_cast<intptr_t>(phys_it->second.os_section_handle));
            void* mapped = mmap(
                virtual_addr,
                size,
                prot,
                MAP_FIXED | MAP_SHARED | MAP_NORESERVE,
                mem_fd,
                phys_offset);

            if (mapped == MAP_FAILED) {
                std::fprintf(stderr, "[VMEM] Physical map failed: %s\n", std::strerror(errno));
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
            // Remap the virtual region to PROT_NONE to restore original reserved boundaries
            void* remapped = mmap(
                virtual_addr,
                size,
                PROT_NONE,
                MAP_FIXED | MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE,
                -1, 0);

            if (remapped == MAP_FAILED) {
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