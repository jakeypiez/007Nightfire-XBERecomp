// the host: window, message loop, crash dumps; the game is described by app::kGame
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <dbghelp.h>
#include <timeapi.h>
#else
#include <SDL3/SDL.h>
#include <SDL3/SDL_vulkan.h>
#include <backends/imgui_impl_sdl3.h>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <execinfo.h>
#include <fcntl.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cwchar>
#include <thread>
#include <vector>

#include <imgui.h>
#ifdef _WIN32
#include <backends/imgui_impl_win32.h>
#endif

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"
#include "gpu/backend.h"
#include "image_symbols.h"
#include "kernel/kernel.h"

#ifdef _WIN32
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);
#endif

namespace app {

namespace {

#ifdef _WIN32
HWND g_hwnd = nullptr;
constexpr UINT kApplyDisplay = WM_APP + 1, kOpenWindow = WM_APP + 2;
bool g_mode_changed = false;
bool g_apply_posted = false;  // a display apply is waiting in the queue or running

// crash dump in CrashDumps beside the exe
LONG WINAPI WriteCrashDump(EXCEPTION_POINTERS* e) {
    // the dump holds no guest memory: the guest registers and return addresses go to the log
    if (kernel::Thread* t = kernel::Current(); e && t && t->ctx) {
        auto* r = e->ExceptionRecord;
        LOGE("exception %08lX at %p on guest thread %X", r->ExceptionCode, r->ExceptionAddress, t->id);
        if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r->NumberParameters >= 2) {
            uint64_t va = r->ExceptionInformation[1], g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            LOGE("  %s %llX, guest %08llX", r->ExceptionInformation[0] ? "write" : "read", (unsigned long long)va,
                 (unsigned long long)(va - g));
        }
        kernel::LogGuestStack(*t->ctx, 256);
    }
    auto dir = ExeDir() / "CrashDumps";
    CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"%ls.%04u.%02u.%02u_%02u.%02u.%02u.dmp", kGame.name, t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute,
             t.wSecond);
    HANDLE f = CreateFileW((dir / name).c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return EXCEPTION_CONTINUE_SEARCH;
    MINIDUMP_EXCEPTION_INFORMATION info{GetCurrentThreadId(), e, FALSE};
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), f,
                      MINIDUMP_TYPE(MiniDumpWithDataSegs | MiniDumpWithHandleData | MiniDumpWithThreadInfo |
                                    MiniDumpWithUnloadedModules | MiniDumpWithIndirectlyReferencedMemory),
                      e ? &info : nullptr, nullptr, nullptr);
    CloseHandle(f);
    logx::Flush();
    return EXCEPTION_CONTINUE_SEARCH;
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
}

// window thread only
void ApplyNow() {
    const Settings& s = Get();
    HMONITOR mon = MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    if (g_mode_changed) {
        ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
        g_mode_changed = false;
    }
    Mode out = Output();
    LONG_PTR visible = IsWindowVisible(g_hwnd) ? WS_VISIBLE : 0;  // a window held back for a splash or handover stays so
    DEVMODEW desktop{};
    desktop.dmSize = sizeof(desktop);
    EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &desktop);
    // the desktop's own size is no mode change: switching to it anyway blanks the screen for nothing
    if (s.display_mode == DisplayMode::Fullscreen && s.width && s.height &&
        (s.width != desktop.dmPelsWidth || s.height != desktop.dmPelsHeight)) {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        dm.dmPelsWidth = s.width;
        dm.dmPelsHeight = s.height;
        dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT;
        g_mode_changed = ChangeDisplaySettingsExW(mi.szDevice, &dm, nullptr, CDS_FULLSCREEN, nullptr) == DISP_CHANGE_SUCCESSFUL;
        GetMonitorInfoW(mon, &mi);
    }
    if (s.display_mode == DisplayMode::Windowed) {
        RECT r{0, 0, LONG(out.width), LONG(out.height)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        int w = r.right - r.left, h = r.bottom - r.top;
        const RECT& a = mi.rcWork;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_OVERLAPPEDWINDOW | visible);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, a.left + (a.right - a.left - w) / 2, a.top + (a.bottom - a.top - h) / 2, w, h,
                     SWP_FRAMECHANGED);
    } else {
        const RECT& m = mi.rcMonitor;
        SetWindowLongPtrW(g_hwnd, GWL_STYLE, WS_POPUP | visible);
        SetWindowPos(g_hwnd, HWND_NOTOPMOST, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_FRAMECHANGED);
    }
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    {
        std::lock_guard lock(UiLock());
        if (ImGui::GetCurrentContext() && ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return 1;
    }
    if (intptr_t result = 0; kGame.message && kGame.message(hwnd, msg, wp, lp, &result)) return result;
    switch (msg) {
        case WM_KEYDOWN:
            if (wp == VK_F3) DumpThreads();
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) == WA_INACTIVE) {
                // a changed display mode steps aside for the desktop, minimized, and comes back on return; not while
                // handing over to the next instance, which runs in the same mode
                if (g_mode_changed && !kernel::g_relaunching) {
                    MONITORINFOEXW mi{};
                    mi.cbSize = sizeof(mi);
                    GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi);
                    ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
                    g_mode_changed = false;
                    ShowWindow(hwnd, SW_MINIMIZE);
                }
            } else if (Get().display_mode == DisplayMode::Fullscreen && Get().width && Get().height && !g_mode_changed &&
                       IsWindowVisible(hwnd) && !g_apply_posted) {
                // once: restoring the window activates it again from inside the apply, and a second apply switched
                // the mode back and forth, after which presents were not taken for a while (the game stood still
                // until the next alt-tab)
                g_apply_posted = true;
                PostMessageW(hwnd, kApplyDisplay, 0, 0);
            }
            break;
        case kApplyDisplay:
            if (IsIconic(hwnd)) ShowWindow(hwnd, SW_RESTORE);
            ApplyNow();
            g_apply_posted = false;
            return 0;
        case kOpenWindow:
            CloseSplash();
            if (wp) ApplyNow();
            ShowWindow(hwnd, SW_SHOW);
            SetForegroundWindow(hwnd);
            return 0;
        case WM_CLOSE:
            DestroyWindow(hwnd);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}
