// The FidelityFX API's backend entry points with Direct3D 12's and Vulkan's backends both built in: each backend's
// own carry its name (CMakeLists.txt), these pass a call to the one the contexts are made on
#ifndef _WIN32
#include "ffx_posix_compat.h"
#endif
#include "api/internal/ffx_backends.h"

#include "gpu/fsr.h"

#ifdef _WIN32
ffxReturnCode_t CreateBackendDX12(const ffxCreateContextDescHeader* desc, bool& found, FfxInterface* iface,
                                  size_t contexts, Allocator& alloc);
void* GetDeviceDX12(const ffxApiHeader* desc);
FfxErrorCode GetResourceSizeFromDescriptionDX12(FfxDevice device, const FfxCreateResourceDescription* desc,
                                                uint64_t* bytes, uint64_t* alignment);
FfxErrorCode GetBackendContextGpuMemoryUsageDX12(FfxDevice device, size_t contexts, uint64_t* bytes);
#endif
ffxReturnCode_t CreateBackendVK(const ffxCreateContextDescHeader* desc, bool& found, FfxInterface* iface,
                                size_t contexts, Allocator& alloc);
void* GetDeviceVK(const ffxApiHeader* desc);
FfxErrorCode GetResourceSizeFromDescriptionVK(FfxDevice device, const FfxCreateResourceDescription* desc,
                                              uint64_t* bytes, uint64_t* alignment);
FfxErrorCode GetBackendContextGpuMemoryUsageVK(FfxDevice device, size_t contexts, uint64_t* bytes);

ffxReturnCode_t CreateBackend(const ffxCreateContextDescHeader* desc, bool& found, FfxInterface* iface,
                              size_t contexts, Allocator& alloc) {
#ifdef _WIN32
    if (fsr::OnVulkan()) return CreateBackendVK(desc, found, iface, contexts, alloc);
    return CreateBackendDX12(desc, found, iface, contexts, alloc);
#else
    return CreateBackendVK(desc, found, iface, contexts, alloc);
#endif
}

void* GetDevice(const ffxApiHeader* desc) {
#ifdef _WIN32
    if (fsr::OnVulkan()) return GetDeviceVK(desc);
    return GetDeviceDX12(desc);
#else
    return GetDeviceVK(desc);
#endif
}

FfxErrorCode GetResourceSizeFromDescription(FfxDevice device, const FfxCreateResourceDescription* desc,
                                            uint64_t* bytes, uint64_t* alignment) {
#ifdef _WIN32
    if (fsr::OnVulkan()) return GetResourceSizeFromDescriptionVK(device, desc, bytes, alignment);
    return GetResourceSizeFromDescriptionDX12(device, desc, bytes, alignment);
#else
    return GetResourceSizeFromDescriptionVK(device, desc, bytes, alignment);
#endif
}

FfxErrorCode GetBackendContextGpuMemoryUsage(FfxDevice device, size_t contexts, uint64_t* bytes) {
#ifdef _WIN32
    if (fsr::OnVulkan()) return GetBackendContextGpuMemoryUsageVK(device, contexts, bytes);
    return GetBackendContextGpuMemoryUsageDX12(device, contexts, bytes);
#else
    return GetBackendContextGpuMemoryUsageVK(device, contexts, bytes);
#endif
}
