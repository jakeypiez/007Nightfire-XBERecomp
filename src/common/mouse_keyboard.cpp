// the keyboard and mouse as player 1's actions in the game
#include "common/mouse_keyboard.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <iterator>
#include <mutex>
#include <string_view>
#include <utility>
#include <vector>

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
#include "core/win_compat.h"
#endif

#include "app/app.h"
#include "common/aspect.h"
#include "common/menu.h"
#include "common/options.h"

namespace input {

namespace {

#ifdef _WIN32
HWND g_hwnd = nullptr;
#else
SDL_Window* g_window = nullptr;
std::array<std::atomic<bool>, 256> g_keys{};
std::atomic<bool> g_lshift{false}, g_rshift{false};
std::atomic<bool> g_lctrl{false}, g_rctrl{false};
std::atomic<bool> g_lalt{false}, g_ralt{false};
std::atomic<float> g_mouse_x{0.0f}, g_mouse_y{0.0f};
std::atomic<bool> g_want_rel{false};
#endif
std::atomic<int> g_dx{0};
std::atomic<int> g_dy{0};
std::atomic<uint64_t> g_take_ms{0};     // TakeMouse, asked every frame in play
std::atomic<uint64_t> g_capture_ms{0};  // PressedKey
std::atomic<bool> g_settle{false};
std::atomic<bool> g_keyboard{true};
std::atomic<bool> g_menu{false};
std::atomic<uint8_t> g_reload_bits{0};
std::atomic<uint8_t> g_action_bits{0};
constexpr uint8_t kHeld = 1;
constexpr uint8_t kPressed = 4;
constexpr uint64_t kPlayMs = 250;
constexpr uint64_t kTapMs = 80;
constexpr uint64_t kCaptureMs = 250;  // PressedKey asked this recently: a key capture is up
// The wheel binds as two keys, codes Windows leaves unassigned. A notch holds what is bound to it for one tap.
constexpr int kWheelUp = 0x0E;
constexpr int kWheelDown = 0x0F;
std::atomic<uint64_t> g_wheel_ms[2] = {};  // the last notch up, down
// the game's codename keyboard is up: the keys type its name instead of playing (src/game/name_entry.cpp)
std::atomic<uint64_t> g_typing_ms{0};  // SetTyping, asked every frame it is up
std::mutex g_typed_lock;
std::string g_typed;
constexpr size_t kMaxTyped = 16;
constexpr uint32_t kLastAscii = 0x7F;  // the game's font has nothing past it

uint64_t NowMs() {
    auto since = std::chrono::steady_clock::now().time_since_epoch();
    return uint64_t(std::chrono::duration_cast<std::chrono::milliseconds>(since).count()) + 1;
}

// A player's action values as the game's controller layout leaves them (0xDE720), the same for every layout: buttons
// 0 or 1, sticks -1 to 1.
enum Value {
    kTurn = 0,  // right positive
    kStrafe = 1,  // left positive
    kForward = 2,
    kLookX = 3,  // the look stick again, which moves the sight in manual aim
    kLookY = 4,
    kPitch = 5,  // up positive, before the game's Y-axis setting
    kZoom = 6,  // the dpad pair the zoom shares, down positive
    kJump = 7,
    kCrouch = 8,
    kFire = 9,
    kPrevGadget = 10,
    kNextGadget = 11,
    kAltFire = 12,
    kVision = 13,
    kPrevWeapon = 15,
    kNextWeapon = 16,
    kAim = 19,  // manual aim
    kAny = 25,  // A, B or start
    kMenuUp = 26,  // then down, left and right
    kStart = 30,
    kAccept = 31,
    kMenuY = 32,
    kMenuX = 33,
    kBack = 34,
};
static_assert(size_t(kBack) < kActionValues);

struct Target {
    Action action;
    int value;     // or one of the keys below, which add to no value
    float amount;  // added to the value while held
};
constexpr int kHostKey = -1;
// reload and action share value 14, which the game's reads of it learn from ReloadKey and ActionKey
constexpr int kReloadKey = -2;
constexpr int kActionKey = -3;
constexpr int kImageKey = -4;  // another image's own, which it reads through Held
constexpr int kWalk = -5;      // the move keys at kWalkSpeed while held
constexpr float kWalkSpeed = 0.5f;  // the stick half pushed
constexpr Target kActions[] = {
    {{"move_forward", "MOVE FORWARD", "W"}, kForward, 1},
    {{"move_back", "MOVE BACK", "S"}, kForward, -1},
    {{"strafe_left", "STRAFE LEFT", "A"}, kStrafe, 1},
    {{"strafe_right", "STRAFE RIGHT", "D"}, kStrafe, -1},
    {{"jump", "JUMP", "Space"}, kJump, 1},
    {{"crouch", "CROUCH", "C,Ctrl"}, kCrouch, 1},
    {{"walk", "WALK", "LAlt"}, kWalk, 0},
    {{"fire", "FIRE", "LMB"}, kFire, 1},
    {{"aim", "MANUAL AIM", "RMB"}, kAim, 1},
    {{"alt_fire", "ALT FIRE", "Z"}, kAltFire, 1},
    {{"reload", "RELOAD", "R"}, kReloadKey, 0},
    {{"action", "ACTION", "F"}, kActionKey, 0},
    {{"vision", "VISION MODE", "V"}, kVision, 1},
    {{"next_weapon", "NEXT WEAPON", "Wheel Down"}, kNextWeapon, 1},
    {{"prev_weapon", "PREVIOUS WEAPON", "Wheel Up"}, kPrevWeapon, 1},
    {{"zoom_in", "ZOOM IN", "Wheel Up"}, kZoom, -1},
    {{"zoom_out", "ZOOM OUT", "Wheel Down"}, kZoom, 1},
    {{"next_gadget", "NEXT GADGET", "E"}, kNextGadget, 1},
    {{"prev_gadget", "PREVIOUS GADGET", "Q"}, kPrevGadget, 1},
    {{"pause", "PAUSE MENU", "Escape"}, kStart, 1},
    {{"menu_x", "MENU BUTTON X", "X"}, kMenuX, 1},
    {{"menu_y", "MENU BUTTON Y", "Y"}, kMenuY, 1},
    {{"settings_panel", "SETTINGS PANEL", "F10"}, kHostKey, 0},
    {{"toggle_hud", "TOGGLE HUD", ""}, kHostKey, 0},
    {{"toggle_textures", "TOGGLE TEXTURE REPLACEMENT", ""}, kHostKey, 0},
    {{"noclip", "NOCLIP KEY", "F1"}, kHostKey, 0},  // on the debug page
    {{"look_up", "LOOK UP", "Up"}, kPitch, 1},
    {{"look_down", "LOOK DOWN", "Down"}, kPitch, -1},
    {{"look_left", "LOOK LEFT", "Left"}, kTurn, -1},
    {{"look_right", "LOOK RIGHT", "Right"}, kTurn, 1},
    // Driving.xbe's, the same key for any mode whose controls have the action
    {{"car_accelerate", "ACCELERATE", "W", "DRIVING"}, kImageKey, 0},
    {{"car_brake", "BRAKE / REVERSE", "S", "DRIVING"}, kImageKey, 0},
    {{"car_steer_left", "STEER LEFT", "A", "DRIVING"}, kImageKey, 0},
    {{"car_steer_right", "STEER RIGHT", "D", "DRIVING"}, kImageKey, 0},
    {{"car_steer_up", "STEER UP", "Shift", "DRIVING"}, kImageKey, 0},
    {{"car_steer_down", "STEER DOWN", "Ctrl", "DRIVING"}, kImageKey, 0},
    {{"car_handbrake", "HANDBRAKE", "Space", "DRIVING"}, kImageKey, 0},
    {{"car_fire", "FIRE", "LMB", "DRIVING"}, kImageKey, 0},
    {{"car_gadget", "USE GADGET", "RMB", "DRIVING"}, kImageKey, 0},
    {{"car_prev_weapon", "PREVIOUS WEAPON", "Q", "DRIVING"}, kImageKey, 0},
    {{"car_next_weapon", "NEXT WEAPON", "E", "DRIVING"}, kImageKey, 0},
    {{"car_camera", "CAMERA VIEW", "C", "DRIVING"}, kImageKey, 0},
    {{"car_look_back", "LOOK BACK", "Tab", "DRIVING"}, kImageKey, 0},
    {{"car_pause", "PAUSE MENU", "Escape", "DRIVING"}, kImageKey, 0},
};
constexpr size_t kCount = std::size(kActions);
constexpr size_t HostAction(std::string_view id) {
    size_t i = 0;
    while (kActions[i].action.id != id) i++;
    return i;
}
constexpr size_t kPanelAction = HostAction("settings_panel");
constexpr size_t kHudAction = HostAction("toggle_hud");
constexpr size_t kTexturesAction = HostAction("toggle_textures");
constexpr size_t kWalkAction = HostAction("walk");
// in the game's menus the move keys are the directions too, in kMenuUp's order
constexpr size_t kMenuMoves[] = {HostAction("move_forward"), HostAction("move_back"), HostAction("strafe_left"),
                                 HostAction("strafe_right")};
struct Name {
    int vk;
    const char* name;
};
constexpr Name kNames[] = {
    {VK_LBUTTON, "LMB"}, {VK_RBUTTON, "RMB"}, {VK_MBUTTON, "MMB"}, {VK_XBUTTON1, "Mouse4"}, {VK_XBUTTON2, "Mouse5"},
    {kWheelUp, "Wheel Up"}, {kWheelDown, "Wheel Down"},
    {VK_SPACE, "Space"}, {VK_RETURN, "Enter"}, {VK_ESCAPE, "Escape"}, {VK_BACK, "Backspace"}, {VK_TAB, "Tab"},
    {VK_SHIFT, "Shift"}, {VK_CONTROL, "Ctrl"}, {VK_LMENU, "LAlt"}, {VK_RMENU, "RAlt"}, {VK_MENU, "Alt"},
    {VK_CAPITAL, "CapsLock"},
    {VK_UP, "Up"}, {VK_DOWN, "Down"}, {VK_LEFT, "Left"}, {VK_RIGHT, "Right"},
    {VK_INSERT, "Insert"}, {VK_DELETE, "Delete"}, {VK_HOME, "Home"}, {VK_END, "End"},
    {VK_PRIOR, "PageUp"}, {VK_NEXT, "PageDown"},
    {'A', "A"}, {'B', "B"}, {'C', "C"}, {'D', "D"}, {'E', "E"}, {'F', "F"}, {'G', "G"}, {'H', "H"}, {'I', "I"},
    {'J', "J"}, {'K', "K"}, {'L', "L"}, {'M', "M"}, {'N', "N"}, {'O', "O"}, {'P', "P"}, {'Q', "Q"}, {'R', "R"},
    {'S', "S"}, {'T', "T"}, {'U', "U"}, {'V', "V"}, {'W', "W"}, {'X', "X"}, {'Y', "Y"}, {'Z', "Z"},
    {'0', "0"}, {'1', "1"}, {'2', "2"}, {'3', "3"}, {'4', "4"}, {'5', "5"}, {'6', "6"}, {'7', "7"}, {'8', "8"},
    {'9', "9"},
    {VK_F1, "F1"}, {VK_F2, "F2"}, {VK_F4, "F4"}, {VK_F5, "F5"}, {VK_F6, "F6"}, {VK_F7, "F7"},
    {VK_F8, "F8"}, {VK_F9, "F9"}, {VK_F10, "F10"}, {VK_F11, "F11"}, {VK_F12, "F12"},
    {VK_NUMPAD0, "Numpad0"}, {VK_NUMPAD1, "Numpad1"}, {VK_NUMPAD2, "Numpad2"}, {VK_NUMPAD3, "Numpad3"},
    {VK_NUMPAD4, "Numpad4"}, {VK_NUMPAD5, "Numpad5"}, {VK_NUMPAD6, "Numpad6"}, {VK_NUMPAD7, "Numpad7"},
    {VK_NUMPAD8, "Numpad8"}, {VK_NUMPAD9, "Numpad9"}, {VK_ADD, "NumpadPlus"}, {VK_SUBTRACT, "NumpadMinus"},
    {VK_MULTIPLY, "NumpadStar"}, {VK_DIVIDE, "NumpadSlash"}, {VK_DECIMAL, "NumpadPeriod"},
    {VK_OEM_3, "Backtick"}, {VK_OEM_MINUS, "Minus"}, {VK_OEM_PLUS, "Equals"}, {VK_OEM_4, "LBracket"},
    {VK_OEM_6, "RBracket"}, {VK_OEM_5, "Backslash"}, {VK_OEM_1, "Semicolon"}, {VK_OEM_7, "Quote"},
    {VK_OEM_COMMA, "Comma"}, {VK_OEM_PERIOD, "Period"}, {VK_OEM_2, "Slash"},
};

// not bindable: in the game's menus the arrows are the dpad, Enter accepts, Backspace backs out
constexpr int kFixed[] = {VK_UP, VK_DOWN, VK_LEFT, VK_RIGHT, VK_RETURN, VK_BACK};

#ifdef _WIN32
// US layout scan codes of the keys that move with the layout: a bind names the US key at that position
struct Position {
    int vk;
    UINT scan;
};
constexpr Position kPositions[] = {
    {'1', 0x02}, {'2', 0x03}, {'3', 0x04}, {'4', 0x05}, {'5', 0x06}, {'6', 0x07}, {'7', 0x08}, {'8', 0x09},
    {'9', 0x0A}, {'0', 0x0B}, {VK_OEM_MINUS, 0x0C}, {VK_OEM_PLUS, 0x0D},
    {'Q', 0x10}, {'W', 0x11}, {'E', 0x12}, {'R', 0x13}, {'T', 0x14}, {'Y', 0x15}, {'U', 0x16}, {'I', 0x17},
    {'O', 0x18}, {'P', 0x19}, {VK_OEM_4, 0x1A}, {VK_OEM_6, 0x1B},
    {'A', 0x1E}, {'S', 0x1F}, {'D', 0x20}, {'F', 0x21}, {'G', 0x22}, {'H', 0x23}, {'J', 0x24}, {'K', 0x25},
    {'L', 0x26}, {VK_OEM_1, 0x27}, {VK_OEM_7, 0x28}, {VK_OEM_3, 0x29}, {VK_OEM_5, 0x2B},
    {'Z', 0x2C}, {'X', 0x2D}, {'C', 0x2E}, {'V', 0x2F}, {'B', 0x30}, {'N', 0x31}, {'M', 0x32},
    {VK_OEM_COMMA, 0x33}, {VK_OEM_PERIOD, 0x34}, {VK_OEM_2, 0x35},
};
#else
struct SdlKeyMap {
    SDL_Scancode sc;
    int vk;
    bool positional;
};
constexpr SdlKeyMap kSdlKeys[] = {
    {SDL_SCANCODE_A, 'A', true}, {SDL_SCANCODE_B, 'B', true}, {SDL_SCANCODE_C, 'C', true},
    {SDL_SCANCODE_D, 'D', true}, {SDL_SCANCODE_E, 'E', true}, {SDL_SCANCODE_F, 'F', true},
    {SDL_SCANCODE_G, 'G', true}, {SDL_SCANCODE_H, 'H', true}, {SDL_SCANCODE_I, 'I', true},
    {SDL_SCANCODE_J, 'J', true}, {SDL_SCANCODE_K, 'K', true}, {SDL_SCANCODE_L, 'L', true},
    {SDL_SCANCODE_M, 'M', true}, {SDL_SCANCODE_N, 'N', true}, {SDL_SCANCODE_O, 'O', true},
    {SDL_SCANCODE_P, 'P', true}, {SDL_SCANCODE_Q, 'Q', true}, {SDL_SCANCODE_R, 'R', true},
    {SDL_SCANCODE_S, 'S', true}, {SDL_SCANCODE_T, 'T', true}, {SDL_SCANCODE_U, 'U', true},
    {SDL_SCANCODE_V, 'V', true}, {SDL_SCANCODE_W, 'W', true}, {SDL_SCANCODE_X, 'X', true},
    {SDL_SCANCODE_Y, 'Y', true}, {SDL_SCANCODE_Z, 'Z', true},
    {SDL_SCANCODE_1, '1', true}, {SDL_SCANCODE_2, '2', true}, {SDL_SCANCODE_3, '3', true},
    {SDL_SCANCODE_4, '4', true}, {SDL_SCANCODE_5, '5', true}, {SDL_SCANCODE_6, '6', true},
    {SDL_SCANCODE_7, '7', true}, {SDL_SCANCODE_8, '8', true}, {SDL_SCANCODE_9, '9', true},
    {SDL_SCANCODE_0, '0', true},
    {SDL_SCANCODE_MINUS, VK_OEM_MINUS, true}, {SDL_SCANCODE_EQUALS, VK_OEM_PLUS, true},
    {SDL_SCANCODE_LEFTBRACKET, VK_OEM_4, true}, {SDL_SCANCODE_RIGHTBRACKET, VK_OEM_6, true},
    {SDL_SCANCODE_BACKSLASH, VK_OEM_5, true}, {SDL_SCANCODE_SEMICOLON, VK_OEM_1, true},
    {SDL_SCANCODE_APOSTROPHE, VK_OEM_7, true}, {SDL_SCANCODE_GRAVE, VK_OEM_3, true},
    {SDL_SCANCODE_COMMA, VK_OEM_COMMA, true}, {SDL_SCANCODE_PERIOD, VK_OEM_PERIOD, true},
    {SDL_SCANCODE_SLASH, VK_OEM_2, true},
    {SDL_SCANCODE_SPACE, VK_SPACE, false}, {SDL_SCANCODE_RETURN, VK_RETURN, false},
    {SDL_SCANCODE_KP_ENTER, VK_RETURN, false}, {SDL_SCANCODE_ESCAPE, VK_ESCAPE, false},
    {SDL_SCANCODE_BACKSPACE, VK_BACK, false}, {SDL_SCANCODE_TAB, VK_TAB, false},
    {SDL_SCANCODE_LSHIFT, VK_SHIFT, false}, {SDL_SCANCODE_RSHIFT, VK_SHIFT, false},
    {SDL_SCANCODE_LCTRL, VK_CONTROL, false}, {SDL_SCANCODE_RCTRL, VK_CONTROL, false},
    {SDL_SCANCODE_LALT, VK_LMENU, false}, {SDL_SCANCODE_RALT, VK_RMENU, false},
    {SDL_SCANCODE_CAPSLOCK, VK_CAPITAL, false},
    {SDL_SCANCODE_UP, VK_UP, false}, {SDL_SCANCODE_DOWN, VK_DOWN, false},
    {SDL_SCANCODE_LEFT, VK_LEFT, false}, {SDL_SCANCODE_RIGHT, VK_RIGHT, false},
    {SDL_SCANCODE_INSERT, VK_INSERT, false}, {SDL_SCANCODE_DELETE, VK_DELETE, false},
    {SDL_SCANCODE_HOME, VK_HOME, false}, {SDL_SCANCODE_END, VK_END, false},
    {SDL_SCANCODE_PAGEUP, VK_PRIOR, false}, {SDL_SCANCODE_PAGEDOWN, VK_NEXT, false},
    {SDL_SCANCODE_F1, VK_F1, false}, {SDL_SCANCODE_F2, VK_F2, false}, {SDL_SCANCODE_F3, VK_F3, false},
    {SDL_SCANCODE_F4, VK_F4, false}, {SDL_SCANCODE_F5, VK_F5, false}, {SDL_SCANCODE_F6, VK_F6, false},
    {SDL_SCANCODE_F7, VK_F7, false}, {SDL_SCANCODE_F8, VK_F8, false}, {SDL_SCANCODE_F9, VK_F9, false},
    {SDL_SCANCODE_F10, VK_F10, false}, {SDL_SCANCODE_F11, VK_F11, false}, {SDL_SCANCODE_F12, VK_F12, false},
    {SDL_SCANCODE_KP_0, VK_NUMPAD0, false}, {SDL_SCANCODE_KP_1, VK_NUMPAD1, false},
    {SDL_SCANCODE_KP_2, VK_NUMPAD2, false}, {SDL_SCANCODE_KP_3, VK_NUMPAD3, false},
    {SDL_SCANCODE_KP_4, VK_NUMPAD4, false}, {SDL_SCANCODE_KP_5, VK_NUMPAD5, false},
    {SDL_SCANCODE_KP_6, VK_NUMPAD6, false}, {SDL_SCANCODE_KP_7, VK_NUMPAD7, false},
    {SDL_SCANCODE_KP_8, VK_NUMPAD8, false}, {SDL_SCANCODE_KP_9, VK_NUMPAD9, false},
    {SDL_SCANCODE_KP_PLUS, VK_ADD, false}, {SDL_SCANCODE_KP_MINUS, VK_SUBTRACT, false},
    {SDL_SCANCODE_KP_MULTIPLY, VK_MULTIPLY, false}, {SDL_SCANCODE_KP_DIVIDE, VK_DIVIDE, false},
    {SDL_SCANCODE_KP_PERIOD, VK_DECIMAL, false},
};

SDL_Scancode PositionalScancodeOf(int vk) {
    for (const SdlKeyMap& m : kSdlKeys)
        if (m.positional && m.vk == vk) return m.sc;
    return SDL_SCANCODE_UNKNOWN;
}
#endif

using Binds = std::array<std::vector<int>, kCount>;
std::mutex g_bind_lock;
Binds g_binds;

int Vk(const std::string& name) {
    for (const Name& n : kNames)
        if (_stricmp(n.name, name.c_str()) == 0) return n.vk;
    return 0;
}

const char* NameOf(int vk) {
    for (const Name& n : kNames)
        if (n.vk == vk) return n.name;
    return nullptr;
}

#ifdef _WIN32
UINT ScanOf(int vk) {
    for (const Position& p : kPositions)
        if (p.vk == vk) return p.scan;
    return 0;
}

// the keyboard layout the player types with, switched per window thread
HKL Layout() { return GetKeyboardLayout(GetWindowThreadProcessId(g_hwnd, nullptr)); }

// the key the current layout has at the bind's position
int LiveVk(int vk) {
    UINT scan = ScanOf(vk);
    if (!scan) return vk;
    UINT live = MapVirtualKeyExW(scan, MAPVK_VSC_TO_VK_EX, Layout());
    return live ? int(live) : vk;
}

// a key the window was sent, as the position bound to it
int PositionVk(int live) {
    if (NameOf(live) && !ScanOf(live)) return live;
    UINT scan = MapVirtualKeyExW(UINT(live), MAPVK_VK_TO_VSC, Layout());
    for (const Position& p : kPositions)
        if (p.scan == scan) return p.vk;
    return live;
}

// the key as the player's keyboard labels it
std::string Label(int vk) {
    int live = LiveVk(vk);
    if (live == vk) return NameOf(vk);
    bool alnum = (live >= 'A' && live <= 'Z') || (live >= '0' && live <= '9');
    if (alnum) return std::string(1, char(live));
    // the top bit flags a dead key
    UINT c = MapVirtualKeyExW(UINT(live), MAPVK_VK_TO_CHAR, Layout()) & 0x7FFF;
    // a comma would split the key list
    if (c == ',') return NameOf(VK_OEM_COMMA);
    if (c > ' ' && c < 0x7F) return std::string(1, char(c));
    return NameOf(vk);
}
#else
int PositionVk(int vk) { return vk; }

std::string Label(int vk) {
    SDL_Scancode sc = PositionalScancodeOf(vk);
    if (sc != SDL_SCANCODE_UNKNOWN) {
        SDL_Keycode key = SDL_GetKeyFromScancode(sc, SDL_KMOD_NONE, false);
        if (key >= 'a' && key <= 'z') return std::string(1, char(key - 'a' + 'A'));
        if ((key >= 'A' && key <= 'Z') || (key >= '0' && key <= '9')) return std::string(1, char(key));
        if (key == ',') return NameOf(VK_OEM_COMMA);
        if (key > ' ' && key < 0x7F) return std::string(1, char(key));
    }
    const char* n = NameOf(vk);
    return n ? n : "";
}
#endif

std::vector<int> Parse(const std::string& list) {
    std::vector<int> out;
    size_t start = 0;
    while (start <= list.size()) {
        size_t comma = list.find(',', start);
        if (comma == std::string::npos) comma = list.size();
        if (int vk = Vk(list.substr(start, comma - start))) out.push_back(vk);
        start = comma + 1;
    }
    return out;
}

// the saved names, or the player's labels for the panel
std::string Join(const std::vector<int>& vks, bool labels = false) {
    std::string s;
    for (int vk : vks) {
        if (!s.empty()) s += ',';
        s += labels ? Label(vk) : NameOf(vk);
    }
    return s;
}

#ifdef _WIN32
bool Foreground() { return g_hwnd && GetForegroundWindow() == g_hwnd; }
#else
bool Foreground() { return g_window && app::WindowFocused(); }
#endif
bool Active() { return Foreground() && !app::MenuOpen(); }
bool Wheel(int vk) { return vk == kWheelUp || vk == kWheelDown; }
bool Down(int vk) {
    if (Wheel(vk)) return NowMs() - g_wheel_ms[vk == kWheelDown] < kTapMs;
#ifdef _WIN32
    return GetAsyncKeyState(LiveVk(vk)) < 0;
#else
    return vk > 0 && vk < 256 && g_keys[size_t(vk)].load(std::memory_order_relaxed);
#endif
}
bool Mouse(int vk) {
    bool button = vk == VK_LBUTTON || vk == VK_RBUTTON || vk == VK_MBUTTON || vk == VK_XBUTTON1 || vk == VK_XBUTTON2;
    return button || Wheel(vk);
}
bool Play() { return NowMs() - g_take_ms < kPlayMs; }
bool KeyCaptureUp() { return NowMs() - g_capture_ms <= kCaptureMs; }
bool Typing() { return NowMs() - g_typing_ms < kPlayMs; }

// the cursor shows in the game's menus only while the keyboard and mouse are in use
void SetKeyboard(bool on) {
    if (g_keyboard.exchange(on) != on) app::RefreshCursor();
}

#ifdef _WIN32
void Clip() {
    RECT r;
    RECT cur;
    GetClientRect(g_hwnd, &r);
    MapWindowPoints(g_hwnd, nullptr, reinterpret_cast<POINT*>(&r), 2);
    if (!GetClipCursor(&cur) || !EqualRect(&r, &cur)) ClipCursor(&r);
}
#else
void SyncRelativeMouse() {
    bool want = Active() && Play() && !g_menu;
    if (g_want_rel.exchange(want, std::memory_order_relaxed) != want) {
        app::RequestRelativeMouse(want);
    }
}
#endif

// the action is bound to this key and no key capture wants it
bool HostKeyBound(size_t action, int vk) {
    if (KeyCaptureUp()) return false;
    std::lock_guard lock(g_bind_lock);
    const auto& b = g_binds[action];
    return std::find(b.begin(), b.end(), PositionVk(vk)) != b.end();
}

// keys held from before the game had the input wait for release; true once none is held
bool UpdateSettle(const Binds& binds) {
    if (!g_settle) return true;
    for (auto& b : binds)
        for (int vk : b)
            if (Down(vk)) return false;
    for (int vk : kFixed)
        if (Down(vk)) return false;
    g_settle = false;
    return true;
}

struct Use {
    bool reload = false;
    bool action = false;
    bool any = false;  // a bound key
};

bool Moves(int value) { return value == kForward || value == kStrafe; }

// default.xbe's walk (0xA9CF0): forward 0.005 + 0.1 f^2, back 0.005 + 0.075 f^2, strafe 0.075 s, each at most 0.1
constexpr float kMoveBase = 0.005f;
constexpr float kForwardCurve = 0.1f;
constexpr float kBackCurve = 0.075f;
constexpr float kStrafeRate = 0.075f;
constexpr float kMoveMost = 0.1f;

float ForwardSpeed(float forward) {
    float curve = forward > 0 ? kForwardCurve : kBackCurve;
    return std::min(kMoveBase + curve * forward * forward, kMoveMost);
}

// the forward amount the walk turns into this speed
float ForwardFor(float speed, bool back) {
    float curve = back ? kBackCurve : kForwardCurve;
    return std::sqrt(std::max(speed - kMoveBase, 0.0f) / curve);
}

// a move key and a strafe key together go as fast as the faster of the two alone, in the direction they gave
void LimitDiagonal(float* values) {
    float forward = values[kForward];
    float strafe = values[kStrafe];
    if (forward == 0.0f || strafe == 0.0f) return;
    float ahead = ForwardSpeed(forward);
    float across = std::min(std::abs(strafe) * kStrafeRate, kMoveMost);
    float scale = std::max(ahead, across) / std::hypot(ahead, across);
    values[kForward] = std::copysign(ForwardFor(ahead * scale, forward < 0.0f), forward);
    values[kStrafe] = std::copysign(across * scale / kStrafeRate, strafe);
}

// while typing, only the pause key acts, backing out of the keyboard
Use PressActions(const Binds& binds, bool menu, bool typing, float* values) {
    static bool pause_held;
    static bool pause_backs;
    bool pause = false;
    bool walk = std::any_of(binds[kWalkAction].begin(), binds[kWalkAction].end(), Down);
    Use use;
    for (size_t i = 0; i < kCount; i++) {
        const Target& t = kActions[i];
        if (t.value == kHostKey || t.value == kImageKey) continue;
        if (typing && t.value != kStart) continue;
        if (!std::any_of(binds[i].begin(), binds[i].end(), Down)) continue;
        use.any = true;
        if (t.value == kWalk) continue;
        if (t.value == kReloadKey || t.value == kActionKey) {
            (t.value == kReloadKey ? use.reload : use.action) = true;
            continue;
        }
        if (t.value == kStart) {
            // pressed in a menu it backs out of it, and does nothing more once the menu has gone
            if (!pause_held) pause_backs = menu;
            pause = true;
            if (pause_backs && !menu) continue;
            values[pause_backs ? kBack : kStart] += 1.0f;
            values[kAny] += 1.0f;
            continue;
        }
        values[t.value] += walk && Moves(t.value) ? t.amount * kWalkSpeed : t.amount;
        if (t.value == kTurn) values[kLookX] += t.amount;
        if (t.value == kPitch) values[kLookY] += t.amount;
    }
    pause_held = pause;
    LimitDiagonal(values);
    return use;
}

// the move keys step through the game's menus, Space accepts and Shift backs out
void MenuKeys(const Binds& binds, float* values) {
    for (int i = 0; i < 4; i++) {
        const std::vector<int>& keys = binds[kMenuMoves[i]];
        values[kMenuUp + i] += float(std::any_of(keys.begin(), keys.end(), Down));
    }
    if (Down(VK_SPACE)) {
        values[kAccept] += 1.0f;
        values[kAny] += 1.0f;
    }
    if (Down(VK_SHIFT)) {
        SetKeyboard(true);
        values[kBack] += 1.0f;
        values[kAny] += 1.0f;
    }
}

// the bound keys held this frame into the values, and the reload and action keys held
Use Press(float* values, bool menu) {
    // a bind started in the pause menu takes the next key, and the key that bound waits for release
    if (!Active() || app::Capturing()) {
        g_settle = true;
        return {};
    }
    Binds binds;
    {
        std::lock_guard lock(g_bind_lock);
        binds = g_binds;
    }
    if (!UpdateSettle(binds)) return {};
    bool typing = Typing();
    Use use = PressActions(binds, menu, typing, values);
    if (use.any || std::any_of(std::begin(kFixed), std::end(kFixed), Down)) SetKeyboard(true);
    // in the game's menus the wheel scrolls and the right button backs out, as on the siblings
    if (g_menu) {
        values[kMenuUp] += float(Down(kWheelUp));
        values[kMenuUp + 1] += float(Down(kWheelDown));
        if (Down(VK_RBUTTON)) {
            values[kBack] += 1.0f;
            values[kAny] += 1.0f;
        }
        if (!typing) MenuKeys(binds, values);
    }
    // the arrows, kFixed's first four, are the menus' directions in their order
    for (int i = 0; i < 4; i++) values[kMenuUp + i] += float(Down(kFixed[i]));
    // typing, Enter finishes the name and Backspace deletes (WM_CHAR)
    if (Down(VK_RETURN) && !typing) {
        values[kAccept] += 1.0f;
        values[kAny] += 1.0f;
    }
    if (Down(VK_BACK) && !typing) {
        values[kBack] += 1.0f;
        values[kAny] += 1.0f;
    }
    return use;
}

void UpdateBits(std::atomic<uint8_t>& bits, bool held) {
    bool was = bits & kHeld;
    bits = uint8_t(held ? kHeld | (was ? 0 : kPressed) : 0);
}

}  // namespace

void StartMouse(void* hwnd) {
#ifdef _WIN32
    g_hwnd = static_cast<HWND>(hwnd);
    RAWINPUTDEVICE mouse{1, 2, 0, g_hwnd};  // generic desktop page, mouse usage
    RegisterRawInputDevices(&mouse, 1, sizeof(mouse));
#else
    g_window = static_cast<SDL_Window*>(hwnd);
    for (auto& k : g_keys) k.store(false, std::memory_order_relaxed);
#endif
}

void OnRawInput(void* handle) {
#ifdef _WIN32
    RAWINPUT ri;
    UINT size = sizeof(ri);
    HRAWINPUT input = static_cast<HRAWINPUT>(handle);
    if (GetRawInputData(input, RID_INPUT, &ri, &size, sizeof(RAWINPUTHEADER)) == UINT(-1)) return;
    if (ri.header.dwType != RIM_TYPEMOUSE) return;
    const RAWMOUSE& m = ri.data.mouse;
    // noted while the settings panel has the input too, so its key capture sees the wheel
    if ((m.usButtonFlags & RI_MOUSE_WHEEL) && Foreground()) g_wheel_ms[SHORT(m.usButtonData) < 0] = NowMs();
    if (!Active()) return;
    SetKeyboard(true);
    if (!Play()) {
        ClipCursor(nullptr);
        return;
    }
    Clip();
    if (!(m.usFlags & MOUSE_MOVE_ABSOLUTE)) {
        g_dx += m.lLastX;
        g_dy += m.lLastY;
    }
#else
    (void)handle;
#endif
}

void OnChar(uint32_t c) {
    if (!Typing() || c > kLastAscii) return;
    SetKeyboard(true);
    std::lock_guard lock(g_typed_lock);
    if (g_typed.size() < kMaxTyped) g_typed += char(c);
}

void SetTyping() {
    if (!Typing()) {
        std::lock_guard lock(g_typed_lock);
        g_typed.clear();
#ifndef _WIN32
        app::RequestTextInput(true);
#endif
    }
    g_typing_ms = NowMs();
}

std::string TakeTyped() {
    std::lock_guard lock(g_typed_lock);
    return std::exchange(g_typed, {});
}

void Settle() {
#ifdef _WIN32
    ClipCursor(nullptr);
#else
    if (g_want_rel.exchange(false, std::memory_order_relaxed)) app::RequestRelativeMouse(false);
    app::RequestTextInput(false);
#endif
    g_settle = true;
}

void Keyboard(float* values, bool menu) {
    Use use = Press(values, menu);
    UpdateBits(g_reload_bits, use.reload);
    UpdateBits(g_action_bits, use.action);
#ifndef _WIN32
    SyncRelativeMouse();
#endif
}

uint8_t ReloadKey() { return g_reload_bits; }
uint8_t ActionKey() { return g_action_bits; }

bool TakeMouse(float& dx, float& dy, bool aim) {
    uint64_t now = NowMs();
    bool stale = now - g_take_ms.exchange(now) >= kPlayMs;
#ifndef _WIN32
    SyncRelativeMouse();
#endif
    int x = g_dx.exchange(0);
    int y = g_dy.exchange(0);
    if ((!x && !y) || stale || g_menu || !Active()) return false;  // menu moves go to its cursor
    const game::Options& o = game::Opt();
    dx = float(o.invert_mouse_x ? -x : x) * (aim ? o.aim_horizontal_sensitivity : o.mouse_sensitivity);
    dy = float(o.invert_mouse ? -y : y) * (aim ? o.aim_vertical_sensitivity : o.mouse_vertical_sensitivity);
    return true;
}

void SeenPad(const Pad& p) {
    constexpr int16_t kStickPushed = 16000;
    constexpr uint8_t kAnalogPushed = 0x20;
    auto pushed = [](int16_t v) { return v > kStickPushed || v < -kStickPushed; };
    auto pressed = [](uint8_t a) { return a > kAnalogPushed; };
    bool analog = std::any_of(std::begin(p.analog), std::end(p.analog), pressed);
    bool sticks = pushed(p.lx) || pushed(p.ly) || pushed(p.rx) || pushed(p.ry);
    if (p.buttons || analog || sticks) SetKeyboard(false);
}

// with no port holding the keyboard every player is on a controller
bool KeyboardActive() { return g_keyboard && game::KeyboardPort() >= 0; }

void SetMenu(bool menu) {
    if (g_menu.exchange(menu) != menu) {
        app::RefreshCursor();
#ifndef _WIN32
        SyncRelativeMouse();
#endif
    }
}

bool CursorShown() { return g_menu && KeyboardActive(); }

namespace {

// the frame's place in the window's client area, in the middle as the renderer's BlitFrame draws it
struct Shown {
    float left;
    float top;
    float width;
    float height;
};

bool ShownFrame(Shown& s) {
    float w = 0.0f, h = 0.0f;
#ifdef _WIN32
    RECT r;
    if (!GetClientRect(g_hwnd, &r) || r.right <= 0 || r.bottom <= 0) return false;
    w = float(r.right);
    h = float(r.bottom);
#else
    int lw = 0, lh = 0;
    app::GetClientLogicalSize(lw, lh);
    if (lw <= 0 || lh <= 0) return false;
    w = float(lw);
    h = float(lh);
#endif
    float aspect = game::OutputAspect();
    s.width = std::min(w, h * aspect);
    s.height = s.width / aspect;
    s.left = (w - s.width) / 2;
    s.top = (h - s.height) / 2;
    return true;
}

}  // namespace

bool Cursor(float& x, float& y) {
    Shown s;
    if (!Active() || !CursorShown()) return false;
#ifdef _WIN32
    POINT p;
    if (!GetCursorPos(&p) || !ScreenToClient(g_hwnd, &p) || !ShownFrame(s)) return false;
    x = (float(p.x) - s.left) / s.width;
    y = (float(p.y) - s.top) / s.height;
#else
    if (!ShownFrame(s)) return false;
    x = (g_mouse_x.load(std::memory_order_relaxed) - s.left) / s.width;
    y = (g_mouse_y.load(std::memory_order_relaxed) - s.top) / s.height;
#endif
    return true;
}

bool LeftButton() { return Active() && !g_settle && Down(VK_LBUTTON); }

bool Held(std::string_view id) {
    if (!Active()) return false;
    std::lock_guard lock(g_bind_lock);
    for (size_t i = 0; i < kCount; i++) {
        if (kActions[i].action.id != id) continue;
        bool held = std::any_of(g_binds[i].begin(), g_binds[i].end(), Down);
        if (held) SetKeyboard(true);
        return held;
    }
    return false;
}

const Action* Actions(size_t* count) {
    static const auto list = [] {
        std::array<Action, kCount> a{};
        for (size_t i = 0; i < kCount; i++) a[i] = kActions[i].action;
        return a;
    }();
    *count = kCount;
    return list.data();
}

std::string Binding(size_t action) {
    std::lock_guard lock(g_bind_lock);
    return action < kCount ? Join(g_binds[action], true) : std::string();
}

std::string FirstKey(std::string_view id) {
    for (size_t i = 0; i < kCount; i++) {
        if (kActions[i].action.id != id) continue;
        std::string keys = Binding(i);
        std::string key = keys.substr(0, keys.find(','));
        for (char& c : key) c = char(std::toupper(uint8_t(c)));
        return key == "ESCAPE" ? "ESC" : key;
    }
    return {};
}

void Bind(size_t action, int vk, int slot) {
    if (action >= kCount || slot < 0 || slot > 1 || (vk && !NameOf(vk))) return;
    // the host keys act on the window's key messages, which mouse buttons do not send
    if (kActions[action].value == kHostKey && Mouse(vk)) return;
    {
        std::lock_guard lock(g_bind_lock);
        std::vector<int>& keys = g_binds[action];
        int slots[2] = {0, 0};
        for (size_t i = 0; i < keys.size() && i < 2; i++) slots[i] = keys[i];
        if (vk && slots[1 - slot] == vk) slots[1 - slot] = 0;
        slots[slot] = vk;
        // the settings panel with no key would leave a keyboard player no way back into it
        if (!slots[0] && !slots[1] && action == kPanelAction) return;
        keys.clear();
        for (int k : slots) {
            if (k) keys.push_back(k);
        }
        game::Opt().keys[kActions[action].action.id] = Join(keys);
    }
    app::Save();
}

void ResetBindings() {
    game::Opt().keys.clear();
    LoadBindings();
    app::Save();
}

void LoadBindings() {
    std::lock_guard lock(g_bind_lock);
    const auto& keys = game::Opt().keys;
    for (size_t i = 0; i < kCount; i++) {
        auto it = keys.find(kActions[i].action.id);
        g_binds[i] = Parse(it != keys.end() ? it->second : kActions[i].action.defaults);
    }
}

int PressedKey() {
    g_capture_ms = NowMs();
    for (const Name& n : kNames)
        if (Down(n.vk)) return n.vk;
    return 0;
}

bool PanelKey(int vk) { return HostKeyBound(kPanelAction, vk); }

bool HudKey(int vk) { return HostKeyBound(kHudAction, vk); }

bool TexturesKey(int vk) { return HostKeyBound(kTexturesAction, vk); }

#ifndef _WIN32
int ScancodeToVk(int scancode) {
    SDL_Scancode sc = static_cast<SDL_Scancode>(scancode);
    for (const SdlKeyMap& m : kSdlKeys)
        if (m.sc == sc) return m.vk;
    return 0;
}

bool IsKeyDown(int vk) { return Down(vk); }
bool IsForeground() { return Foreground(); }
bool WantsRelativeMouse() { return Active() && Play() && !g_menu; }
bool WantsTextInput() { return Active() && Typing(); }

void OnSdlEvent(const void* sdl_event) {
    if (!sdl_event) return;
    const auto& ev = *static_cast<const SDL_Event*>(sdl_event);
    switch (ev.type) {
        case SDL_EVENT_KEY_DOWN:
        case SDL_EVENT_KEY_UP: {
            bool down = ev.type == SDL_EVENT_KEY_DOWN;
#ifdef __APPLE__
            // Ignore macOS Command shortcuts (Cmd+Tab, Cmd+H, Cmd+M, Cmd+Q, Cmd+Space, Cmd+Return)
            // on key-down so system switching never triggers in-game binds; keep key-up to release held keys.
            if (down && (ev.key.mod & SDL_KMOD_GUI)) break;
#endif
            SDL_Scancode sc = ev.key.scancode;
            int vk = ScancodeToVk(int(sc));
            if (sc == SDL_SCANCODE_LSHIFT) g_lshift.store(down, std::memory_order_relaxed);
            else if (sc == SDL_SCANCODE_RSHIFT) g_rshift.store(down, std::memory_order_relaxed);
            else if (sc == SDL_SCANCODE_LCTRL) g_lctrl.store(down, std::memory_order_relaxed);
            else if (sc == SDL_SCANCODE_RCTRL) g_rctrl.store(down, std::memory_order_relaxed);
            else if (sc == SDL_SCANCODE_LALT) g_lalt.store(down, std::memory_order_relaxed);
            else if (sc == SDL_SCANCODE_RALT) g_ralt.store(down, std::memory_order_relaxed);

            if (vk > 0 && vk < 256) g_keys[size_t(vk)].store(down, std::memory_order_relaxed);
            g_keys[VK_SHIFT].store(g_lshift.load(std::memory_order_relaxed) || g_rshift.load(std::memory_order_relaxed),
                                   std::memory_order_relaxed);
            g_keys[VK_CONTROL].store(g_lctrl.load(std::memory_order_relaxed) || g_rctrl.load(std::memory_order_relaxed),
                                     std::memory_order_relaxed);
            g_keys[VK_MENU].store(g_lalt.load(std::memory_order_relaxed) || g_ralt.load(std::memory_order_relaxed),
                                  std::memory_order_relaxed);

            if (down && Typing()) {
                if (sc == SDL_SCANCODE_BACKSPACE) OnChar('\b');
                else if (sc == SDL_SCANCODE_RETURN || sc == SDL_SCANCODE_KP_ENTER) OnChar('\r');
            }
            break;
        }
        case SDL_EVENT_TEXT_INPUT: {
            if (ev.text.text) {
                for (const unsigned char* p = reinterpret_cast<const unsigned char*>(ev.text.text); *p; ++p) {
                    if (*p >= 0x20 && *p <= kLastAscii) OnChar(*p);
                }
            }
            break;
        }
        case SDL_EVENT_MOUSE_BUTTON_DOWN:
        case SDL_EVENT_MOUSE_BUTTON_UP: {
            bool down = ev.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
            int vk = 0;
            if (ev.button.button == SDL_BUTTON_LEFT) vk = VK_LBUTTON;
            else if (ev.button.button == SDL_BUTTON_RIGHT) vk = VK_RBUTTON;
            else if (ev.button.button == SDL_BUTTON_MIDDLE) vk = VK_MBUTTON;
            else if (ev.button.button == SDL_BUTTON_X1) vk = VK_XBUTTON1;
            else if (ev.button.button == SDL_BUTTON_X2) vk = VK_XBUTTON2;
            if (vk > 0 && vk < 256) g_keys[size_t(vk)].store(down, std::memory_order_relaxed);
            g_mouse_x.store(ev.button.x, std::memory_order_relaxed);
            g_mouse_y.store(ev.button.y, std::memory_order_relaxed);
            if (down && Active()) SetKeyboard(true);
            break;
        }
        case SDL_EVENT_MOUSE_MOTION: {
            static float rem_x = 0.0f, rem_y = 0.0f;
            g_mouse_x.store(ev.motion.x, std::memory_order_relaxed);
            g_mouse_y.store(ev.motion.y, std::memory_order_relaxed);
            if (!Active()) {
                rem_x = rem_y = 0.0f;
                SyncRelativeMouse();
                break;
            }
            SetKeyboard(true);
            SyncRelativeMouse();
            if (Play() && !g_menu) {
                rem_x += ev.motion.xrel;
                rem_y += ev.motion.yrel;
                int ix = int(std::trunc(rem_x));
                int iy = int(std::trunc(rem_y));
                rem_x -= float(ix);
                rem_y -= float(iy);
                if (ix) g_dx += ix;
                if (iy) g_dy += iy;
            } else {
                rem_x = rem_y = 0.0f;
            }
            break;
        }
        case SDL_EVENT_MOUSE_WHEEL: {
            if (Foreground() && ev.wheel.y != 0.0f) g_wheel_ms[ev.wheel.y < 0.0f] = NowMs();
            break;
        }
        case SDL_EVENT_WINDOW_FOCUS_LOST:
        case SDL_EVENT_WINDOW_MINIMIZED:
        case SDL_EVENT_WINDOW_HIDDEN:
        case SDL_EVENT_WINDOW_OCCLUDED: {
            for (auto& k : g_keys) k.store(false, std::memory_order_relaxed);
            g_lshift = g_rshift = g_lctrl = g_rctrl = g_lalt = g_ralt = false;
            Settle();
            break;
        }
    }
}
#endif

}  // namespace input