#else
std::vector<std::string> g_args;
SDL_Window* g_window = nullptr;
SDL_Window* g_splash_window = nullptr;
std::thread::id g_main_thread;
uint32_t g_user_event = 0;

std::atomic<bool> g_visible{false};
std::atomic<bool> g_ever_shown{false};
std::atomic<bool> g_focused{false};
std::atomic<bool> g_minimized{false};
std::atomic<int> g_pixel_w{1280}, g_pixel_h{720};
std::atomic<int> g_logical_w{1280}, g_logical_h{720};
std::atomic<uint32_t> g_display_id{0};

std::mutex g_open_lock;
std::condition_variable g_open_cv;
bool g_open_done = false;

enum UserCode : int32_t {
    kEvApplyDisplay = 1,
    kEvOpenWindow = 2,
    kEvClose = 3,
    kEvSetCursor = 4,
    kEvRelativeMouse = 5,
    kEvTextInput = 6,
};

void PushUserEvent(int32_t code, void* data1 = nullptr, void* data2 = nullptr) {
    if (!g_user_event) return;
    SDL_Event ev{};
    ev.type = g_user_event;
    ev.user.code = code;
    ev.user.data1 = data1;
    ev.user.data2 = data2;
    SDL_PushEvent(&ev);
}

void SyncWindowMetrics() {
    if (!g_window) return;
    int pw = 0, ph = 0, lw = 0, lh = 0;
    SDL_GetWindowSizeInPixels(g_window, &pw, &ph);
    SDL_GetWindowSize(g_window, &lw, &lh);
    if (pw > 0 && ph > 0) {
        g_pixel_w.store(pw, std::memory_order_relaxed);
        g_pixel_h.store(ph, std::memory_order_relaxed);
    }
    if (lw > 0 && lh > 0) {
        g_logical_w.store(lw, std::memory_order_relaxed);
        g_logical_h.store(lh, std::memory_order_relaxed);
    }
    SDL_DisplayID id = SDL_GetDisplayForWindow(g_window);
    if (id) g_display_id.store(uint32_t(id), std::memory_order_relaxed);
    SDL_WindowFlags flags = SDL_GetWindowFlags(g_window);
    bool shown = !(flags & SDL_WINDOW_HIDDEN);
    if (shown) g_ever_shown.store(true, std::memory_order_relaxed);
    g_visible.store(shown, std::memory_order_relaxed);
    g_minimized.store((flags & SDL_WINDOW_MINIMIZED) != 0, std::memory_order_relaxed);
    g_focused.store((flags & SDL_WINDOW_INPUT_FOCUS) != 0 && !(flags & SDL_WINDOW_MINIMIZED) && shown,
                    std::memory_order_relaxed);
}

void ReleaseDesktopInput() {
    static SDL_Cursor* arrow = nullptr;
    if (!arrow) arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
    if (g_window) {
        SDL_SetWindowRelativeMouseMode(g_window, false);
        SDL_StopTextInput(g_window);
    }
    if (arrow) SDL_SetCursor(arrow);
    SDL_ShowCursor();
}

