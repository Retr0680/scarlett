#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include <cstdio>
#include <cstring>

#if defined(__linux__)
#include <dlfcn.h>
#include <dxc/dxcapi.h>
#elif defined(_WIN32)
#include <windows.h>
#include <dxcapi.h>
#endif

namespace scarlett::shader_lifter {

DxilSpirvCompiler::DxilSpirvCompiler() {
#if defined(__linux__)
    lib_handle_ = dlopen("libdxcompiler.so", RTLD_NOW | RTLD_LOCAL);
    if (!lib_handle_) {
        lib_handle_ = dlopen("/usr/lib/libdxcompiler.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (lib_handle_) {
        dxc_create_fn_ = dlsym(lib_handle_, "DxcCreateInstance");
    }
#elif defined(_WIN32)
    HMODULE mod = LoadLibraryA("dxcompiler.dll");
    if (mod) {
        lib_handle_    = static_cast<void*>(mod);
        dxc_create_fn_ = reinterpret_cast<void*>(GetProcAddress(mod, "DxcCreateInstance"));
    }
#endif
    if (dxc_create_fn_) {
        std::fprintf(stdout, "[DXC_SPIRV] Loaded DirectX Shader Compiler (SM 6.6 -> Vulkan 1.3 SPIR-V).\n");
    } else {
        std::fprintf(stderr, "[DXC_SPIRV] Warning: libdxcompiler not found; SPIR-V backend unavailable.\n");
    }
}

DxilSpirvCompiler::~DxilSpirvCompiler() {
#if defined(__linux__)
    if (lib_handle_) dlclose(lib_handle_);
#elif defined(_WIN32)
    if (lib_handle_) FreeLibrary(static_cast<HMODULE>(lib_handle_));
#endif
}

SpirvCompileResult DxilSpirvCompiler::CompileHlslToSpirv(
    const std::string& hlsl_source,
    const std::wstring& entry_point,
    const std::wstring& target_profile) const {
    SpirvCompileResult out{};
    if (!dxc_create_fn_) {
        out.diagnostics = "libdxcompiler not loaded";
        return out;
    }

    auto create_instance = reinterpret_cast<DxcCreateInstanceProc>(dxc_create_fn_);

    IDxcUtils* utils = nullptr;
    if (FAILED(create_instance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(&utils))) || !utils) {
        out.diagnostics = "DxcCreateInstance(CLSID_DxcUtils) failed";
        return out;
    }

    IDxcCompiler3* compiler = nullptr;
    if (FAILED(create_instance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void**>(&compiler))) || !compiler) {
        utils->Release();
        out.diagnostics = "DxcCreateInstance(CLSID_DxcCompiler) failed";
        return out;
    }

    IDxcIncludeHandler* include_handler = nullptr;
    utils->CreateDefaultIncludeHandler(&include_handler);

    DxcBuffer src_buf{};
    src_buf.Ptr      = hlsl_source.data();
    src_buf.Size     = hlsl_source.size();
    src_buf.Encoding = DXC_CP_UTF8;

    LPCWSTR args[] = {
        L"-spirv",
        L"-fvk-bind-resource-heap", L"0", L"1",
        L"-fvk-bind-sampler-heap", L"0", L"2",
        L"-T",
        target_profile.c_str(),
        L"-E",
        entry_point.c_str(),
        L"-fvk-use-dx-layout",
        L"-fspv-target-env=vulkan1.3",
        L"-O3"
    };

    IDxcResult* result = nullptr;
    HRESULT hr = compiler->Compile(
        &src_buf,
        args,
        static_cast<uint32_t>(sizeof(args) / sizeof(args[0])),
        include_handler,
        __uuidof(IDxcResult),
        reinterpret_cast<void**>(&result));

    if (include_handler) include_handler->Release();

    if (FAILED(hr) || !result) {
        compiler->Release();
        utils->Release();
        out.diagnostics = "IDxcCompiler3::Compile invocation failed";
        return out;
    }

    IDxcBlobUtf8* errors = nullptr;
    if (SUCCEEDED(result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void**>(&errors), nullptr)) && errors) {
        if (errors->GetStringLength() > 0 && errors->GetStringPointer()) {
            out.diagnostics.assign(errors->GetStringPointer(), errors->GetStringLength());
        }
        errors->Release();
    }

    HRESULT compile_status = E_FAIL;
    result->GetStatus(&compile_status);

    if (SUCCEEDED(compile_status)) {
        IDxcBlob* spv_blob = nullptr;
        if (SUCCEEDED(result->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void**>(&spv_blob), nullptr)) && spv_blob) {
            const size_t byte_size = spv_blob->GetBufferSize();
            if (byte_size >= 4 && (byte_size % 4 == 0)) {
                out.spirv_words.resize(byte_size / 4);
                std::memcpy(out.spirv_words.data(), spv_blob->GetBufferPointer(), byte_size);
                out.success = (out.spirv_words[0] == 0x07230203u);
            }
            spv_blob->Release();
        }
    }

    result->Release();
    compiler->Release();
    utils->Release();
    return out;
}

} // namespace scarlett::shader_lifter

