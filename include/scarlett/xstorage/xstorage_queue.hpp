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

struct DStorageErrorRecordXbox {
    uint32_t command_type     = 0; // 0 = None, 1 = Request, 2 = Signal, 3 = SetEvent
    HRESULT  hr               = S_OK;
    uint64_t cancellation_tag = 0;
};

class XboxDirectStorageQueue {
public:
    explicit XboxDirectStorageQueue(uint32_t capacity = 2048);
    ~XboxDirectStorageQueue();

    void EnqueueRequest(const DStorageRequestXbox* req);
    void EnqueueSignal(ID3D12Fence* fence, uint64_t value);
    void EnqueueSetEvent(HANDLE event_handle);
    void Submit();
    void CancelRequestsWithTag(uint64_t mask, uint64_t value);
    void WaitForIdle();

    [[nodiscard]] uint32_t GetCapacity() const noexcept { return capacity_; }
    [[nodiscard]] uint64_t GetCompletedRequestCount() const noexcept {
        return completed_requests_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint64_t GetCancelledRequestCount() const noexcept {
        return cancelled_requests_.load(std::memory_order_acquire);
    }
    [[nodiscard]] uint32_t GetErrorCount() const noexcept {
        return error_count_.load(std::memory_order_acquire);
    }
    [[nodiscard]] DStorageErrorRecordXbox RetrieveErrorRecord() noexcept;

private:
    enum class ItemKind : uint8_t {
        Request  = 1,
        Signal   = 2,
        SetEvent = 3
    };

    void WorkerThreadLoop();
    void RecordError(ItemKind kind, HRESULT hr, uint64_t tag = 0) noexcept;
    static bool DecompressGDeflateOrCopy(
        XboxCompressionFormat fmt,
        const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len);
    static bool DecompressBCPackBlockStream(
        XboxCompressionFormat fmt, uint32_t mode,
        const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len);

    struct QueueItem {
        ItemKind            kind            = ItemKind::Request;
        DStorageRequestXbox request{};
        ID3D12Fence*        fence           = nullptr;
        uint64_t            fence_value     = 0;
        HANDLE              event_handle    = nullptr;
    };

    uint32_t                capacity_ = 2048;
    std::mutex              mtx_;
    std::condition_variable cv_;
    std::condition_variable idle_cv_;
    std::deque<QueueItem>   staged_items_;
    std::deque<QueueItem>   submitted_items_;
    bool                    processing_item_ = false;
    std::atomic<bool>       shutdown_{false};
    std::atomic<uint64_t>   completed_requests_{0};
    std::atomic<uint64_t>   cancelled_requests_{0};
    std::atomic<uint32_t>   error_count_{0};
    DStorageErrorRecordXbox last_error_{};
    std::thread             worker_;
};

// DirectStorage-X COM entry point (XCRDAPI.dll!DStorageGetFactory)
HRESULT SCARLETT_MS_ABI HLE_DStorageGetFactory(REFIID riid, void** ppFactory) noexcept;

}