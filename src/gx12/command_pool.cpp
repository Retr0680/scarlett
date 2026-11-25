#include "scarlett/gx12/command_pool.hpp"

namespace scarlett::gx12 {

HRESULT CommandListRecyclingPool::AcquireContext(
    D3D12_COMMAND_LIST_TYPE type,
    ID3D12Fence* fence,
    uint64_t completed_fence_value,
    RecycledCommandContext* out_context) noexcept {

    if (!out_context) return E_INVALIDARG;

    std::vector<RecycledCommandContext>* target_pool = 
        (type == D3D12_COMMAND_LIST_TYPE_DIRECT) ? &graphics_pool_ : &compute_pool_;

    {
        std::scoped_lock lock(pool_mutex_);
        
        // Scan the pool for an available context that is no longer in-flight on the GPU
        for (auto it = target_pool->begin(); it != target_pool->end(); ++it) {
            if (it->last_used_fence_value <= completed_fence_value) {
                *out_context = std::move(*it);
                target_pool->erase(it);
                
                // Reset the allocator and list for a fresh recording session
                out_context->allocator->Reset();
                out_context->command_list->Reset(out_context->allocator.Get(), nullptr);
                return S_OK;
            }
        }
    }

    // No context was available in the pool; create and initialize a new one
    RecycledCommandContext new_ctx{};
    HRESULT hr = device_->CreateCommandAllocator(type, IID_PPV_ARGS(&new_ctx.allocator));
    if (FAILED(hr)) return hr;

    hr = device_->CreateCommandList(
        0, type, new_ctx.allocator.Get(), nullptr, IID_PPV_ARGS(&new_ctx.command_list));
    if (FAILED(hr)) return hr;

    *out_context = std::move(new_ctx);
    return S_OK;
}

void CommandListRecyclingPool::ReleaseContext(
    D3D12_COMMAND_LIST_TYPE type, RecycledCommandContext&& context) noexcept {
    
    std::vector<RecycledCommandContext>* target_pool = 
        (type == D3D12_COMMAND_LIST_TYPE_DIRECT) ? &graphics_pool_ : &compute_pool_;

    std::scoped_lock lock(pool_mutex_);
    target_pool->push_back(std::move(context));
}

}