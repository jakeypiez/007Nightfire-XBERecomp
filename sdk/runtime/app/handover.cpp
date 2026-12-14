// A title may relaunch itself between the front end and a level (a quick reboot on the Xbox, a new process here).
// The old instance keeps its window up in kernel::Relaunch until this one has presented its first frames, so the
// kept picture stays on screen through the switch. Here the window is created hidden and opens at that point.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <cstdlib>
#include <unistd.h>
#endif

#include <atomic>

#include "app/app.h"
#include "core/log.h"
#include "kernel/kernel.h"

namespace app {

namespace {
#ifdef _WIN32
HANDLE g_ready = nullptr;
#else
int g_handover_fd = -1;
#endif
std::atomic<bool> g_handing{false};
}  // namespace

bool StartHandover() {
#ifdef _WIN32
    g_ready = OpenEventW(EVENT_MODIFY_STATE, FALSE, kernel::HandoverEvent(GetCurrentProcessId()).c_str());
    g_handing = g_ready != nullptr;
#else
    const auto& args = CommandLineArgs();
    for (size_t i = 1; i + 1 < args.size(); i++) {
        if (args[i] == "--handover-fd") {
            g_handover_fd = std::atoi(args[i + 1].c_str());
            break;
        }
    }
    g_handing = g_handover_fd >= 0;
#endif
    if (g_handing) LOGI("handover: the previous instance waits for the first frames");
    return g_handing;
}

bool HandingOver() { return g_handing; }

void FinishHandover() {
    if (!g_handing.exchange(false)) return;
    OpenGameWindow(false);
#ifdef _WIN32
    SetEvent(g_ready);
    CloseHandle(g_ready);
#else
    if (g_handover_fd >= 0) {
        char ok = 1;
        ssize_t ignored = write(g_handover_fd, &ok, 1);
        (void)ignored;
        close(g_handover_fd);
        g_handover_fd = -1;
    }
#endif
}

}  // namespace app
