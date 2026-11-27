#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace scarlett::shader_lifter {

struct SpirvCompileResult {
    bool                  success = false;
    std::vector<uint32_t> spirv_words;
    std::string           diagnostics;
};

class DxilSpirvCompiler {
public:
    DxilSpirvCompiler();
    ~DxilSpirvCompiler();

    DxilSpirvCompiler(const DxilSpirvCompiler&) = delete;
    DxilSpirvCompiler& operator=(const DxilSpirvCompiler&) = delete;

    [[nodiscard]] bool IsAvailable() const noexcept { return dxc_create_fn_ != nullptr; }

    // Compiles lifted SM 6.6 HLSL into Vulkan 1.3 SPIR-V bytecode via libdxcompiler
    [[nodiscard]] SpirvCompileResult CompileHlslToSpirv(
        const std::string& hlsl_source,
        const std::u16string& entry_point = u"LiftedShaderEntry",
        const std::u16string& target_profile = u"cs_6_6") const;

private:
    void* lib_handle_    = nullptr;
    void* dxc_create_fn_ = nullptr;
};

} // namespace scarlett::shader_lifter

