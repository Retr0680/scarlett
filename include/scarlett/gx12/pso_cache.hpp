#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <unordered_map>
#include <mutex>
#include <string>
#include <span>

namespace scarlett::gx12 {

struct XboxPsoCacheEntry {
    ComPtr<ID3D12PipelineState> host_pso;
    Gx12GraphicsPipelineState   graphics_pso;
    Gx12ComputePipelineState    compute_pso;
    std::vector<uint8_t>        lifted_vs_bytecode;
    std::vector<uint8_t>        lifted_ps_bytecode;
};

class PsoCacheManager {
public:
    explicit PsoCacheManager(Gx12Context* ctx) : ctx_(ctx) {}
    ~PsoCacheManager() = default;

    // Intercepts Xbox monolithic pipeline state descriptor, lifts embedded shaders to SPIR-V, and outputs Gx12 PSO
    HRESULT CreateGraphicsPipelineStateX(
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pXboxDesc,
        ID3D12PipelineState** ppHostPso) noexcept;

    HRESULT CreateComputePipelineStateX(
        const D3D12_COMPUTE_PIPELINE_STATE_DESC* pXboxDesc,
        ID3D12PipelineState** ppHostPso) noexcept;

    HRESULT CreateGraphicsPipelineStateFromSpirv(
        std::span<const uint32_t> vs_spirv_words,
        std::span<const uint32_t> ps_spirv_words,
        ID3D12PipelineState** ppHostPso,
        DXGI_FORMAT rtv_format = DXGI_FORMAT_R8G8B8A8_UNORM,
        DXGI_FORMAT dsv_format = DXGI_FORMAT_UNKNOWN) noexcept;

    HRESULT CreateComputePipelineStateFromSpirv(
        std::span<const uint32_t> cs_spirv_words,
        ID3D12PipelineState** ppHostPso) noexcept;

private:
    Gx12Context* ctx_;
    std::mutex   cache_mutex_;
    std::unordered_map<std::string, XboxPsoCacheEntry> pso_cache_;

    static std::string HashPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc) noexcept;
    static std::string HashComputePipelineState(const D3D12_COMPUTE_PIPELINE_STATE_DESC* desc) noexcept;
};

}
