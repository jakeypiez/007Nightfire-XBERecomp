// pause on focus loss: the game thread waits while the window is in the background or minimized
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <chrono>
#include <thread>
#endif

#include <mutex>

#include "app/app.h"
#include "audio/output.h"
#include "common/options.h"
#include "core/log.h"
#include "cpu/x86_ops.h"

namespace game {

namespace {

constexpr uint32_t kPollMs = 20;

std::mutex g_clock_lock;
uint64_t g_paused_ticks = 0;  // spent in focus pauses so far
uint64_t g_pause_start = 0;   // the count a pause started at, 0 while running

// a hidden window, behind the splash or for a handover, never pauses: it opens from the game thread
bool Unfocused() {
#ifdef _WIN32
    HWND hwnd = static_cast<HWND>(app::Window());
    if (!hwnd || !IsWindowVisible(hwnd)) return false;
    return GetForegroundWindow() != hwnd || IsIconic(hwnd);
#else
    if (!app::Window() || !app::WindowVisible()) return false;
    return !app::WindowFocused();
#endif
}

void HoldClock(bool held) {
    std::lock_guard<std::mutex> lock(g_clock_lock);
    uint64_t now = x86_rdtsc();
    if (held) {
        g_pause_start = now;
        return;
    }
    g_paused_ticks += now - g_pause_start;
    g_pause_start = 0;
}

}  // namespace

void WaitWhileUnfocused() {
    if (!Opt().pause_on_focus_loss || !Unfocused()) return;
    LOGR("focus lost: paused");
    HoldClock(true);
    audio::SetPaused(true);
    while (Opt().pause_on_focus_loss && Unfocused()) {
#ifdef _WIN32
        Sleep(kPollMs);
#else
        std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
#endif
    }
    audio::SetPaused(false);
    HoldClock(false);
    LOGR("focus back: resumed");
}

uint64_t GuestTicks() {
    std::lock_guard<std::mutex> lock(g_clock_lock);
    uint64_t now = g_pause_start ? g_pause_start : x86_rdtsc();
    return now - g_paused_ticks;
}

bool FocusPaused() {
    std::lock_guard<std::mutex> lock(g_clock_lock);
    return g_pause_start != 0;
}

}  // namespace game
