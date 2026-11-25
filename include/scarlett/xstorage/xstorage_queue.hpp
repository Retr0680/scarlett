#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d12.h>
#include <cstdint>
#include <filesystem>
#include <vector>
#include <deque>
#include <mutex>
#include <thread>
#include <condition_variable>
#include <atomic>

namespace scarlett::xstorage {

enum class XboxCompressionFormat : uint8_t {
    None     = 0x00,
    Zlib     = 0x01,
    GDeflate = 0x02,
    BCPack_BC1 = 0x81,
    BCPack_BC3 = 0x83,
    BCPack_BC4 = 0x84,
    BCPack_BC5 = 0x85,
    BCPack_BC6H = 0x86,
    BCPack_BC7 = 0x87
};

// Clean-room layout of Xbox DirectStorage Request (IDStorageQueueX::EnqueueRequest)
struct DStorageRequestXbox {
    uint32_t              options_flags;      // Bit [7:0] = XboxCompressionFormat, Bit [8] = MemorySource
    uint32_t              bcpack_mode;        // Sub-mode / mip dimensions for BCPack transposer
    HANDLE                file_handle;        // Underlying Win32/XVC file handle (if file source)
    const void*           memory_source;      // Source buffer (if in-memory decompression)
    uint64_t              file_offset;        // Byte offset in file
    uint32_t              compressed_size;    // Size on disk
    uint32_t              uncompressed_size;  // Output size in MEM_GRAPHICS
    void*                 destination_va;     // Unified MEM_GRAPHICS destination pointer
    uint64_t              cancellation_tag;   // Used by CancelRequestsWithTag
};
static_assert(sizeof(DStorageRequestXbox) == 56, "DStorageRequestXbox ABI layout mismatch");

class XboxDirectStorageQueue {
public:
    explicit XboxDirectStorageQueue(uint32_t capacity = 2048);
    ~XboxDirectStorageQueue();

    void EnqueueRequest(const DStorageRequestXbox* req);
    void EnqueueSignal(ID3D12Fence* fence, uint64_t value);
    void Submit();
    void CancelRequestsWithTag(uint64_t mask, uint64_t value);

private:
    void WorkerThreadLoop();
    static bool DecompressGDeflateOrCopy(
        const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len);
    static bool DecompressBCPackBlockStream(
        XboxCompressionFormat fmt, uint32_t mode,
        const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len);

    struct QueueItem {
        bool                is_fence_signal = false;
        DStorageRequestXbox request{};
        ID3D12Fence*        fence           = nullptr;
        uint64_t            fence_value     = 0;
    };

    std::mutex              mtx_;
    std::condition_variable cv_;
    std::deque<QueueItem>   staged_items_;
    std::deque<QueueItem>   submitted_items_;
    std::atomic<bool>       shutdown_{false};
    std::thread             worker_;
};

}