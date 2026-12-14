#include "gpu/vulkan_api.h"

#ifndef _WIN32
#include <cstdlib>
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <vector>
#include "app/app.h"
#endif

namespace gpu {

#define VK_DEFINE_FUNCTION(name) PFN_##name name = nullptr;
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;
VK_GLOBAL_FUNCTIONS(VK_DEFINE_FUNCTION)
VK_INSTANCE_FUNCTIONS(VK_DEFINE_FUNCTION)
VK_DEVICE_FUNCTIONS(VK_DEFINE_FUNCTION)
#undef VK_DEFINE_FUNCTION

bool LoadVulkan() {
#ifdef _WIN32
    // kept to the exit: a renderer swapped in later loads it again
    static HMODULE dll = LoadLibraryW(L"vulkan-1.dll");
    if (!dll) return false;
    auto proc = reinterpret_cast<void*>(GetProcAddress(dll, "vkGetInstanceProcAddr"));
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(proc);
#else
    static void* lib = []() -> void* {
        namespace fs = std::filesystem;
        std::error_code ec;
#ifdef __APPLE__
        // Ensure MoltenVK ICD is discoverable when launched from Finder or without Homebrew env vars
        if (!std::getenv("VK_ICD_FILENAMES") && !std::getenv("VK_DRIVER_FILES")) {
            std::vector<fs::path> icds = {
                app::ExeDir() / "MoltenVK_icd.json",
                app::ExeDir() / "vulkan" / "icd.d" / "MoltenVK_icd.json",
                "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json",
                "/usr/local/etc/vulkan/icd.d/MoltenVK_icd.json",
                "/usr/local/share/vulkan/icd.d/MoltenVK_icd.json",
            };
            if (const char* sdk = std::getenv("VULKAN_SDK"))
                icds.push_back(fs::path(sdk) / "share" / "vulkan" / "icd.d" / "MoltenVK_icd.json");
            for (const fs::path& icd : icds) {
                if (fs::exists(icd, ec)) {
                    setenv("VK_ICD_FILENAMES", icd.c_str(), 0);
                    break;
                }
            }
        }
        std::vector<std::string> candidates = {
            (app::ExeDir() / "libvulkan.1.dylib").string(),
            (app::ExeDir() / "libvulkan.dylib").string(),
            "/opt/homebrew/lib/libvulkan.1.dylib",
            "/usr/local/lib/libvulkan.1.dylib",
            "libvulkan.1.dylib",
            "libvulkan.dylib",
            (app::ExeDir() / "libMoltenVK.dylib").string(),
            "/opt/homebrew/lib/libMoltenVK.dylib",
            "libMoltenVK.dylib",
        };
        if (const char* sdk = std::getenv("VULKAN_SDK"))
            candidates.insert(candidates.begin() + 2, (fs::path(sdk) / "lib" / "libvulkan.1.dylib").string());
#else
        std::vector<std::string> candidates = {"libvulkan.so.1", "libvulkan.so"};
#endif
        for (const std::string& p : candidates) {
            if (void* h = dlopen(p.c_str(), RTLD_NOW | RTLD_LOCAL)) return h;
        }
        return nullptr;
    }();
    if (!lib) return false;
    vkGetInstanceProcAddr = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(lib, "vkGetInstanceProcAddr"));
#endif
    if (!vkGetInstanceProcAddr) return false;
#define VK_LOAD_GLOBAL(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(nullptr, #name));
    VK_GLOBAL_FUNCTIONS(VK_LOAD_GLOBAL)
#undef VK_LOAD_GLOBAL
    return vkCreateInstance && vkEnumerateInstanceExtensionProperties && vkEnumerateInstanceVersion;
}

void LoadInstanceFunctions(VkInstance instance) {
#define VK_LOAD_INSTANCE(name) name = reinterpret_cast<PFN_##name>(vkGetInstanceProcAddr(instance, #name));
    VK_INSTANCE_FUNCTIONS(VK_LOAD_INSTANCE)
#undef VK_LOAD_INSTANCE
}

const char* LoadDeviceFunctions(VkDevice device) {
    const char* missing = nullptr;
#define VK_LOAD_DEVICE(name)                                                  \
    name = reinterpret_cast<PFN_##name>(vkGetDeviceProcAddr(device, #name)); \
    if (!name && !missing) missing = #name;
    VK_DEVICE_FUNCTIONS(VK_LOAD_DEVICE)
#undef VK_LOAD_DEVICE
    return missing;
}

}  // namespace gpu
