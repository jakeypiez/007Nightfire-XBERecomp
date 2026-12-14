// HLSL to SPIR-V for the Vulkan renderer, with DXC beside the exe
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
// IUnknown and IStream, which a lean windows.h leaves out
#include <objidl.h>
#include <d3dcompiler.h>
#include <dxcapi.h>
#include <wrl/client.h>
#else
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <vector>
#include <dxc/WinAdapter.h>
#include <dxc/dxcapi.h>
#include "app/app.h"
#endif

#include <cstring>
#include <iterator>
#include <string>

#include "gpu/spirv.h"

using Microsoft::WRL::ComPtr;

namespace gpu {

namespace {

DxcCreateInstanceProc Dxc() {
    static DxcCreateInstanceProc create = []() -> DxcCreateInstanceProc {
#ifdef _WIN32
        HMODULE m = LoadLibraryW(L"dxcompiler.dll");
        auto proc = m ? reinterpret_cast<void*>(GetProcAddress(m, "DxcCreateInstance")) : nullptr;
        return reinterpret_cast<DxcCreateInstanceProc>(proc);
#else
        namespace fs = std::filesystem;
        std::error_code ec;
        std::vector<std::string> candidates = {
            (app::ExeDir() / "libdxcompiler.dylib").string(),
            (app::ExeDir().parent_path() / "lib" / "libdxcompiler.dylib").string(),
            (app::ExeDir() / ".local" / "dxc" / "lib" / "libdxcompiler.dylib").string(),
        };
        if (const char* sdk = std::getenv("VULKAN_SDK"))
            candidates.push_back((fs::path(sdk) / "lib" / "libdxcompiler.dylib").string());
        if (const char* home = std::getenv("HOME")) {
            fs::path vksdk = fs::path(home) / "VulkanSDK";
            if (fs::is_directory(vksdk, ec)) {
                for (auto& e : fs::directory_iterator(vksdk, ec)) {
                    fs::path lib = e.path() / "macOS" / "lib" / "libdxcompiler.dylib";
                    if (fs::exists(lib, ec)) candidates.push_back(lib.string());
                }
            }
        }
        candidates.push_back("/opt/homebrew/lib/libdxcompiler.dylib");
        candidates.push_back("/usr/local/lib/libdxcompiler.dylib");
        candidates.push_back("libdxcompiler.dylib");
        for (const std::string& p : candidates) {
            if (void* m = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL)) {
                if (void* proc = dlsym(m, "DxcCreateInstance"))
                    return reinterpret_cast<DxcCreateInstanceProc>(proc);
            }
        }
        return nullptr;
#endif
    }();
    return create;
}

std::wstring Wide(const std::string& s) { return std::wstring(s.begin(), s.end()); }

}  // namespace

ComPtr<ID3DBlob> CompileSpirv(const std::string& src, const std::string& entry, const std::string& profile,
                              std::string& errors) {
#ifdef _WIN32
    thread_local ComPtr<IDxcCompiler3> compiler;
    if (!compiler && (!Dxc() || FAILED(Dxc()(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))))) {
        errors = "dxcompiler.dll not found";
        return nullptr;
    }
#else
    thread_local CComPtr<IDxcCompiler3> compiler;
    if (!compiler && (!Dxc() || FAILED(Dxc()(CLSID_DxcCompiler, IID_PPV_ARGS(&compiler))))) {
        errors = "libdxcompiler.dylib not found";
        return nullptr;
    }
#endif
    std::wstring target = Wide(profile);
    std::wstring main = Wide(entry);
    std::wstring textures = std::to_wstring(kSpirvTextureBinding);
    std::wstring samplers = std::to_wstring(kSpirvSamplerBinding);
    // HLSL 2018 reads vectors in && and ?: as the Direct3D compiler does; SV_Position.w in pixel shaders as 1 / w;
    // every module's entry point is main, whatever the HLSL calls it
    const wchar_t* args[] = {L"-spirv", L"-T", target.c_str(), L"-E", main.c_str(), L"-HV", L"2018",
                             L"-fspv-target-env=vulkan1.1", L"-fspv-entrypoint-name=main", L"-fvk-use-dx-position-w",
                             L"-fvk-b-shift", L"0", L"0", L"-fvk-t-shift", textures.c_str(), L"0",
                             L"-fvk-s-shift", samplers.c_str(), L"0"};
    DxcBuffer buf{src.data(), src.size(), DXC_CP_UTF8};
#ifdef _WIN32
    ComPtr<IDxcResult> result;
#else
    CComPtr<IDxcResult> result;
#endif
    HRESULT status = E_FAIL;
    HRESULT hr = compiler->Compile(&buf, args, UINT32(std::size(args)), nullptr, IID_PPV_ARGS(&result));
    if (SUCCEEDED(hr) && result) result->GetStatus(&status);
    if (FAILED(status)) {
#ifdef _WIN32
        ComPtr<IDxcBlobUtf8> err;
#else
        CComPtr<IDxcBlobUtf8> err;
#endif
        if (result) result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&err), nullptr);
        errors = err && err->GetStringLength() ? err->GetStringPointer() : "no compiler output";
        return nullptr;
    }
#ifdef _WIN32
    ComPtr<IDxcBlob> spirv;
    result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&spirv), nullptr);
    ComPtr<ID3DBlob> code;
    if (!spirv || FAILED(D3DCreateBlob(spirv->GetBufferSize(), &code))) {
        errors = "no SPIR-V out";
        return nullptr;
    }
    std::memcpy(code->GetBufferPointer(), spirv->GetBufferPointer(), spirv->GetBufferSize());
    return code;
#else
    CComPtr<IDxcBlob> spirv;
    result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&spirv), nullptr);
    if (!spirv || !spirv->GetBufferSize()) {
        errors = "no SPIR-V out";
        return nullptr;
    }
    auto* blob = new ID3DBlob();
    blob->data_.resize(spirv->GetBufferSize());
    std::memcpy(blob->data_.data(), spirv->GetBufferPointer(), spirv->GetBufferSize());
    ComPtr<ID3DBlob> code;
    code.Attach(blob);
    return code;
#endif
}

}  // namespace gpu
