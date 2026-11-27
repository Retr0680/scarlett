#include "scarlett/shader_lifter/dxil_spirv_compiler.hpp"
#include <cstdio>
#include <cstring>

#if defined(__linux__)
#include <dlfcn.h>
#define DXC_CALL
#elif defined(_WIN32)
#include <windows.h>
#define DXC_CALL __stdcall
#endif

namespace scarlett::shader_lifter {

namespace {

struct DxcGuid {
    uint32_t Data1;
    uint16_t Data2;
    uint16_t Data3;
    uint8_t  Data4[8];
};

constexpr DxcGuid kClsidDxcCompiler = {0x73e22d93, 0xe6ce, 0x47f3, {0xb5, 0xbf, 0xf0, 0x66, 0x4f, 0x39, 0xc1, 0xb0}};
constexpr DxcGuid kIidDxcCompiler3  = {0x228b4687, 0x5a6a, 0x4730, {0x90, 0x0c, 0x97, 0x02, 0xb2, 0x20, 0x3f, 0x54}};
constexpr DxcGuid kIidDxcResult     = {0x58346cda, 0xddf7, 0x48d1, {0x98, 0xde, 0x6a, 0x92, 0x33, 0x2b, 0x96, 0x73}};
constexpr DxcGuid kIidDxcBlob       = {0x8ba5fb08, 0x5195, 0x40e2, {0xac, 0x58, 0x0d, 0x98, 0x9c, 0x3a, 0x01, 0x02}};
constexpr DxcGuid kIidDxcBlobUtf8   = {0x3da636c9, 0xba71, 0x4024, {0xa3, 0x01, 0x30, 0xcb, 0xf1, 0x25, 0x30, 0x5b}};

enum DxcOutKind : uint32_t {
    DXC_OUT_OBJECT = 1,
    DXC_OUT_ERRORS = 2,
};

struct DxcBuffer {
    const void* Ptr;
    size_t      Size;
    uint32_t    Encoding;
};

struct DxcIUnknown {
    virtual int32_t DXC_CALL QueryInterface(const DxcGuid& riid, void** ppv) = 0;
    virtual uint32_t DXC_CALL AddRef() = 0;
    virtual uint32_t DXC_CALL Release() = 0;
};

struct DxcBlob : DxcIUnknown {
    virtual void* DXC_CALL GetBufferPointer() = 0;
    virtual size_t DXC_CALL GetBufferSize() = 0;
};

struct DxcBlobUtf8 : DxcBlob {
    virtual const char* DXC_CALL GetStringPointer() = 0;
    virtual size_t DXC_CALL GetStringLength() = 0;
};

struct DxcResult : DxcIUnknown {
    virtual int32_t DXC_CALL GetStatus(int32_t* pStatus) = 0;
    virtual int32_t DXC_CALL GetResult(DxcBlob** ppResult) = 0;
    virtual int32_t DXC_CALL GetErrors(DxcBlobUtf8** ppErrors) = 0;
    virtual bool DXC_CALL HasOutput(DxcOutKind kind) = 0;
    virtual int32_t DXC_CALL GetOutput(DxcOutKind kind, const DxcGuid& iid, void** ppvObject, void** ppOutputName) = 0;
};

struct DxcCompiler3 : DxcIUnknown {
    virtual int32_t DXC_CALL Compile(
        const DxcBuffer* pSource,
        const char16_t** pArguments,
        uint32_t argCount,
        DxcIUnknown* pIncludeHandler,
        const DxcGuid& riid,
        void** ppResult) = 0;
};

using DxcCreateInstanceFn = int32_t(DXC_CALL*)(const DxcGuid& rclsid, const DxcGuid& riid, void** ppv);

} // namespace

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
    const std::u16string& entry_point,
    const std::u16string& target_profile) const {
    SpirvCompileResult out{};
    if (!dxc_create_fn_) {
        out.diagnostics = "libdxcompiler not loaded";
        return out;
    }

    auto create_instance = reinterpret_cast<DxcCreateInstanceFn>(dxc_create_fn_);
    DxcCompiler3* compiler = nullptr;
    if (create_instance(kClsidDxcCompiler, kIidDxcCompiler3, reinterpret_cast<void**>(&compiler)) < 0 || !compiler) {
        out.diagnostics = "DxcCreateInstance(CLSID_DxcCompiler) failed";
        return out;
    }

    DxcBuffer src_buf{};
    src_buf.Ptr      = hlsl_source.data();
    src_buf.Size     = hlsl_source.size();
    src_buf.Encoding = 65001; // CP_UTF8

    const char16_t* args[] = {
        u"-spirv",
        u"-T", target_profile.c_str(),
        u"-E", entry_point.c_str(),
        u"-fvk-use-dx-layout",
        u"-fspv-target-env=vulkan1.3",
        u"-O3"
    };

    DxcResult* result = nullptr;
    int32_t hr = compiler->Compile(
        &src_buf,
        args,
        static_cast<uint32_t>(sizeof(args) / sizeof(args[0])),
        nullptr,
        kIidDxcResult,
        reinterpret_cast<void**>(&result));

    if (hr < 0 || !result) {
        compiler->Release();
        out.diagnostics = "IDxcCompiler3::Compile invocation failed";
        return out;
    }

    DxcBlobUtf8* errors = nullptr;
    if (result->HasOutput(DXC_OUT_ERRORS) &&
        result->GetOutput(DXC_OUT_ERRORS, kIidDxcBlobUtf8, reinterpret_cast<void**>(&errors), nullptr) >= 0 && errors) {
        if (errors->GetStringLength() > 0 && errors->GetStringPointer()) {
            out.diagnostics.assign(errors->GetStringPointer(), errors->GetStringLength());
        }
        errors->Release();
    }

    int32_t compile_status = -1;
    result->GetStatus(&compile_status);

    if (compile_status >= 0 && result->HasOutput(DXC_OUT_OBJECT)) {
        DxcBlob* spv_blob = nullptr;
        if (result->GetOutput(DXC_OUT_OBJECT, kIidDxcBlob, reinterpret_cast<void**>(&spv_blob), nullptr) >= 0 && spv_blob) {
            const size_t byte_size = spv_blob->GetBufferSize();
            if (byte_size >= 4 && (byte_size % 4 == 0)) {
                out.spirv_words.resize(byte_size / 4);
                std::memcpy(out.spirv_words.data(), spv_blob->GetBufferPointer(), byte_size);
                out.success = (out.spirv_words[0] == 0x07230203u); // SPIR-V magic number
            }
            spv_blob->Release();
        }
    }

    result->Release();
    compiler->Release();
    return out;
}

} // namespace scarlett::shader_lifter

