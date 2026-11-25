#pragma once
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <condition_variable>
#include <atomic>

namespace scarlett::xgr {

struct XTaskQueueObject;
using XTaskQueueHandle = XTaskQueueObject*;

enum class XTaskQueuePort : uint32_t {
    Work       = 0,
    Completion = 1
};

enum class XTaskQueueDispatchMode : uint32_t {
    Manual          = 0,
    ThreadPool      = 1,
    SerializedThreadPool = 2,
    Immediate       = 3
};

using XTaskQueueCallback = void(__stdcall*)(void* context, bool canceled);
struct XAsyncBlock;
using XAsyncCompletionRoutine = void(__stdcall*)(XAsyncBlock* asyncBlock);

// Exact 32-byte (x64) ABI layout of Xbox Game Core XAsyncBlock
struct XAsyncBlock {
    XTaskQueueHandle        queue;              // +0x00
    void*                   context;            // +0x08
    XAsyncCompletionRoutine callback;           // +0x10
    uintptr_t               internal_state;     // +0x18 (Atomic: 0=Pending, 1=Completed)
    HRESULT                 internal_status;    // +0x20 (Final HRESULT)
    uint32_t                internal_result_sz; // +0x24 (Payload byte count)
    void*                   internal_payload;   // +0x28 (Heap-allocated result buffer)
    uintptr_t               internal_reserved;  // +0x30
};
static_assert(sizeof(XAsyncBlock) == 56, "XAsyncBlock x64 ABI size must be 56 bytes (7 QWORDs)");

struct QueuedTask {
    XTaskQueueCallback callback = nullptr;
    void*              context  = nullptr;
    uint64_t           ready_tick_ms = 0;
};

struct XTaskQueueObject {
    uint32_t                   magic = 0x514B5354; // 'TSKQ'
    std::atomic<uint32_t>      ref_count{1};
    XTaskQueueDispatchMode     work_mode;
    XTaskQueueDispatchMode     completion_mode;
    std::mutex                 mtx;
    std::condition_variable    cv;
    std::deque<QueuedTask>     work_queue;
    std::deque<QueuedTask>     completion_queue;
    bool                       terminated = false;
};

// Public HLE APIs exposed to LookupHleExport for xgameruntime.dll
HRESULT __stdcall HLE_XTaskQueueCreate(
    XTaskQueueDispatchMode workDispatchMode,
    XTaskQueueDispatchMode completionDispatchMode,
    XTaskQueueHandle* queue);

void __stdcall HLE_XTaskQueueCloseHandle(XTaskQueueHandle queue);

HRESULT __stdcall HLE_XTaskQueueSubmitCallback(
    XTaskQueueHandle queue,
    XTaskQueuePort port,
    void* callbackContext,
    XTaskQueueCallback callback);

bool __stdcall HLE_XTaskQueueDispatch(
    XTaskQueueHandle queue,
    XTaskQueuePort port,
    uint32_t timeoutInMs);

// Helper to complete any guest XAsyncBlock with an optional output struct
void CompleteAsyncBlock(XAsyncBlock* async, HRESULT result, const void* payload = nullptr, uint32_t payload_size = 0);

HRESULT __stdcall HLE_XAsyncGetStatus(XAsyncBlock* asyncBlock, bool wait);
HRESULT __stdcall HLE_XAsyncGetResult(
    XAsyncBlock* asyncBlock,
    const void* identity,
    size_t bufferSize,
    void* buffer,
    size_t* bufferUsed);

// High-priority Game Core Identity & Mount Stubs
HRESULT __stdcall HLE_XUserAddAsync(uint32_t options, XAsyncBlock* async);
HRESULT __stdcall HLE_XUserAddResult(XAsyncBlock* async, uint64_t* newUserHandle);

}