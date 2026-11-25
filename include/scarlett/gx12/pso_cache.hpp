#pragma once
#include "scarlett/gx12/gx12_device.hpp"
#include "scarlett/shader_lifter/xs2_lifter.hpp"
#include <unordered_map>
#include <mutex>
#include <string>
#include <expected>

namespace scarlett::gx12 {

struct XboxPsoCacheEntry {
    ComPtr<ID3D12PipelineState> host_pso;
    std::vector<uint8_t>        lifted_vs_bytecode;
    std::vector<uint8_t>        lifted_ps_bytecode;
};

class PsoCacheManager {
public:
    explicit PsoCacheManager(Gx12Context* ctx) : ctx_(ctx) {}
    ~PsoCacheManager() = default;

    // Intercepts Xbox monolithic pipeline state descriptor, lifts embedded shaders, and outputs host PSO
    HRESULT CreateGraphicsPipelineStateX(
        const D3D12_GRAPHICS_PIPELINE_STATE_DESC* pXboxDesc,
        ID3D12PipelineState** ppHostPso) noexcept;

    HRESULT CreateComputePipelineStateX(
        const D3D12_COMPUTE_PIPELINE_STATE_DESC* pXboxDesc,
        ID3D12PipelineState** ppHostPso) noexcept;

private:
    Gx12Context* ctx_;
    std::mutex   cache_mutex_;
    std::unordered_map<std::string, XboxPsoCacheEntry> pso_cache_;

    // Computes a fast hash of the incoming Xbox pipeline state configuration
    static std::string HashPipelineState(const D3D12_GRAPHICS_PIPELINE_STATE_DESC* desc) noexcept;
};

}