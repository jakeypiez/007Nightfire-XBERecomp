#include <cstdint>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include "core/win_compat.h"
#endif

#include "common/mouse_keyboard.h"
#include "driving/pause_menu.h"
#include "kernel/kernel.h"

// Driving turns the pad into actions through one table (0x51250), filled from the controls files for the mode: the one
// driving layout, or in a turret one of the eight on-foot layouts. Each key presses the channel the table in use gives
// its action, so a layout never moves a key.
namespace {

constexpr uint32_t kInputMaps = 0x1E45E8;  // an InputToAction a port: 0x51580's manager 0x1E45A0, + 0x48
constexpr uint32_t kActivePort = 0x244520;
constexpr uint32_t kPorts = 4;
// InputToAction: +0 channel count, +4 channels of 0x3C (+0 trigger count, +8 triggers of 0xC: method, threshold, action)
constexpr uint32_t kMapChannels = 4;
constexpr uint32_t kChannelSize = 0x3C;
constexpr uint32_t kChannelTriggers = 8;
constexpr uint32_t kTriggerSize = 0xC;
constexpr uint32_t kTriggerAction = 8;
// XBoxPadDevice's channels (0x51B40): LX LY RX RY, the analog buttons in the pad's order, then its button bits
constexpr int kAnalogChannel = 4;
constexpr int kDigitalChannel = 12;
constexpr uint32_t kChannelCount = 20;
constexpr int16_t kFull = 32767;

// the controls files' action names (table 0x1B6BA0)
enum Action : uint32_t {
    kSteer = 0x01,
    kSteerVertical = 0x02,
    kGas = 0x16,
    kBrake = 0x1A,
    kHandbrake = 0x1B,
    kFire = 0x1F,  // FIRESECONDARY, the chosen weapon; FIREPRIMARY is in no layout
    kPrevWeapon = 0x22,  // TOGGLESECONDARYUP
    kNextWeapon = 0x23,
    kGadget = 0x24,
    kCamera = 0x26,
    kLookBack = 0x29,
    kAimX = 0x2F,  // CAMROTATEX2: a turret's right stick, the same look as its left (0xB7AE0); driving has none
    kAimY = 0x30,
    kSpin = 0x32,
    kZoomIn = 0x35,
    kZoomOut = 0x36,
    kManualAim = 0x38,  // AIMZOOMRIGHT
    kReload = 0x3F,  // POVRELOAD
    kStart = 0x47,  // FRONTENDACTION_START: pauses and resumes (0xE0140)
};

struct Key {
    const char* id;
    Action action;
    int sign;  // on a stick, up and right positive
};
constexpr Key kKeys[] = {
    {"car_accelerate", kGas, 1},
    {"car_brake", kBrake, 1},
    {"car_steer_left", kSteer, -1},
    {"car_steer_right", kSteer, 1},
    {"car_steer_up", kSteerVertical, 1},
    {"car_steer_down", kSteerVertical, -1},
    {"car_handbrake", kHandbrake, 1},
    {"car_fire", kFire, 1},
    {"car_gadget", kGadget, 1},
    {"car_prev_weapon", kPrevWeapon, 1},
    {"car_next_weapon", kNextWeapon, 1},
    {"car_camera", kCamera, 1},
    {"car_look_back", kLookBack, 1},
    // a turret's, on the on-foot keys
    {"move_forward", kAimY, 1},
    {"move_back", kAimY, -1},
    {"strafe_left", kAimX, -1},
    {"strafe_right", kAimX, 1},
    {"look_up", kAimY, 1},
    {"look_down", kAimY, -1},
    {"look_left", kAimX, -1},
    {"look_right", kAimX, 1},
    {"aim", kManualAim, 1},
    {"reload", kReload, 1},
    {"crouch", kSpin, 1},
    {"zoom_in", kZoomIn, 1},
    {"zoom_out", kZoomOut, 1},
    {"car_pause", kStart, 1},
};

// not bindable, as on foot: the arrows are the dpad, Enter is A, Backspace is Back, the same in every layout; in the
// pause a click on a line is A and the right button B
constexpr int kDpadKeys[] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT};
constexpr int kAnalogA = 0;
constexpr int kAnalogB = 1;
constexpr uint16_t kBack = 0x20;
// in the pause the drive keys are the dpad too, in its order
constexpr const char* kPauseDpad[] = {"car_accelerate", "car_brake", "car_steer_left", "car_steer_right"};

