#include "scarlett/xgr/xtaskqueue.hpp"
#include <cstdio>
#include <cstring>

namespace scarlett::xgr {

static XTaskQueueObject g_default_process_queue{
    .work_mode       = XTaskQueueDispatchMode::ThreadPool,
    .completion_mode = XTaskQueueDispatchMode::Manual
};

static void __stdcall AsyncCompletionTrampoline(void* context, bool /*canceled*/) {
    auto* async = static_cast<XAsyncBlock*>(context);
    if (async && async->callback) {
        async->callback(async);
    }
}

HRESULT __stdcall HLE_XTaskQueueCreate(
    XTaskQueueDispatchMode workDispatchMode,
    XTaskQueueDispatchMode completionDispatchMode,
    XTaskQueueHandle* queue) {
    if (!queue) return E_INVALIDARG;

    auto* obj            = new XTaskQueueObject();
    obj->work_mode       = workDispatchMode;
    obj->completion_mode = completionDispatchMode;
    *queue               = obj;
    return S_OK;
}

void __stdcall HLE_XTaskQueueCloseHandle(XTaskQueueHandle queue) {
    if (!queue || queue == &g_default_process_queue) return;
    if (queue->ref_count.fetch_sub(1, std::memory_order_acq_rel) == 1) {
        delete queue;
    }
}

HRESULT __stdcall HLE_XTaskQueueSubmitCallback(
    XTaskQueueHandle queue,
    XTaskQueuePort port,
    void* callbackContext,
    XTaskQueueCallback callback) {
    if (!callback) return E_INVALIDARG;
    XTaskQueueHandle target = queue ? queue : &g_default_process_queue;

    // If Immediate mode is requested, fire synchronously
    const auto mode = (port == XTaskQueuePort::Work) ? target->work_mode : target->completion_mode;
    if (mode == XTaskQueueDispatchMode::Immediate) {
        callback(callbackContext, false);
        return S_OK;
    }

    {
        std::scoped_lock lock(target->mtx);
        auto& q = (port == XTaskQueuePort::Work) ? target->work_queue : target->completion_queue;
        q.push_back(QueuedTask{
            .callback      = callback,
            .context       = callbackContext,
            .ready_tick_ms = GetTickCount64()
        });
    }
    target->cv.notify_one();
    return S_OK;
}

bool __stdcall HLE_XTaskQueueDispatch(
    XTaskQueueHandle queue,
    XTaskQueuePort port,
    uint32_t timeoutInMs) {
    XTaskQueueHandle target = queue ? queue : &g_default_process_queue;
    QueuedTask task{};

    {
        std::unique_lock lock(target->mtx);
        auto& q = (port == XTaskQueuePort::Work) ? target->work_queue : target->completion_queue;
        if (q.empty() && timeoutInMs > 0) {
            target->cv.wait_for(lock, std::chrono::milliseconds(timeoutInMs),
                                [&] { return !q.empty() || target->terminated; });
        }
        if (q.empty()) return false;
        task = q.front();
        q.pop_front();
    }

    if (task.callback) {
        task.callback(task.context, false);
        return true;
    }
    return false;
}

void CompleteAsyncBlock(
    XAsyncBlock* async, HRESULT result, const void* payload, uint32_t payload_size) {
    if (!async) return;

    async->internal_status    = result;
    async->internal_result_sz = payload_size;
    if (payload && payload_size > 0) {
        async->internal_payload = HeapAlloc(GetProcessHeap(), 0, payload_size);
        std::memcpy(async->internal_payload, payload, payload_size);
    } else {
        async->internal_payload = nullptr;
    }

    // Mark completed before queueing callback so polling threads see S_OK immediately
    std::atomic_ref<uintptr_t>(async->internal_state).store(1, std::memory_order_release);

    if (async->callback) {
        HLE_XTaskQueueSubmitCallback(
            async->queue, XTaskQueuePort::Completion, async, &AsyncCompletionTrampoline);
    }
}

HRESULT __stdcall HLE_XAsyncGetStatus(XAsyncBlock* asyncBlock, bool wait) {
    if (!asyncBlock) return E_INVALIDARG;

    if (wait) {
        while (std::atomic_ref<uintptr_t>(asyncBlock->internal_state).load(std::memory_order_acquire) == 0) {
            HLE_XTaskQueueDispatch(asyncBlock->queue, XTaskQueuePort::Work, 1);
            HLE_XTaskQueueDispatch(asyncBlock->queue, XTaskQueuePort::Completion, 1);
        }
    }

    if (std::atomic_ref<uintptr_t>(asyncBlock->internal_state).load(std::memory_order_acquire) == 0) {
        return E_PENDING;
    }
    return asyncBlock->internal_status;
}

HRESULT __stdcall HLE_XAsyncGetResult(
    XAsyncBlock* asyncBlock,
    const void* /*identity*/,
    size_t bufferSize,
    void* buffer,
    size_t* bufferUsed) {
    if (!asyncBlock) return E_INVALIDARG;
    if (std::atomic_ref<uintptr_t>(asyncBlock->internal_state).load(std::memory_order_acquire) == 0) {
        return E_PENDING;
    }
    if (FAILED(asyncBlock->internal_status)) {
        return asyncBlock->internal_status;
    }

    if (bufferUsed) *bufferUsed = asyncBlock->internal_result_sz;
    if (buffer && asyncBlock->internal_payload) {
        if (bufferSize < asyncBlock->internal_result_sz) return E_NOT_SUFFICIENT_BUFFER;
        std::memcpy(buffer, asyncBlock->internal_payload, asyncBlock->internal_result_sz);
        HeapFree(GetProcessHeap(), 0, asyncBlock->internal_payload);
        asyncBlock->internal_payload = nullptr;
    }
    return S_OK;
}

HRESULT __stdcall HLE_XUserAddAsync(uint32_t /*options*/, XAsyncBlock* async) {
    if (!async) return E_INVALIDARG;
    std::atomic_ref<uintptr_t>(async->internal_state).store(0, std::memory_order_relaxed);

    // Synthesize persistent local signed-in Xbox Live User Handle (0x10000001ULL)
    const uint64_t synthetic_user_handle = 0x0000000100000001ULL;
    CompleteAsyncBlock(async, S_OK, &synthetic_user_handle, sizeof(synthetic_user_handle));
    return S_OK;
}

HRESULT __stdcall HLE_XUserAddResult(XAsyncBlock* async, uint64_t* newUserHandle) {
    return HLE_XAsyncGetResult(async, nullptr, sizeof(uint64_t), newUserHandle, nullptr);
}

}