void DumpThreads() {
    gpu::g_capture = true;
    for (auto& t : kernel::Threads())
        if (t->ctx) {
            LOGI("thread %X", t->id);
            kernel::LogGuestStack(*t->ctx, 32);
        }
}

void CrashSignalHandler(int sig, siginfo_t* info, void*) {
    if (kernel::Thread* t = kernel::Current(); t && t->ctx) {
        LOGE("signal %d at %p on guest thread %X", sig, info ? info->si_addr : nullptr, t->id);
        if (info && kernel::g_base) {
            uint64_t va = uint64_t(reinterpret_cast<uintptr_t>(info->si_addr));
            uint64_t g = uint64_t(reinterpret_cast<uintptr_t>(kernel::g_base));
            if (va >= g && va < g + (1ull << 32))
                LOGE("  guest %08llX", (unsigned long long)(va - g));
        }
        kernel::LogGuestStack(*t->ctx, 256);
    }
    std::error_code ec;
    auto dir = ExeDir() / "CrashDumps";
    std::filesystem::create_directories(dir, ec);
    std::time_t now = std::time(nullptr);
    std::tm tm{};
    localtime_r(&now, &tm);
    char name[96];
    std::snprintf(name, sizeof(name), "%s.%04d.%02d.%02d_%02d.%02d.%02d.log",
                  WideToUtf8(kGame.name).c_str(), tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    int fd = open((dir / name).c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd >= 0) {
        char header[160];
        int n = std::snprintf(header, sizeof(header), "Signal %d addr=%p\n", sig, info ? info->si_addr : nullptr);
        if (n > 0) (void)write(fd, header, size_t(n));
        void* frames[64];
        int count = backtrace(frames, 64);
        backtrace_symbols_fd(frames, count, fd);
        close(fd);
    }
    logx::Flush();
    std::signal(sig, SIG_DFL);
    raise(sig);
}

void InstallCrashHandlers() {
    struct sigaction sa{};
    sa.sa_sigaction = CrashSignalHandler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    sigemptyset(&sa.sa_mask);
    for (int sig : {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE}) sigaction(sig, &sa, nullptr);
}

void ApplyNow() {
    if (!g_window) return;
    if (kGame.message) {
        intptr_t res = 0;
        kGame.message(g_window, kMsgApplyDisplay, 0, 0, &res);
    }
    const Settings& s = Get();
    SDL_DisplayID disp = SDL_GetDisplayForWindow(g_window);
    if (!disp) disp = SDL_GetPrimaryDisplay();
    const SDL_DisplayMode* desktop = disp ? SDL_GetDesktopDisplayMode(disp) : nullptr;
    float scale = (desktop && desktop->pixel_density > 0.0f) ? desktop->pixel_density : 1.0f;
    Mode out = Output();

    if (s.display_mode == DisplayMode::Windowed) {
        SDL_SetWindowFullscreen(g_window, false);
        SDL_SetWindowBordered(g_window, true);
        SDL_Rect usable{};
        bool have_usable = disp && SDL_GetDisplayUsableBounds(disp, &usable) && usable.w > 0 && usable.h > 0;
        int lw = 0, lh = 0;
        if (s.width && s.height) {
            lw = std::max(320, int(std::lround(out.width / scale)));
            lh = std::max(240, int(std::lround(out.height / scale)));
            if (have_usable) {
                lw = std::min(lw, std::max(320, usable.w - 32));
                lh = std::min(lh, std::max(240, usable.h - 48));
            }
        } else if (have_usable) {
            // Auto resolution in Windowed mode: fit a clean 16:9 window inside the usable desktop area
            int max_w = std::max(640, int(usable.w * 0.82));
            int max_h = std::max(360, int(usable.h * 0.82));
            lw = std::min(max_w, max_h * 16 / 9);
            lh = lw * 9 / 16;
        } else {
            lw = 1280;
            lh = 720;
        }
        SDL_SetWindowSize(g_window, lw, lh);
        if (have_usable) {
            int x = usable.x + std::max(0, (usable.w - lw) / 2);
            int y = usable.y + std::max(0, (usable.h - lh) / 2);
            SDL_SetWindowPosition(g_window, x, y);
        }
    } else if (s.display_mode == DisplayMode::Fullscreen && s.width && s.height && disp) {
        SDL_DisplayMode picked{};
        bool found = false;
        int count = 0;
        if (SDL_DisplayMode** modes = SDL_GetFullscreenDisplayModes(disp, &count)) {
            for (int i = 0; i < count; i++) {
                const SDL_DisplayMode* m = modes[i];
                float ms = m->pixel_density > 0.0f ? m->pixel_density : 1.0f;
                uint32_t mw = uint32_t(std::lround(m->w * ms));
                uint32_t mh = uint32_t(std::lround(m->h * ms));
                if (mw == s.width && mh == s.height) {
                    picked = *m;
                    found = true;
                    break;
                }
            }
            SDL_free(modes);
        }
        SDL_SetWindowFullscreenMode(g_window, found ? &picked : nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    } else {
        // Borderless desktop fullscreen
        SDL_SetWindowFullscreenMode(g_window, nullptr);
        SDL_SetWindowFullscreen(g_window, true);
    }
    SyncWindowMetrics();
}

void OpenWindowNow(bool apply) {
    CloseSplash();
    if (apply) ApplyNow();
    if (g_window) {
        SDL_ShowWindow(g_window);
        SDL_RaiseWindow(g_window);
        SyncWindowMetrics();
    }
}
#endif

}  // namespace

#ifndef _WIN32
void SetCommandLine(int argc, char** argv) {
    g_args.clear();
    for (int i = 0; i < argc; i++) g_args.emplace_back(argv[i] ? argv[i] : "");
}

const std::vector<std::string>& CommandLineArgs() { return g_args; }

std::string WideToUtf8(const wchar_t* s) {
    if (!s) return {};
    std::string out;
    for (; *s; ++s) {
        uint32_t cp = uint32_t(*s);
        if (cp < 0x80) {
            out.push_back(char(cp));
        } else if (cp < 0x800) {
            out.push_back(char(0xC0 | (cp >> 6)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else if (cp < 0x10000) {
            out.push_back(char(0xE0 | (cp >> 12)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        } else {
            out.push_back(char(0xF0 | (cp >> 18)));
            out.push_back(char(0x80 | ((cp >> 12) & 0x3F)));
            out.push_back(char(0x80 | ((cp >> 6) & 0x3F)));
            out.push_back(char(0x80 | (cp & 0x3F)));
        }
    }
    return out;
}

std::wstring Utf8ToWide(const std::string& s) {
    std::wstring out;
    size_t i = 0;
    while (i < s.size()) {
        uint8_t c = uint8_t(s[i]);
        uint32_t cp = 0;
        if (c < 0x80) {
            cp = c;
            i += 1;
        } else if ((c & 0xE0) == 0xC0 && i + 1 < s.size()) {
            cp = ((c & 0x1F) << 6) | (uint8_t(s[i + 1]) & 0x3F);
            i += 2;
        } else if ((c & 0xF0) == 0xE0 && i + 2 < s.size()) {
            cp = ((c & 0x0F) << 12) | ((uint8_t(s[i + 1]) & 0x3F) << 6) | (uint8_t(s[i + 2]) & 0x3F);
            i += 3;
        } else if ((c & 0xF8) == 0xF0 && i + 3 < s.size()) {
            cp = ((c & 0x07) << 18) | ((uint8_t(s[i + 1]) & 0x3F) << 12) | ((uint8_t(s[i + 2]) & 0x3F) << 6) |
                 (uint8_t(s[i + 3]) & 0x3F);
            i += 4;
        } else {
            cp = c;
            i += 1;
        }
        out.push_back(wchar_t(cp));
    }
    return out;
}

void RequestClose() { PushUserEvent(kEvClose); }
void PostRefreshCursor() { PushUserEvent(kEvSetCursor); }
void RequestRelativeMouse(bool enabled) { PushUserEvent(kEvRelativeMouse, reinterpret_cast<void*>(uintptr_t(enabled ? 1 : 0))); }
void RequestTextInput(bool enabled) { PushUserEvent(kEvTextInput, reinterpret_cast<void*>(uintptr_t(enabled ? 1 : 0))); }
void* SplashWindow() { return g_splash_window; }
void SetSplashWindow(void* window) { g_splash_window = static_cast<SDL_Window*>(window); }
bool WindowVisible() { return g_ever_shown.load(std::memory_order_relaxed); }
bool WindowFocused() { return g_focused.load(std::memory_order_relaxed) && !g_minimized.load(std::memory_order_relaxed); }
bool WindowMinimized() { return g_minimized.load(std::memory_order_relaxed); }
void GetClientPixelSize(int& width, int& height) {
    width = g_pixel_w.load(std::memory_order_relaxed);
    height = g_pixel_h.load(std::memory_order_relaxed);
}
void GetClientLogicalSize(int& width, int& height) {
    width = g_logical_w.load(std::memory_order_relaxed);
    height = g_logical_h.load(std::memory_order_relaxed);
}
uint32_t WindowDisplayId() { return g_display_id.load(std::memory_order_relaxed); }
#endif

std::filesystem::path ExeDir() {
#ifdef _WIN32
    wchar_t p[MAX_PATH];
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    return std::filesystem::path(p).parent_path();
#elif defined(__APPLE__)
    static const std::filesystem::path dir = [] {
        uint32_t size = 0;
        _NSGetExecutablePath(nullptr, &size);
        std::vector<char> buf(size + 1, '\0');
        if (_NSGetExecutablePath(buf.data(), &size) == 0) {
            std::error_code ec;
            auto canon = std::filesystem::weakly_canonical(buf.data(), ec);
            if (!ec) return canon.parent_path();
            return std::filesystem::path(buf.data()).parent_path();
        }
        return std::filesystem::current_path();
    }();
    return dir;
#else
    static const std::filesystem::path dir = [] {
        char buf[4096] = {};
        ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
        if (n > 0) return std::filesystem::path(std::string(buf, size_t(n))).parent_path();
        return std::filesystem::current_path();
    }();
    return dir;
#endif
}

int Instance() {
    static const int n = [] {
#ifdef _WIN32
        const wchar_t* p = std::wcsstr(GetCommandLineW(), L"--instance");
        return p ? std::max(0, std::min(8, _wtoi(p + 10))) : 0;
#else
        const auto& args = CommandLineArgs();
        for (size_t i = 1; i < args.size(); i++) {
            if (args[i] == "--instance" && i + 1 < args.size()) {
                return std::clamp(std::atoi(args[i + 1].c_str()), 0, 8);
            }
            if (args[i].rfind("--instance=", 0) == 0) {
                return std::clamp(std::atoi(args[i].c_str() + 11), 0, 8);
            }
        }
        return 0;
#endif
    }();
    return n;
}

void* Window() {
#ifdef _WIN32
    return g_hwnd;
#else
    return g_window;
#endif
}

std::recursive_mutex& UiLock() {
    static std::recursive_mutex m;
    return m;
}

void ApplyDisplay() {
#ifdef _WIN32
    PostMessageW(g_hwnd, kApplyDisplay, 0, 0);
#else
    PushUserEvent(kEvApplyDisplay);
#endif
}

void OpenGameWindow(bool apply) {
#ifdef _WIN32
    SendMessageW(g_hwnd, kOpenWindow, apply, 0);
#else
    if (std::this_thread::get_id() == g_main_thread) {
        OpenWindowNow(apply);
        return;
    }
    std::unique_lock lock(g_open_lock);
    g_open_done = false;
    PushUserEvent(kEvOpenWindow, reinterpret_cast<void*>(uintptr_t(apply ? 1 : 0)));
    g_open_cv.wait(lock, [] { return g_open_done; });
#endif
}

namespace {

// the game window's monitor's refresh rate, read again each second (a mode change, a move to another monitor); 0
// when unreadable
uint32_t RefreshRate() {
    static uint32_t rate = 0;
#ifdef _WIN32
    static ULONGLONG next = 0;
    if (ULONGLONG now = GetTickCount64(); now >= next) {
        next = now + 1000;
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW mode{};
        mode.dmSize = sizeof(mode);
        rate = GetMonitorInfoW(MonitorFromWindow(g_hwnd, MONITOR_DEFAULTTOPRIMARY), &mi) &&
                       EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmDisplayFrequency > 1
                   ? mode.dmDisplayFrequency
                   : 0;
    }
#else
    static uint64_t next = 0;
    uint64_t now = SDL_GetTicks();
    if (now >= next) {
        next = now + 1000;
        SDL_DisplayID id = WindowDisplayId();
        if (!id) id = SDL_GetPrimaryDisplay();
        const SDL_DisplayMode* dm = id ? SDL_GetCurrentDisplayMode(id) : nullptr;
        rate = (dm && dm->refresh_rate > 1.0f) ? uint32_t(std::lround(dm->refresh_rate)) : 60;
    }
#endif
    return rate;
}

}  // namespace

void Pace() {
    using clock = std::chrono::steady_clock;
    static clock::time_point next = clock::now();
    uint32_t cap = Get().fps_cap;
    if (cap == kFpsCapRefresh) cap = RefreshRate();
    auto now = clock::now();
    if (!cap) {
        next = now;
        return;
    }
    auto period = std::chrono::nanoseconds(1000000000ull / cap);
    next += period;
    if (next < now - period) next = now;
#ifdef _WIN32
    while (clock::now() + std::chrono::milliseconds(2) < next) Sleep(1);
#else
    while (clock::now() + std::chrono::milliseconds(2) < next)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
#endif
    while (clock::now() < next) std::this_thread::yield();
}

}  // namespace app

namespace {

#ifdef _WIN32
// relaunched: the previous instance's window (kernel::Relaunch), so this one opens on the same monitor
RECT StartRect() {
    RECT r{0, 0, 1280, 720};
    RECT from{};
    const wchar_t* p = std::wcsstr(GetCommandLineW(), L" --window ");
    if (p && swscanf(p + 10, L"%ld,%ld,%ld,%ld", &from.left, &from.top, &from.right, &from.bottom) == 4) r = from;
    return r;
}
#else
struct StartBounds {
    int x = SDL_WINDOWPOS_CENTERED;
    int y = SDL_WINDOWPOS_CENTERED;
    int w = 1280;
    int h = 720;
    bool positioned = false;
};

StartBounds StartRect() {
    StartBounds b{};
    const auto& args = app::CommandLineArgs();
    for (size_t i = 1; i + 1 < args.size(); i++) {
        if (args[i] == "--window") {
            int l = 0, t = 0, r = 0, bot = 0;
            if (std::sscanf(args[i + 1].c_str(), "%d,%d,%d,%d", &l, &t, &r, &bot) == 4 && r > l && bot > t) {
                b.x = l;
                b.y = t;
                b.w = r - l;
                b.h = bot - t;
                b.positioned = true;
            }
            break;
        }
    }
    return b;
}
#endif

}  // namespace

#ifdef _WIN32
int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR, int) {
    SetUnhandledExceptionFilter(app::WriteCrashDump);
    std::signal(SIGABRT, [](int) { app::WriteCrashDump(nullptr); });
    timeBeginPeriod(1);
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    // one log a session: a relaunch into another image carries on its predecessor's
    bool relaunched = std::wcsstr(GetCommandLineW(), L"--relaunched") != nullptr;
    std::string log = app::kGame.log;
    if (app::Instance() > 1) log += "-" + std::to_string(app::Instance());
    logx::Init((app::ExeDir() / "logs").string(), log, relaunched);
    app::Load();
    if (app::kGame.init) app::kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else app::LogSystem();

    app::GameFiles game;
    if (!app::FindGame(game)) return 1;
    if (!app::PrepareGameCode(game)) return 1;

    bool splash = app::OpenSplash(), handover = app::StartHandover();

    WNDCLASSEXW wc{sizeof(wc)};
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = app::WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = app::kGame.name;
    RegisterClassExW(&wc);
    RECT start = StartRect();
    app::g_hwnd = CreateWindowExW(0, wc.lpszClassName, app::kGame.title, WS_POPUP, start.left, start.top,
                                  start.right - start.left, start.bottom - start.top, nullptr, nullptr, inst, nullptr);
    // behind a splash the window stays hidden until the game's first frame; handed over, it is set up hidden
    if (handover) {
        app::ApplyNow();
    } else if (!splash) {
        app::ApplyNow();
        ShowWindow(app::g_hwnd, SW_SHOW);
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplWin32_Init(app::g_hwnd);

    input::Init();
    if (app::kGame.window) app::kGame.window(app::g_hwnd);
    std::wstring hdd = app::Instance() > 1 ? L"hdd" + std::to_wstring(app::Instance()) : L"hdd";
    if (app::Instance())
        SetWindowTextW(app::g_hwnd, (std::wstring(app::kGame.title) + L" [" + std::to_wstring(app::Instance()) + L"]").c_str());
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (app::ExeDir() / hdd).string())) {
        MessageBoxW(app::g_hwnd, L"The game failed to start, see the log in the logs folder.", app::kGame.short_title,
                    MB_ICONERROR);
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (app::g_mode_changed) ChangeDisplaySettingsW(nullptr, 0);
    logx::Flush();
    kernel::Shutdown(0);
}
#else
namespace app {

int RunHostMain(int argc, char** argv) {
    g_main_thread = std::this_thread::get_id();
    SetCommandLine(argc, argv);
    InstallCrashHandlers();

#ifdef __APPLE__
    // Keep borderless fullscreen on the regular macOS desktop Space so Cmd+Tab, Mission Control,
    // Cmd+H, and Cmd+M switch cleanly and instantaneously without Space-slide lag or swapchain storms.
    SDL_SetHint(SDL_HINT_VIDEO_MAC_FULLSCREEN_SPACES, "0");
    SDL_SetHint(SDL_HINT_MAC_PRESS_AND_HOLD, "0");
    SDL_SetHint(SDL_HINT_MAC_CTRL_CLICK_EMULATE_RIGHT_CLICK, "0");
#endif

    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO | SDL_INIT_GAMEPAD | SDL_INIT_EVENTS)) {
        std::fprintf(stderr, "SDL_Init failed: %s\n", SDL_GetError());
        return 1;
    }
    g_user_event = SDL_RegisterEvents(1);

    bool relaunched = false;
    for (const auto& arg : CommandLineArgs()) {
        if (arg == "--relaunched") relaunched = true;
    }
    std::string log = kGame.log;
    if (Instance() > 1) log += "-" + std::to_string(Instance());
    logx::Init((ExeDir() / "logs").string(), log, relaunched);
    Load();
    if (kGame.init) kGame.init();
    if (relaunched && !logx::kVerbose) LOGR("Relaunched: %s", IMAGE_XBE);
    else LogSystem();

    GameFiles game;
    if (!FindGame(game)) {
        logx::Flush();
        SDL_Quit();
        return 1;
    }
    if (!PrepareGameCode(game)) {
        logx::Flush();
        SDL_Quit();
        return 1;
    }

    bool splash = OpenSplash(), handover = StartHandover();

    StartBounds start = StartRect();
    std::string title = WideToUtf8(kGame.title);
    if (Instance()) title += " [" + std::to_string(Instance()) + "]";

#ifdef __APPLE__
    // Ensure Vulkan ICD + loader are discoverable by SDL_CreateWindow(..., SDL_WINDOW_VULKAN)
    if (!std::getenv("VK_ICD_FILENAMES") && !std::getenv("VK_DRIVER_FILES")) {
        std::filesystem::path icd_candidates[] = {
            ExeDir() / "MoltenVK_icd.json",
            ExeDir() / "vulkan/icd.d/MoltenVK_icd.json",
            "/opt/homebrew/etc/vulkan/icd.d/MoltenVK_icd.json",
            "/usr/local/etc/vulkan/icd.d/MoltenVK_icd.json",
        };
        std::error_code ec;
        for (const auto& p : icd_candidates) {
            if (std::filesystem::exists(p, ec)) {
                setenv("VK_ICD_FILENAMES", p.c_str(), 0);
                break;
            }
        }
    }
    {
        std::vector<std::filesystem::path> vk_candidates = {
            ExeDir() / "libvulkan.1.dylib",
            ExeDir() / "libvulkan.dylib",
            ExeDir() / "libMoltenVK.dylib",
        };
        if (const char* sdk = std::getenv("VULKAN_SDK"); sdk && *sdk)
            vk_candidates.push_back(std::filesystem::path(sdk) / "lib/libvulkan.1.dylib");
        vk_candidates.push_back("/opt/homebrew/lib/libvulkan.1.dylib");
        vk_candidates.push_back("/usr/local/lib/libvulkan.1.dylib");
        vk_candidates.push_back("/opt/homebrew/lib/libMoltenVK.dylib");
        vk_candidates.push_back("/usr/local/lib/libMoltenVK.dylib");
        std::error_code ec;
        bool loaded = false;
        for (const auto& p : vk_candidates) {
            if (std::filesystem::exists(p, ec) && SDL_Vulkan_LoadLibrary(p.c_str())) {
                loaded = true;
                break;
            }
        }
        if (!loaded) SDL_Vulkan_LoadLibrary(nullptr);
    }
#endif

    g_window = SDL_CreateWindow(title.c_str(), start.w, start.h,
                                SDL_WINDOW_VULKAN | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY |
                                    SDL_WINDOW_HIDDEN);
    if (!g_window) {
        LOGE("SDL_CreateWindow failed: %s", SDL_GetError());
        logx::Flush();
        SDL_Quit();
        return 1;
    }
    if (start.positioned) SDL_SetWindowPosition(g_window, start.x, start.y);
    SyncWindowMetrics();
    if (kGame.message) {
        intptr_t res = 0;
        kGame.message(g_window, kMsgCreate, 0, 0, &res);
    }

    if (handover) {
        ApplyNow();
    } else if (!splash) {
        ApplyNow();
        SDL_ShowWindow(g_window);
        SDL_RaiseWindow(g_window);
        SyncWindowMetrics();
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui_ImplSDL3_InitForVulkan(g_window);

    input::Init();
    if (kGame.window) kGame.window(g_window);

    std::string hdd = Instance() > 1 ? "hdd" + std::to_string(Instance()) : "hdd";
    if (!kernel::Boot(std::move(game.xbe), IMAGE_XBE, game.dir.string(), (ExeDir() / hdd).string())) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, WideToUtf8(kGame.short_title).c_str(),
                                 "The game failed to start, see the log in the logs folder.", g_window);
        logx::Flush();
        SDL_Quit();
        return 1;
    }

    bool running = true;
    auto handle_event = [&](const SDL_Event& ev) {
        if (ev.type == g_user_event) {
            switch (ev.user.code) {
                case kEvApplyDisplay:
                    ApplyNow();
                    break;
                case kEvOpenWindow: {
                    OpenWindowNow(ev.user.data1 != nullptr);
                    std::lock_guard lock(g_open_lock);
                    g_open_done = true;
                    g_open_cv.notify_all();
                    break;
                }
                case kEvClose:
                    running = false;
                    break;
                case kEvSetCursor:
                    if (kGame.message) {
                        intptr_t res = 0;
                        kGame.message(g_window, kMsgSetCursor, 0, 0, &res);
                    }
                    break;
                case kEvRelativeMouse:
                    if (g_window) {
                        bool enable = ev.user.data1 != nullptr && WindowFocused() && !WindowMinimized();
                        SDL_SetWindowRelativeMouseMode(g_window, enable);
                    }
                    break;
                case kEvTextInput:
                    if (g_window) {
                        if (ev.user.data1 != nullptr && WindowFocused() && !WindowMinimized())
                            SDL_StartTextInput(g_window);
                        else
                            SDL_StopTextInput(g_window);
                    }
                    break;
            }
            return;
        }

        if (ev.type == SDL_EVENT_QUIT ||
            (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && g_window &&
             ev.window.windowID == SDL_GetWindowID(g_window))) {
            running = false;
            return;
        }

        {
            std::lock_guard lock(UiLock());
            if (ImGui::GetCurrentContext()) ImGui_ImplSDL3_ProcessEvent(&ev);
        }

        input::ProcessSdlEvent(&ev);

        if (ev.type == SDL_EVENT_WINDOW_RESIZED || ev.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED ||
            ev.type == SDL_EVENT_WINDOW_MOVED || ev.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED ||
            ev.type == SDL_EVENT_WINDOW_SHOWN || ev.type == SDL_EVENT_WINDOW_HIDDEN ||
            ev.type == SDL_EVENT_WINDOW_MINIMIZED || ev.type == SDL_EVENT_WINDOW_RESTORED ||
            ev.type == SDL_EVENT_WINDOW_OCCLUDED || ev.type == SDL_EVENT_WINDOW_EXPOSED ||
            ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED || ev.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            SyncWindowMetrics();
        }

        if (ev.type == SDL_EVENT_WINDOW_FOCUS_LOST || ev.type == SDL_EVENT_WINDOW_MINIMIZED ||
            ev.type == SDL_EVENT_WINDOW_HIDDEN || ev.type == SDL_EVENT_WINDOW_OCCLUDED) {
            ReleaseDesktopInput();
        } else if (ev.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
            if (!g_window || !SDL_GetWindowRelativeMouseMode(g_window)) {
                static SDL_Cursor* arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
                if (arrow) SDL_SetCursor(arrow);
                SDL_ShowCursor();
            }
        } else if (ev.type == SDL_EVENT_WINDOW_FOCUS_GAINED || ev.type == SDL_EVENT_WINDOW_RESTORED ||
                   ev.type == SDL_EVENT_WINDOW_SHOWN) {
            if (WindowFocused() && kGame.message) {
                intptr_t res = 0;
                kGame.message(g_window, kMsgSetCursor, 0, 0, &res);
            }
        }

#ifdef __APPLE__
        if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && (ev.key.mod & SDL_KMOD_GUI)) {
            if (ev.key.scancode == SDL_SCANCODE_Q) {
                running = false;
                return;
            }
            if (ev.key.scancode == SDL_SCANCODE_M && g_window) {
                ReleaseDesktopInput();
                SDL_MinimizeWindow(g_window);
                return;
            }
            if (ev.key.scancode == SDL_SCANCODE_RETURN && g_window) {
                Settings& s = Get();
                s.display_mode =
                    (s.display_mode == DisplayMode::Windowed) ? DisplayMode::Borderless : DisplayMode::Windowed;
                ApplyNow();
                Save();
                return;
            }
        }
#endif

        if (kGame.message) {
            intptr_t res = 0;
            if (kGame.message(g_window, kMsgSdlEvent, uintptr_t(&ev), 0, &res)) return;
        }

        if (ev.type == SDL_EVENT_KEY_DOWN && !ev.key.repeat && ev.key.scancode == SDL_SCANCODE_F3 &&
            !(ev.key.mod & (SDL_KMOD_GUI | SDL_KMOD_CTRL | SDL_KMOD_ALT))) {
            DumpThreads();
        }
    };

    while (running) {
        SDL_Event ev;
        if (SDL_WaitEventTimeout(&ev, 4)) {
            handle_event(ev);
            while (running && SDL_PollEvent(&ev)) handle_event(ev);
        }
        input::PollGamepadsMainThread();
    }

    logx::Flush();
    kernel::Shutdown(0);
    return 0;
}

}  // namespace app
#endif