// the channel the table in use gives the action, or -1 when this mode has none
int Channel(Action action) {
    uint32_t port = kernel::R32(kActivePort);
    uint32_t map = port < kPorts ? kernel::R32(kInputMaps + port * 4) : 0;
    if (!map) return -1;
    uint32_t channels = kernel::R32(map + kMapChannels);
    uint32_t count = kernel::R32(map);
    for (uint32_t c = 0; c < count && c < kChannelCount; c++) {
        uint32_t channel = channels + c * kChannelSize;
        uint32_t triggers = kernel::R32(channel + kChannelTriggers);
        for (uint32_t t = 0, n = kernel::R32(channel); t < n; t++)
            if (kernel::R32(triggers + t * kTriggerSize + kTriggerAction) == action) return int(c);
    }
    return -1;
}

bool Foreground() {
#ifdef _WIN32
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
#else
    return input::IsForeground();
#endif
}

bool Down(int vk) {
#ifdef _WIN32
    return GetAsyncKeyState(vk) < 0;
#else
    return input::IsKeyDown(vk);
#endif
}

// the pause shows the menu cursor; its buttons as the pad's
void PauseMouse(input::Pad& pad) {
    bool pause = driving::PauseShown();
    input::SetMenu(pause);
    if (!pause || !input::CursorShown() || !Foreground()) return;
    if (driving::ClickAccepts()) pad.analog[kAnalogA] = 0xFF;
    if (Down(VK_RBUTTON)) pad.analog[kAnalogB] = 0xFF;
}

// the drive keys step through the pause, Space is A and Shift is Back
void PauseKeys(input::Pad& pad) {
    if (!driving::PauseShown()) return;
    for (int i = 0; i < 4; i++)
        if (input::Held(kPauseDpad[i])) pad.buttons |= uint16_t(1u << i);
    if (Down(VK_SPACE)) pad.analog[kAnalogA] = 0xFF;
    if (Down(VK_SHIFT)) pad.buttons |= kBack;
}

}  // namespace

void DrivingSubMouse(input::Pad& pad);  // mouse.cpp

void input::ImageKeys(Pad& pad) {
    PauseMouse(pad);
    // in the pause only PAUSE MENU keeps its channel; a click there pressed FIRE's too
    bool pause = driving::PauseShown();
    int sticks[kAnalogChannel] = {};
    for (const Key& k : kKeys) {
        if (pause && k.action != kStart) continue;
        if (!Held(k.id)) continue;
        int c = Channel(k.action);
        if (c < 0) continue;
        if (c < kAnalogChannel) sticks[c] += k.sign;
        else if (c < kDigitalChannel) pad.analog[c - kAnalogChannel] = 0xFF;
        else pad.buttons |= uint16_t(1u << (c - kDigitalChannel));
    }
    int16_t* axes[kAnalogChannel] = {&pad.lx, &pad.ly, &pad.rx, &pad.ry};
    for (int i = 0; i < kAnalogChannel; i++)
        if (sticks[i]) *axes[i] = sticks[i] > 0 ? kFull : int16_t(-kFull);
    DrivingSubMouse(pad);
    if (!Foreground()) return;
    for (int i = 0; i < 4; i++)
        if (Down(kDpadKeys[i])) pad.buttons |= uint16_t(1u << i);
    if (Down(VK_RETURN)) pad.analog[kAnalogA] = 0xFF;
    if (Down(VK_BACK)) pad.buttons |= kBack;
    PauseKeys(pad);
}
