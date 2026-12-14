// what nightfire calls in the image runtime it loaded (src/launcher/main.cpp)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR line, int show);  // the SDK's app/main.cpp

extern "C" __declspec(dllexport) int RunImage(HINSTANCE inst, int show) {
    return wWinMain(inst, nullptr, GetCommandLineW(), show);
}
#else
#include "app/app.h"

extern "C" __attribute__((visibility("default"))) int RunImage(int argc, char** argv) {
    return app::RunHostMain(argc, argv);
}
#endif
