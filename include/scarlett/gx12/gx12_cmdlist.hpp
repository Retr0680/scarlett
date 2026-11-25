#pragma once
#include "scarlett/gx12/gx12_device.hpp"

namespace scarlett::gx12 {

// Clean-room wrapper intercepts hot-path GPU VA and Root Table calls before forwarding to Host D3D12
class XboxGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63 {
public:
    XboxGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(Gx12Context* ctx, ComPtr<ID3D12GraphicsCommandList7> host_list)
        : ctx_(ctx), host_list_(std::move(host_list)) {}

    HRESULT STDMETHODCALLTYPE Reset(
        ID3D12CommandAllocator* pAllocator, ID3D12PipelineState* pInitialState) {
        HRESULT hr = host_list_->Reset(pAllocator, pInitialState);
        if (SUCCEEDED(hr)) {
            // Automatically bind the global 1M SM 6.6 Bindless Heap on every command list reset
            ID3D12DescriptorHeap* heaps[] = { ctx_->GetGlobalResourceHeap() };
            host_list_->SetDescriptorHeaps(1, heaps);
        }
        return hr;
    }

    void STDMETHODCALLTYPE SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
        host_list_->SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
            RootParameterIndex, ctx_->TranslateGpuVa(BufferLocation));
    }

    void STDMETHODCALLTYPE SetComputeRootConstantBufferView(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
        host_list_->SetComputeRootConstantBufferView(
            RootParameterIndex, ctx_->TranslateGpuVa(BufferLocation));
    }

    void STDMETHODCALLTYPE SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
        host_list_->SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
            RootParameterIndex, ctx_->TranslateGpuVa(BufferLocation));
    }

    void STDMETHODCALLTYPE SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
        UINT RootParameterIndex, D3D12_GPU_VIRTUAL_ADDRESS BufferLocation) {
        host_list_->SetGrpZEAWYtiB6bJ16NuLbGCc6CZ6jJdKfb63(
            RootParameterIndex, ctx_->TranslateGpuVa(BufferLocation));
    }

    void STDMETHODCALLTYPE IASetVertexBuffers(
        UINT StartSlot, UINT NumViews, const D3D12_VERTEX_BUFFER_VIEW* pViews) {
        if (!pViews || NumViews == 0) {
            host_list_->IASetVertexBuffers(StartSlot, 0, nullptr);
            return;
        }
        std::array<D3D12_VERTEX_BUFFER_VIEW, 32> translated{};
        const UINT count = (NumViews > 32) ? 32 : NumViews;
        for (UINT i = 0; i < count; ++i) {
            translated[i]                = pViews[i];
            translated[i].BufferLocation = ctx_->TranslateGpuVa(pViews[i].BufferLocation);
        }
        host_list_->IASetVertexBuffers(StartSlot, count, translated.data());
    }

    void STDMETHODCALLTYPE IASetIndexBuffer(const D3D12_INDEX_BUFFER_VIEW* pView) {
        if (!pView) {
            host_list_->IASetIndexBuffer(nullptr);
            return;
        }
        D3D12_INDEX_BUFFER_VIEW translated = *pView;
        translated.BufferLocation          = ctx_->TranslateGpuVa(pView->BufferLocation);
        host_list_->IASetIndexBuffer(&translated);
    }

private:
    Gx12Context*                       ctx_;
    ComPtr<ID3D12GraphicsCommandList7> host_list_;
};

}