#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace scarlett::shader_lifter {

enum class DxilShaderStage : uint8_t {
    Unknown = 0,
    Compute = 1,
    Vertex  = 2,
    Pixel   = 3
};

struct DxilSignatureElement {
    std::string semantic;
    uint32_t    index = 0;
    std::string sys_value;
    std::string format;
    std::string mask;
};

struct DxilContainerInfo {
    bool                              valid         = false;
    bool                              has_dxil      = false;
    bool                              has_rdna2_xs2 = false;
    DxilShaderStage                   stage         = DxilShaderStage::Unknown;
    std::string                       entry_point;
    uint32_t                          threadgroup_x = 1;
    uint32_t                          threadgroup_y = 1;
    uint32_t                          threadgroup_z = 1;
    uint32_t                          cbuffer_count = 0;
    uint32_t                          uav_count     = 0;
    uint32_t                          srv_count     = 0;
    uint32_t                          texture2d_count = 0;
    uint32_t                          sampler_count = 0;
    std::vector<DxilSignatureElement> input_signature;
    std::vector<DxilSignatureElement> output_signature;
    std::vector<uint8_t>              dxil_part_bytes;
    std::vector<uint32_t>             xs2_microcode_words;
    std::string                       disassembly;
    std::string                       diagnostics;
};

struct SpirvCompileResult {
    bool                  success = false;
    std::vector<uint32_t> spirv_words;
    std::string           entry_point;
    std::string           diagnostics;
};

struct DxilBinaryCompileResult {
    bool                 success = false;
    std::vector<uint8_t> container_bytes;
    std::string          diagnostics;
};

class DxilSpirvCompiler {
public:
    DxilSpirvCompiler();
    ~DxilSpirvCompiler();

    DxilSpirvCompiler(const DxilSpirvCompiler&) = delete;
    DxilSpirvCompiler& operator=(const DxilSpirvCompiler&) = delete;

    [[nodiscard]] bool IsAvailable() const noexcept { return dxc_create_fn_ != nullptr; }

    [[nodiscard]] SpirvCompileResult CompileHlslToSpirv(
        const std::string& hlsl_source,
        const std::wstring& entry_point = L"LiftedShaderEntry",
        const std::wstring& target_profile = L"cs_6_6") const;

    [[nodiscard]] DxilBinaryCompileResult CompileHlslToDxil(
        const std::string& hlsl_source,
        const std::wstring& entry_point = L"main",
        const std::wstring& target_profile = L"cs_6_0") const;

    [[nodiscard]] DxilContainerInfo InspectDxbcContainer(
        const void* container_data,
        size_t container_bytes) const;

    [[nodiscard]] SpirvCompileResult TranslateDxilContainerToSpirv(
        const void* container_data,
        size_t container_bytes,
        DxilShaderStage expected_stage = DxilShaderStage::Unknown) const;

private:
    void* lib_handle_    = nullptr;
    void* dxc_create_fn_ = nullptr;
};

} // namespace scarlett::shader_lifter
