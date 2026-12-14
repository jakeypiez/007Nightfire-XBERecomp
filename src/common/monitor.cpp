#include "common/monitor.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iterator>
#include <mutex>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <SDL3/SDL.h>
#endif

#include "common/options.h"

namespace game {

namespace {

// the setting, copied under the panel's lock
std::string Monitor() {
    std::lock_guard lock(app::UiLock());
    return Opt().monitor;
}

#ifdef _WIN32
// the primary for empty or one not connected
HMONITOR MonitorHandle(const std::string& device) {
    struct Find {
        std::wstring device;
        HMONITOR found;
    } find{std::wstring(device.begin(), device.end()), nullptr};
    auto match = [](HMONITOR mon, HDC, LPRECT, LPARAM p) -> BOOL {
        auto* f = reinterpret_cast<Find*>(p);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (GetMonitorInfoW(mon, &mi) && f->device == mi.szDevice) f->found = mon;
        return !f->found;
    };
    if (!device.empty()) EnumDisplayMonitors(nullptr, nullptr, match, LPARAM(&find));
    return find.found ? find.found : MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
}

// the host restores a fullscreen mode only on the window's monitor, so the one left behind is restored here
void EnsureDesktopMode(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    DEVMODEW current{};
    current.dmSize = sizeof(current);
    DEVMODEW desktop{};
    desktop.dmSize = sizeof(desktop);
    if (!GetMonitorInfoW(mon, &mi)) return;
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &current)) return;
    if (!EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &desktop)) return;
    if (current.dmPelsWidth == desktop.dmPelsWidth && current.dmPelsHeight == desktop.dmPelsHeight) return;
    ChangeDisplaySettingsExW(mi.szDevice, nullptr, nullptr, 0, nullptr);
}
#else
SDL_DisplayID DisplayIdFor(const std::string& device) {
    int count = 0;
    SDL_DisplayID* ids = SDL_GetDisplays(&count);
    SDL_DisplayID found = 0;
    if (ids) {
        for (int i = 0; i < count; i++) {
            if ("DISPLAY" + std::to_string(i + 1) == device) {
                found = ids[i];
                break;
            }
        }
        SDL_free(ids);
    }
    return found ? found : SDL_GetPrimaryDisplay();
}
#endif

}  // namespace

std::vector<Display> Displays() {
    std::vector<Display> out;
#ifdef _WIN32
    auto add = [](HMONITOR mon, HDC, LPRECT, LPARAM list) -> BOOL {
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (!GetMonitorInfoW(mon, &mi) || !EnumDisplaySettingsW(mi.szDevice, ENUM_REGISTRY_SETTINGS, &dm)) return TRUE;
        // no saved mode yet, as on a monitor just connected
        if (!dm.dmPelsWidth && !EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm)) return TRUE;
        Display d{std::string(), 0, {dm.dmPelsWidth, dm.dmPelsHeight}, (mi.dwFlags & MONITORINFOF_PRIMARY) != 0};
        for (const wchar_t* c = mi.szDevice; *c; c++) d.device += char(*c);
        size_t digits = d.device.find_last_not_of("0123456789") + 1;
        d.number = digits < d.device.size() ? std::atoi(d.device.c_str() + digits) : 0;
        reinterpret_cast<std::vector<Display>*>(list)->push_back(d);
        return TRUE;
    };
    EnumDisplayMonitors(nullptr, nullptr, add, LPARAM(&out));
    std::sort(out.begin(), out.end(), [](const Display& a, const Display& b) { return a.number < b.number; });
#else
    SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    int count = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&count)) {
        for (int i = 0; i < count; i++) {
            const SDL_DisplayMode* dm = SDL_GetDesktopDisplayMode(ids[i]);
            if (!dm) continue;
            float scale = dm->pixel_density > 0.0f ? dm->pixel_density : 1.0f;
            app::Mode mode{uint32_t(std::lround(dm->w * scale)), uint32_t(std::lround(dm->h * scale))};
            out.push_back({"DISPLAY" + std::to_string(i + 1), i + 1, mode, ids[i] == primary});
        }
        SDL_free(ids);
    }
#endif
    return out;
}

void UpdateWindowMonitor(void* window) {
#ifdef _WIN32
    HWND hwnd = static_cast<HWND>(window);
    HMONITOR target = MonitorHandle(Monitor());
    HMONITOR current = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
    if (target == current) return;
    // first: restoring the left monitor's mode can shift the target's rect
    EnsureDesktopMode(current);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(target, &mi)) return;
    const RECT& m = mi.rcMonitor;
    SetWindowPos(hwnd, nullptr, m.left, m.top, m.right - m.left, m.bottom - m.top, SWP_NOZORDER | SWP_NOACTIVATE);
#else
    SDL_Window* win = static_cast<SDL_Window*>(window);
    if (!win) return;
    SDL_DisplayID target = DisplayIdFor(Monitor());
    SDL_DisplayID current = SDL_GetDisplayForWindow(win);
    if (!target || target == current) return;
    SDL_Rect bounds{};
    if (!SDL_GetDisplayBounds(target, &bounds)) return;
    int w = 0, h = 0;
    SDL_GetWindowSize(win, &w, &h);
    SDL_SetWindowPosition(win, bounds.x + std::max(0, (bounds.w - w) / 2),
                          bounds.y + std::max(0, (bounds.h - h) / 2));
#endif
}

void UpdateSplashMonitor() {
#ifdef _WIN32
    // the splash is made on this thread, before the game window
    auto match = [](HWND hwnd, LPARAM p) -> BOOL {
        wchar_t name[64] = L"";
        GetClassNameW(hwnd, name, int(std::size(name)));
        std::wstring splash = std::wstring(app::kGame.name) + L"Splash";  // splash.cpp's window class
        if (splash != name) return TRUE;
        *reinterpret_cast<HWND*>(p) = hwnd;
        return FALSE;
    };
    HWND splash = nullptr;
    EnumThreadWindows(GetCurrentThreadId(), match, LPARAM(&splash));
    if (!splash) return;
    RECT r{};
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetWindowRect(splash, &r) || !GetMonitorInfoW(MonitorHandle(Monitor()), &mi)) return;
    const RECT& m = mi.rcMonitor;
    int x = m.left + (m.right - m.left - (r.right - r.left)) / 2;
    int y = m.top + (m.bottom - m.top - (r.bottom - r.top)) / 2;
    SetWindowPos(splash, nullptr, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
#else
    SDL_Window* splash = static_cast<SDL_Window*>(app::SplashWindow());
    if (!splash) return;
    SDL_DisplayID target = DisplayIdFor(Monitor());
    SDL_Rect bounds{};
    if (!target || !SDL_GetDisplayBounds(target, &bounds)) return;
    int w = 0, h = 0;
    SDL_GetWindowSize(splash, &w, &h);
    SDL_SetWindowPosition(splash, bounds.x + (bounds.w - w) / 2, bounds.y + (bounds.h - h) / 2);
#endif
}

}  // namespace game
