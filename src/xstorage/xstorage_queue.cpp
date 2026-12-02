#include "scarlett/xstorage/xstorage_queue.hpp"
#include "scarlett/kernelx/sync_primitives.hpp"
#include <algorithm>
#include <array>
#include <atomic>
#include <utility>
#include <cstdio>
#include <cstring>

#if defined(SCARLETT_HAS_ZLIB)
#include <zlib.h>
#endif

namespace scarlett::xstorage {

XboxDirectStorageQueue::XboxDirectStorageQueue(uint32_t capacity)
    : capacity_(capacity > 0 ? capacity : 1) {
    worker_ = std::thread(&XboxDirectStorageQueue::WorkerThreadLoop, this);
}

XboxDirectStorageQueue::~XboxDirectStorageQueue() {
    shutdown_.store(true, std::memory_order_release);
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void XboxDirectStorageQueue::EnqueueRequest(const DStorageRequestXbox* req) {
    if (!req) {
        RecordError(ItemKind::Request, E_INVALIDARG, 0);
        return;
    }
    bool auto_submit = false;
    {
        std::scoped_lock lock(mtx_);
        staged_items_.push_back(QueueItem{
            .kind    = ItemKind::Request,
            .request = *req
        });
        if (staged_items_.size() >= capacity_) {
            while (!staged_items_.empty()) {
                submitted_items_.push_back(std::move(staged_items_.front()));
                staged_items_.pop_front();
            }
            auto_submit = true;
        }
    }
    if (auto_submit) {
        cv_.notify_one();
    }
}

void XboxDirectStorageQueue::EnqueueSignal(ID3D12Fence* fence, uint64_t value) {
    if (!fence) {
        RecordError(ItemKind::Signal, E_INVALIDARG, 0);
        return;
    }
    std::scoped_lock lock(mtx_);
    staged_items_.push_back(QueueItem{
        .kind        = ItemKind::Signal,
        .fence       = fence,
        .fence_value = value
    });
}

void XboxDirectStorageQueue::EnqueueSetEvent(HANDLE event_handle) {
    if (!event_handle || event_handle == INVALID_HANDLE_VALUE) {
        RecordError(ItemKind::SetEvent, E_HANDLE, 0);
        return;
    }
    std::scoped_lock lock(mtx_);
    staged_items_.push_back(QueueItem{
        .kind         = ItemKind::SetEvent,
        .event_handle = event_handle
    });
}

void XboxDirectStorageQueue::Submit() {
    bool has_work = false;
    {
        std::scoped_lock lock(mtx_);
        while (!staged_items_.empty()) {
            submitted_items_.push_back(std::move(staged_items_.front()));
            staged_items_.pop_front();
            has_work = true;
        }
    }
    if (has_work) {
        cv_.notify_one();
    }
}

void XboxDirectStorageQueue::CancelRequestsWithTag(uint64_t mask, uint64_t value) {
    std::scoped_lock lock(mtx_);
    auto filter = [mask, value](const QueueItem& item) {
        return item.kind == ItemKind::Request && ((item.request.cancellation_tag & mask) == value);
    };
    const size_t removed_staged = std::erase_if(staged_items_, filter);
    const size_t removed_sub    = std::erase_if(submitted_items_, filter);
    cancelled_requests_.fetch_add(removed_staged + removed_sub, std::memory_order_relaxed);
}

void XboxDirectStorageQueue::WaitForIdle() {
    std::unique_lock lock(mtx_);
    idle_cv_.wait(lock, [&] {
        return submitted_items_.empty() && !processing_item_;
    });
}

DStorageErrorRecordXbox XboxDirectStorageQueue::RetrieveErrorRecord() noexcept {
    std::scoped_lock lock(mtx_);
    DStorageErrorRecordXbox rec = last_error_;
    last_error_ = DStorageErrorRecordXbox{};
    return rec;
}

void XboxDirectStorageQueue::RecordError(ItemKind kind, HRESULT hr, uint64_t tag) noexcept {
    std::scoped_lock lock(mtx_);
    last_error_ = DStorageErrorRecordXbox{
        .command_type     = static_cast<uint32_t>(kind),
        .hr               = hr,
        .cancellation_tag = tag
    };
    error_count_.fetch_add(1, std::memory_order_relaxed);
}

bool XboxDirectStorageQueue::DecompressBCPackBlockStream(
    XboxCompressionFormat fmt, uint32_t /*mode*/,
    const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len) {
    if (!src || !dst) return false;

    // BC1/BC4 use 8-byte blocks (4-byte endpoints + 4-byte indices)
    // BC3/BC5/BC6H/BC7 use 16-byte blocks (8-byte mode/endpoints + 8-byte indices)
    const size_t block_size = (fmt == XboxCompressionFormat::BCPack_BC1 ||
                               fmt == XboxCompressionFormat::BCPack_BC4) ? 8 : 16;
    const size_t num_blocks = dst_len / block_size;
    if (num_blocks == 0) return dst_len == 0;

    // Bypass/uncompressed BCPack container: re-interleave split endpoint and selector planes
    if (src_len == dst_len) {
        const size_t half_block = block_size / 2;
        const uint8_t* endpoint_plane = src;
        const uint8_t* selector_plane = src + (num_blocks * half_block);

        for (size_t b = 0; b < num_blocks; ++b) {
            std::memcpy(dst + b * block_size,              endpoint_plane + b * half_block, half_block);
            std::memcpy(dst + b * block_size + half_block, selector_plane + b * half_block, half_block);
        }
        return true;
    }

    return false;
}

bool XboxDirectStorageQueue::DecompressGDeflateOrCopy(
    XboxCompressionFormat fmt,
    const uint8_t* src, uint32_t src_len, uint8_t* dst, uint32_t dst_len) {
    if (!src || !dst || dst_len == 0 || src_len == 0) return false;

#if defined(SCARLETT_HAS_ZLIB)
    if (fmt == XboxCompressionFormat::Zlib) {
        uLongf out_len = static_cast<uLongf>(dst_len);
        const int zres = ::uncompress(dst, &out_len, src, static_cast<uLong>(src_len));
        if (zres == Z_OK && out_len == dst_len) {
            return true;
        }
        if (src_len == dst_len) {
            std::memcpy(dst, src, dst_len);
            return true;
        }
        return false;
    }

    if (fmt == XboxCompressionFormat::GDeflate && src_len >= 8) {
        const bool has_magic = (src[0] == 0xFB && src[1] == 0x04) || (src[0] == 0x04 && src[1] == 0xFB);
        if (has_magic) {
            const uint16_t num_tiles = static_cast<uint16_t>(src[2]) |
                                       (static_cast<uint16_t>(src[3]) << 8);
            const size_t header_bytes = 8 + static_cast<size_t>(num_tiles) * sizeof(uint32_t);
            if (num_tiles == 0 || src_len < header_bytes) {
                return false;
            }
            const auto* tile_sizes = reinterpret_cast<const uint32_t*>(src + 8);
            size_t src_cursor = header_bytes;
            size_t dst_cursor = 0;
            for (uint16_t t = 0; t < num_tiles; ++t) {
                const uint32_t tile_comp_len = tile_sizes[t];
                if (src_cursor + tile_comp_len > src_len || dst_cursor >= dst_len) {
                    return false;
                }
                z_stream strm{};
                if (inflateInit2(&strm, -MAX_WBITS) != Z_OK) {
                    return false;
                }
                strm.next_in   = const_cast<Bytef*>(src + src_cursor);
                strm.avail_in  = tile_comp_len;
                strm.next_out  = dst + dst_cursor;
                strm.avail_out = static_cast<uInt>(dst_len - dst_cursor);
                const int rc = inflate(&strm, Z_FINISH);
                const size_t produced = (dst_len - dst_cursor) - strm.avail_out;
                inflateEnd(&strm);
                if (rc != Z_STREAM_END && rc != Z_OK) {
                    return false;
                }
                src_cursor += tile_comp_len;
                dst_cursor += produced;
            }
            return dst_cursor == dst_len;
        }
    }
#else
    (void)fmt;
#endif

    if (src_len == dst_len) {
        std::memcpy(dst, src, dst_len);
        return true;
    }
    return false;
}

void XboxDirectStorageQueue::WorkerThreadLoop() {
    std::vector<uint8_t> io_scratch;

    while (true) {
        QueueItem item{};
        {
            std::unique_lock lock(mtx_);
            cv_.wait(lock, [&] {
                return !submitted_items_.empty() || shutdown_.load(std::memory_order_relaxed);
            });
            if (shutdown_.load(std::memory_order_relaxed) && submitted_items_.empty()) {
                break;
            }
            item = std::move(submitted_items_.front());
            submitted_items_.pop_front();
            processing_item_ = true;
        }

        if (item.kind == ItemKind::Signal) {
            if (item.fence) {
                item.fence->Signal(item.fence_value);
            }
        } else if (item.kind == ItemKind::SetEvent) {
            if (item.event_handle && item.event_handle != INVALID_HANDLE_VALUE) {
                if (!scarlett::kernelx::HLE_SetEvent(item.event_handle)) {
                    SetEvent(item.event_handle);
                }
            }
        } else {
            const auto& req = item.request;
            const bool is_memory_source = (req.options_flags & 0x100U) != 0;
            const auto fmt = static_cast<XboxCompressionFormat>(req.options_flags & 0xFFU);
            const uint32_t expected_src_size = (req.compressed_size > 0)
                                             ? req.compressed_size
                                             : req.uncompressed_size;

            bool ok = true;
            HRESULT err_hr = S_OK;

            if (!req.destination_va || req.uncompressed_size == 0) {
                ok = false;
                err_hr = E_INVALIDARG;
            }

            const uint8_t* src_ptr = nullptr;
            if (ok) {
                if (is_memory_source) {
                    if (!req.memory_source) {
                        ok = false;
                        err_hr = E_INVALIDARG;
                    } else {
                        src_ptr = static_cast<const uint8_t*>(req.memory_source);
                    }
                } else {
                    if (!req.file_handle || req.file_handle == INVALID_HANDLE_VALUE) {
                        ok = false;
                        err_hr = E_HANDLE;
                    } else {
                        if (io_scratch.size() < expected_src_size) {
                            io_scratch.resize(expected_src_size);
                        }
                        uint32_t total_read = 0;
                        while (total_read < expected_src_size) {
                            const uint64_t cur_offset = req.file_offset + total_read;
                            OVERLAPPED ov{};
                            ov.Offset     = static_cast<DWORD>(cur_offset & 0xFFFFFFFFULL);
                            ov.OffsetHigh = static_cast<DWORD>(cur_offset >> 32);

                            DWORD chunk_read = 0;
                            if (!ReadFile(req.file_handle,
                                          io_scratch.data() + total_read,
                                          expected_src_size - total_read,
                                          &chunk_read,
                                          &ov) ||
                                chunk_read == 0) {
                                ok = false;
                                err_hr = E_FAIL;
                                break;
                            }
                            total_read += chunk_read;
                        }
                        if (ok) {
                            src_ptr = io_scratch.data();
                        }
                    }
                }
            }

            if (ok) {
                auto* dst_ptr = static_cast<uint8_t*>(req.destination_va);
                if (fmt == XboxCompressionFormat::None) {
                    if (expected_src_size < req.uncompressed_size) {
                        ok = false;
                        err_hr = E_INVALIDARG;
                    } else {
                        std::memcpy(dst_ptr, src_ptr, req.uncompressed_size);
                    }
                } else if (static_cast<uint8_t>(fmt) >= 0x80U) {
                    if (!DecompressBCPackBlockStream(
                            fmt, req.bcpack_mode, src_ptr, expected_src_size, dst_ptr, req.uncompressed_size)) {
                        ok = false;
                        err_hr = E_FAIL;
                    }
                } else {
                    if (!DecompressGDeflateOrCopy(
                            fmt, src_ptr, expected_src_size, dst_ptr, req.uncompressed_size)) {
                        ok = false;
                        err_hr = E_FAIL;
                    }
                }
            }

            if (ok) {
                completed_requests_.fetch_add(1, std::memory_order_relaxed);
            } else {
                RecordError(ItemKind::Request, err_hr, req.cancellation_tag);
            }
        }

        {
            std::scoped_lock lock(mtx_);
            processing_item_ = false;
        }
        idle_cv_.notify_all();
    }
}

namespace {

struct DStorageFactoryImpl;
struct DStorageFactoryVtbl {
    HRESULT (SCARLETT_MS_ABI *QueryInterface)(DStorageFactoryImpl* This, REFIID riid, void** ppvObject);
    ULONG   (SCARLETT_MS_ABI *AddRef)(DStorageFactoryImpl* This);
    ULONG   (SCARLETT_MS_ABI *Release)(DStorageFactoryImpl* This);
    HRESULT (SCARLETT_MS_ABI *CreateQueue)(DStorageFactoryImpl* This, const void* pDesc, REFIID riid, void** ppv);
    HRESULT (SCARLETT_MS_ABI *OpenFile)(DStorageFactoryImpl* This, LPCWSTR path, REFIID riid, void** ppv);
    HRESULT (SCARLETT_MS_ABI *CreateStatusArray)(DStorageFactoryImpl* This, uint32_t capacity, const char* name, REFIID riid, void** ppv);
    HRESULT (SCARLETT_MS_ABI *SetStagingBufferSize)(DStorageFactoryImpl* This, uint32_t size);
};

struct DStorageFactoryImpl {
    const DStorageFactoryVtbl* vtbl = nullptr;
    std::atomic<ULONG>         ref_count{1};
};

struct DStorageQueueComImpl;
struct DStorageQueueComVtbl {
    HRESULT (SCARLETT_MS_ABI *QueryInterface)(DStorageQueueComImpl* This, REFIID riid, void** ppvObject);
    ULONG   (SCARLETT_MS_ABI *AddRef)(DStorageQueueComImpl* This);
    ULONG   (SCARLETT_MS_ABI *Release)(DStorageQueueComImpl* This);
    void    (SCARLETT_MS_ABI *EnqueueRequest)(DStorageQueueComImpl* This, const DStorageRequestXbox* pRequest);
    void    (SCARLETT_MS_ABI *EnqueueStatus)(DStorageQueueComImpl* This, void* pStatusArray, uint32_t index);
    void    (SCARLETT_MS_ABI *EnqueueSignal)(DStorageQueueComImpl* This, ID3D12Fence* fence, uint64_t value);
    void    (SCARLETT_MS_ABI *EnqueueSetEvent)(DStorageQueueComImpl* This, HANDLE handle);
    void    (SCARLETT_MS_ABI *Submit)(DStorageQueueComImpl* This);
    void    (SCARLETT_MS_ABI *CancelRequestsWithTag)(DStorageQueueComImpl* This, uint64_t mask, uint64_t value);
    void    (SCARLETT_MS_ABI *Close)(DStorageQueueComImpl* This);
    void    (SCARLETT_MS_ABI *RetrieveErrorRecord)(DStorageQueueComImpl* This, DStorageErrorRecordXbox* pErrorRecord);
};

struct DStorageQueueComImpl {
    const DStorageQueueComVtbl* vtbl = nullptr;
    std::atomic<ULONG>          ref_count{1};
    XboxDirectStorageQueue*     queue = nullptr;
};

HRESULT SCARLETT_MS_ABI DsQ_QueryInterface(DStorageQueueComImpl* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1U, std::memory_order_relaxed);
    return S_OK;
}
ULONG SCARLETT_MS_ABI DsQ_AddRef(DStorageQueueComImpl* This) {
    return This ? (This->ref_count.fetch_add(1U, std::memory_order_relaxed) + 1U) : 0U;
}
ULONG SCARLETT_MS_ABI DsQ_Release(DStorageQueueComImpl* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1U, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) {
        delete This->queue;
        delete This;
    }
    return rem;
}
void SCARLETT_MS_ABI DsQ_EnqueueRequest(DStorageQueueComImpl* This, const DStorageRequestXbox* req) {
    if (This && This->queue) This->queue->EnqueueRequest(req);
}
void SCARLETT_MS_ABI DsQ_EnqueueStatus(DStorageQueueComImpl*, void*, uint32_t) {}
void SCARLETT_MS_ABI DsQ_EnqueueSignal(DStorageQueueComImpl* This, ID3D12Fence* fence, uint64_t value) {
    if (This && This->queue) This->queue->EnqueueSignal(fence, value);
}
void SCARLETT_MS_ABI DsQ_EnqueueSetEvent(DStorageQueueComImpl* This, HANDLE evt) {
    if (This && This->queue) This->queue->EnqueueSetEvent(evt);
}
void SCARLETT_MS_ABI DsQ_Submit(DStorageQueueComImpl* This) {
    if (This && This->queue) This->queue->Submit();
}
void SCARLETT_MS_ABI DsQ_Cancel(DStorageQueueComImpl* This, uint64_t mask, uint64_t val) {
    if (This && This->queue) This->queue->CancelRequestsWithTag(mask, val);
}
void SCARLETT_MS_ABI DsQ_Close(DStorageQueueComImpl* This) {
    if (This && This->queue) This->queue->WaitForIdle();
}
void SCARLETT_MS_ABI DsQ_RetrieveError(DStorageQueueComImpl* This, DStorageErrorRecordXbox* out) {
    if (This && This->queue && out) *out = This->queue->RetrieveErrorRecord();
}

const DStorageQueueComVtbl kDsQueueVtbl = {
    &DsQ_QueryInterface,
    &DsQ_AddRef,
    &DsQ_Release,
    &DsQ_EnqueueRequest,
    &DsQ_EnqueueStatus,
    &DsQ_EnqueueSignal,
    &DsQ_EnqueueSetEvent,
    &DsQ_Submit,
    &DsQ_Cancel,
    &DsQ_Close,
    &DsQ_RetrieveError
};

HRESULT SCARLETT_MS_ABI DsF_QueryInterface(DStorageFactoryImpl* This, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    if (!This) return E_INVALIDARG;
    *ppv = This;
    This->ref_count.fetch_add(1U, std::memory_order_relaxed);
    return S_OK;
}
ULONG SCARLETT_MS_ABI DsF_AddRef(DStorageFactoryImpl* This) {
    return This ? (This->ref_count.fetch_add(1U, std::memory_order_relaxed) + 1U) : 0U;
}
ULONG SCARLETT_MS_ABI DsF_Release(DStorageFactoryImpl* This) {
    if (!This) return 0U;
    const ULONG rem = This->ref_count.fetch_sub(1U, std::memory_order_acq_rel) - 1U;
    if (rem == 0U) delete This;
    return rem;
}
HRESULT SCARLETT_MS_ABI DsF_CreateQueue(DStorageFactoryImpl*, const void* pDesc, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    uint32_t cap = 2048U;
    if (pDesc) {
        const uint32_t candidate = *static_cast<const uint32_t*>(pDesc);
        if (candidate > 0U && candidate <= 65536U) cap = candidate;
    }
    auto* q = new (std::nothrow) DStorageQueueComImpl();
    if (!q) return E_OUTOFMEMORY;
    q->vtbl  = &kDsQueueVtbl;
    q->queue = new XboxDirectStorageQueue(cap);
    *ppv = q;
    return S_OK;
}
HRESULT SCARLETT_MS_ABI DsF_OpenFile(DStorageFactoryImpl*, LPCWSTR, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = reinterpret_cast<void*>(0x44534601ULL);
    return S_OK;
}
HRESULT SCARLETT_MS_ABI DsF_CreateStatusArray(DStorageFactoryImpl*, uint32_t, const char*, REFIID, void** ppv) {
    if (!ppv) return E_POINTER;
    *ppv = reinterpret_cast<void*>(0x44535301ULL);
    return S_OK;
}
HRESULT SCARLETT_MS_ABI DsF_SetStagingSize(DStorageFactoryImpl*, uint32_t) {
    return S_OK;
}

// The title calls slots beyond the 7 we model (observed: slot 8 with 0x2000000, i.e. a
// SetStagingBufferSize-style call). Every slot past the known ones is padded with a
// logging S_OK stub so an out-of-range call can never read into adjacent rodata.
constexpr size_t kDsFactorySlotCount = 32U;
constexpr size_t kDsFactoryStagingSlot = 8U;

template <size_t N>
HRESULT SCARLETT_MS_ABI DsF_UnknownSlot(DStorageFactoryImpl*, uint64_t a1, uint64_t a2, uint64_t a3) {
    static std::atomic<bool> logged{false};
    if (!logged.exchange(true, std::memory_order_relaxed)) {
        std::fprintf(stdout,
                     "[XCRDAPI] IDStorageFactoryX slot %zu called (a1=0x%llX a2=0x%llX a3=0x%llX) -> S_OK (unmodelled)\n",
                     N, static_cast<unsigned long long>(a1), static_cast<unsigned long long>(a2),
                     static_cast<unsigned long long>(a3));
    }
    return S_OK;
}

using DsFnPtr = const void*;

template <size_t... I>
std::array<DsFnPtr, kDsFactorySlotCount> BuildFactoryVtbl(std::index_sequence<I...>) {
    std::array<DsFnPtr, kDsFactorySlotCount> t{{reinterpret_cast<DsFnPtr>(&DsF_UnknownSlot<I>)...}};
    t[0] = reinterpret_cast<DsFnPtr>(&DsF_QueryInterface);
    t[1] = reinterpret_cast<DsFnPtr>(&DsF_AddRef);
    t[2] = reinterpret_cast<DsFnPtr>(&DsF_Release);
    t[3] = reinterpret_cast<DsFnPtr>(&DsF_CreateQueue);
    t[4] = reinterpret_cast<DsFnPtr>(&DsF_OpenFile);
    t[5] = reinterpret_cast<DsFnPtr>(&DsF_CreateStatusArray);
    t[6] = reinterpret_cast<DsFnPtr>(&DsF_SetStagingSize);
    t[kDsFactoryStagingSlot] = reinterpret_cast<DsFnPtr>(&DsF_SetStagingSize);
    return t;
}

const std::array<DsFnPtr, kDsFactorySlotCount>& FactoryVtblTable() {
    static const auto table = BuildFactoryVtbl(std::make_index_sequence<kDsFactorySlotCount>{});
    return table;
}

} // namespace

HRESULT SCARLETT_MS_ABI HLE_DStorageGetFactory(REFIID /*riid*/, void** ppFactory) noexcept {
    if (!ppFactory) return E_POINTER;
    auto* fac = new (std::nothrow) DStorageFactoryImpl();
    if (!fac) return E_OUTOFMEMORY;
    fac->vtbl = reinterpret_cast<const DStorageFactoryVtbl*>(FactoryVtblTable().data());
    *ppFactory = fac;
    std::fprintf(stdout, "[XCRDAPI] DStorageGetFactory -> IDStorageFactoryX=%p.\n", static_cast<void*>(fac));
    return S_OK;
}

}
