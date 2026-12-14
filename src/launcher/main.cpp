// nightfire, the one executable for both of the game's images: it loads the runtime of the image the command line
// names (--image, which a title launch adds, src/kernel/boot.cpp) and runs it, default.xbe's otherwise
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <cwchar>
#include <string>

namespace {

constexpr wchar_t kFirstImage[] = L"nightfire";  // GameInfo::images' first exe name
constexpr wchar_t kImageArgument[] = L"--image ";
constexpr wchar_t kRuntimeSuffix[] = L"Runtime.dll";
constexpr char kRunImage[] = "RunImage";  // src/common/run_image.cpp

std::wstring ImageName() {
    const wchar_t* at = std::wcsstr(GetCommandLineW(), kImageArgument);
    if (!at) return kFirstImage;
    at += std::wcslen(kImageArgument);
    const wchar_t* end = at;
    while (*end && *end != L' ') end++;
    return std::wstring(at, end);
}

std::wstring ExeFolder() {
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(nullptr, path, MAX_PATH);
    std::wstring folder = path;
    return folder.substr(0, folder.find_last_of(L'\\') + 1);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int show) {
    using RunImage = int (*)(HINSTANCE, int);
    std::wstring dll = ExeFolder() + ImageName() + kRuntimeSuffix;
    HMODULE runtime = LoadLibraryExW(dll.c_str(), nullptr, LOAD_WITH_ALTERED_SEARCH_PATH);
    FARPROC entry = runtime ? GetProcAddress(runtime, kRunImage) : nullptr;
    if (!entry) {
        std::wstring message = L"Cannot load " + dll + L". Extract the whole release again.";
        MessageBoxW(nullptr, message.c_str(), L"007 Nightfire", MB_ICONERROR);
        return 1;
    }
    return reinterpret_cast<RunImage>(reinterpret_cast<void*>(entry))(inst, show);
}
#else
#include <cstdio>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <string>
#include <vector>

#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <mach-o/dyld.h>
#else
#include <unistd.h>
#endif

namespace {

constexpr char kFirstImage[] = "nightfire";  // GameInfo::images' first exe name
constexpr char kRunImage[] = "RunImage";     // src/common/run_image.cpp

std::string ImageName(int argc, char** argv) {
    for (int i = 1; i + 1 < argc; i++) {
        if (std::strcmp(argv[i], "--image") == 0 && argv[i + 1][0] != '\0') return argv[i + 1];
    }
    return kFirstImage;
}

std::filesystem::path ExeFolder(const char* argv0) {
#ifdef __APPLE__
    uint32_t size = 0;
    _NSGetExecutablePath(nullptr, &size);
    std::vector<char> buf(size + 1, '\0');
    if (_NSGetExecutablePath(buf.data(), &size) == 0) {
        std::error_code ec;
        auto canonical = std::filesystem::weakly_canonical(buf.data(), ec);
        if (!ec) return canonical.parent_path();
        return std::filesystem::path(buf.data()).parent_path();
    }
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n > 0) {
        buf[n] = '\0';
        return std::filesystem::path(buf).parent_path();
    }
#endif
    return std::filesystem::path(argv0 ? argv0 : ".").parent_path();
}

void ShowLoadError(const std::string& message) {
    std::fprintf(stderr, "007 Nightfire: %s\n", message.c_str());
#ifdef __APPLE__
    CFStringRef title = CFStringCreateWithCString(nullptr, "007 Nightfire", kCFStringEncodingUTF8);
    CFStringRef body = CFStringCreateWithCString(nullptr, message.c_str(), kCFStringEncodingUTF8);
    if (title && body) {
        CFOptionFlags response = 0;
        CFUserNotificationDisplayAlert(0, kCFUserNotificationStopAlertLevel, nullptr, nullptr, nullptr, title, body,
                                       CFSTR("OK"), nullptr, nullptr, &response);
    }
    if (title) CFRelease(title);
    if (body) CFRelease(body);
#endif
}

}  // namespace

int main(int argc, char** argv) {
    using RunImageFn = int (*)(int, char**);
    std::string image = ImageName(argc, argv);
#ifdef __APPLE__
    std::filesystem::path lib = ExeFolder(argv[0]) / ("lib" + image + "Runtime.dylib");
#else
    std::filesystem::path lib = ExeFolder(argv[0]) / ("lib" + image + "Runtime.so");
#endif
    void* runtime = dlopen(lib.c_str(), RTLD_NOW | RTLD_GLOBAL);
    void* entry = runtime ? dlsym(runtime, kRunImage) : nullptr;
    if (!entry) {
        const char* err = dlerror();
        std::string message = "Cannot load " + lib.string() + ".";
        if (err) message += std::string("\n\n") + err;
        ShowLoadError(message);
        return 1;
    }
    return reinterpret_cast<RunImageFn>(entry)(argc, argv);
}
#endif
