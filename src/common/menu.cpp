// the options panel on F10
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <string>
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

#include <imgui.h>

#include "app/app.h"
#include "audio/output.h"
#include "common/game_options.h"
#include "common/menu.h"
#include "common/monitor.h"
#include "common/mouse_keyboard.h"
#include "common/options.h"
#include "common/pad_binds.h"
#include "common/translations.h"
#include "gpu/backend.h"
#include "gpu/fsr.h"
#include "kernel/kernel.h"

namespace app {

namespace {

std::atomic<bool> g_open{false};

// The monitor, display mode and resolution wait for Apply, as Windows' display settings do; closing drops them.
bool g_display_held = false;
Settings g_display;
std::string g_display_monitor;  // the held monitor, beside g_display

const char* const kPages[] = {"RECOMP SETTINGS", "MOUSE AND KEYBOARD", "CONTROLLER", "DEBUG"};
constexpr int kInputPage = 1;
constexpr int kPadPage = 2;
constexpr int kDebugPage = 3;
int PageCount() { return game::kDebug ? int(std::size(kPages)) : kDebugPage; }
int g_page = 0;

// the key binding in progress: its keys must be let go before the next press binds
struct Capture {
    std::atomic<int> action{-1};  // the row being rebound, -1 when idle
    int slot = 0;  // its box: 0 the key, 1 the alternate
    bool pad = false;  // a controller row, which a controller button binds
    bool armed = false;
    int done_frame = 0;  // frame of the last bind, the key that bound must not start another
    std::atomic<bool> held{false};  // the key or button that ended it is still down
};
Capture g_capture;
int g_hovered_box = -1;  // the box under the mouse or focused with a key in it, this frame

// the game's own pause menu: cream text, orange bars on a dark red panel
constexpr ImVec4 kPanelBg{0.13f, 0.03f, 0.04f, 0.94f};
constexpr ImVec4 kBorder{0.74f, 0.32f, 0.11f, 0.85f};
constexpr ImVec4 kText{1.00f, 0.85f, 0.69f, 1.0f};
constexpr ImVec4 kHighlight{0.27f, 0.12f, 0.08f, 1.0f};  // the title bar's orange at a quarter over the panel
constexpr ImVec4 kHeading{0.78f, 0.52f, 0.23f, 1.0f};
constexpr ImVec4 kDim{0.68f, 0.36f, 0.33f, 1.0f};  // the items not selected
constexpr ImVec4 kField{0.22f, 0.06f, 0.05f, 1.0f};
constexpr ImVec4 kFieldHovered{0.30f, 0.07f, 0.06f, 1.0f};
constexpr ImVec4 kButton{0.30f, 0.07f, 0.06f, 1.0f};
// lighter than the highlight, so it shows on a selected row
constexpr ImVec4 kButtonHovered{0.41f, 0.20f, 0.11f, 1.0f};
constexpr ImVec4 kLine{0.78f, 0.52f, 0.23f, 0.35f};

constexpr std::pair<ImGuiCol, ImVec4> kPanelColors[] = {
    {ImGuiCol_WindowBg, kPanelBg},
    {ImGuiCol_Border, kBorder},
    {ImGuiCol_Text, kText},
    {ImGuiCol_Header, kHighlight},
    {ImGuiCol_HeaderHovered, kHighlight},
    {ImGuiCol_HeaderActive, kHighlight},
    {ImGuiCol_Button, kButton},
    {ImGuiCol_ButtonHovered, kButtonHovered},
    {ImGuiCol_ButtonActive, kButtonHovered},
    {ImGuiCol_FrameBg, kField},
    {ImGuiCol_FrameBgHovered, kFieldHovered},
    {ImGuiCol_FrameBgActive, kHighlight},
    {ImGuiCol_ScrollbarGrab, kHighlight},
    {ImGuiCol_ScrollbarGrabHovered, kButtonHovered},
    {ImGuiCol_ScrollbarGrabActive, kHeading},
    {ImGuiCol_Separator, kLine},
    {ImGuiCol_NavHighlight, kHeading},
};

constexpr uint32_t kMsaaValues[] = {0, 2, 4, 8};
const char* const kMsaaNames[] = {"OFF", "2X MSAA", "4X MSAA", "8X MSAA"};
constexpr uint32_t kAoValues[] = {0, 1, 2};
const char* const kAoNames[] = {"OFF", "SSAO", "GTAO"};
constexpr uint32_t kAnisoValues[] = {0, 2, 4, 8, 16};
const char* const kAnisoNames[] = {"GAME DEFAULT", "2x", "4x", "8x", "16x"};
constexpr uint32_t kFpsCaps[] = {30, 60, 75, 90, 120, 144, 165, 240, 360, kFpsCapRefresh, 0};
const char* const kDisplayModeNames[] = {"FULLSCREEN", "BORDERLESS", "WINDOWED"};
constexpr int kDisplayModeCount = int(std::size(kDisplayModeNames));

constexpr int kTenthsPerUnit = 10;
constexpr int kSensitivitySlots = 50;  // 0.1 to 5.0 in tenths, the gyro's
// the sensitivity rows show five times the stored value, so the game's own 1.0 reads 5.0
constexpr float kShownPerStored = 5.0f;
constexpr int kShownSlots = 200;  // 0.1 to 20.0 in tenths

constexpr int kRenderMin = 20;
constexpr int kRenderMax = 200;
constexpr int kRenderStep = 5;
constexpr int kRenderSlots = (kRenderMax - kRenderMin) / kRenderStep + 1;

constexpr uint32_t kMinModeWidth = 640;
constexpr uint32_t kMinModeBits = 32;

constexpr float kValueEms = 12.0f;  // width of the value between the arrows
constexpr float kButtonEms = 8.0f;
constexpr int kFooterButtons = 3;
constexpr int kArrowCount = 2;
constexpr float kHeadingGapEms = 0.5f;
constexpr float kHeadingAfterEms = 0.2f;
constexpr float kPaddingXEms = 1.6f;
constexpr float kPaddingYEms = 1.2f;
constexpr float kBorderSize = 2.0f;
constexpr float kWindowWidthEms = 50.0f;
constexpr float kWindowHeightEms = 32.0f;
constexpr float kRepeatSeconds = 0.1f;  // held arrows step ten times a second
constexpr ImGuiWindowFlags kWindowFlags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse |
                                         ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoTitleBar;
constexpr float kMinFontScale = 1.0f;
constexpr float kFontScaleLines = 720.0f;  // the font grows with the output height past this many lines

int StepIndex(int index, int step, int count) {
    if (count <= 0) return 0;
    index = (index + step) % count;
    return index < 0 ? index + count : index;
}

template <size_t N>
int NearestIndex(const uint32_t (&values)[N], uint32_t value) {
    int best = 0;
    uint32_t best_distance = UINT32_MAX;
    for (int i = 0; i < int(N); i++) {
        uint32_t distance = values[i] > value ? values[i] - value : value - values[i];
        if (distance < best_distance) {
            best_distance = distance;
            best = i;
        }
    }
    return best;
}

// the table index nearest to value, after stepping value to the next entry when step is not zero
template <size_t N>
int StepTable(const uint32_t (&values)[N], uint32_t& value, int step) {
    int index = NearestIndex(values, value);
    if (step == 0) return index;
    index = StepIndex(index, step, int(N));
    value = values[index];
    return index;
}

bool SameMode(Mode a, Mode b) { return a.width == b.width && a.height == b.height; }

// every mode the monitor reports, smallest first so Left steps down
const std::vector<Mode>& Modes(const std::string& device) {
    static std::map<std::string, std::vector<Mode>> cache;
    auto [it, fresh] = cache.try_emplace(device);
    std::vector<Mode>& list = it->second;
    if (!fresh) return list;
#ifdef _WIN32
    std::wstring wide(device.begin(), device.end());
    const wchar_t* name = wide.empty() ? nullptr : wide.c_str();
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    for (DWORD i = 0; EnumDisplaySettingsW(name, i, &dm); i++) {
        if (dm.dmBitsPerPel < kMinModeBits || dm.dmPelsWidth < kMinModeWidth) continue;
        Mode mode{dm.dmPelsWidth, dm.dmPelsHeight};
        bool known = std::any_of(list.begin(), list.end(), [&](Mode other) { return SameMode(other, mode); });
        if (!known) list.push_back(mode);
    }
#else
    SDL_DisplayID id = 0;
    int dcount = 0;
    if (SDL_DisplayID* ids = SDL_GetDisplays(&dcount)) {
        for (int i = 0; i < dcount; i++) {
            if ("DISPLAY" + std::to_string(i + 1) == device) {
                id = ids[i];
                break;
            }
        }
        SDL_free(ids);
    }
    if (!id) id = SDL_GetPrimaryDisplay();
    auto push_unique = [&](Mode mode) {
        if (mode.width < kMinModeWidth || mode.height == 0) return;
        bool known = std::any_of(list.begin(), list.end(), [&](Mode other) { return SameMode(other, mode); });
        if (!known) list.push_back(mode);
    };
    int mcount = 0;
    if (SDL_DisplayMode** modes = id ? SDL_GetFullscreenDisplayModes(id, &mcount) : nullptr) {
        for (int i = 0; i < mcount; i++) {
            const SDL_DisplayMode* m = modes[i];
            float scale = m->pixel_density > 0.0f ? m->pixel_density : 1.0f;
            push_unique({uint32_t(std::lround(m->w * scale)), uint32_t(std::lround(m->h * scale))});
        }
        SDL_free(modes);
    }
    if (const SDL_DisplayMode* dm = id ? SDL_GetDesktopDisplayMode(id) : nullptr) {
        float scale = dm->pixel_density > 0.0f ? dm->pixel_density : 1.0f;
        push_unique({uint32_t(std::lround(dm->w * scale)), uint32_t(std::lround(dm->h * scale))});
    }
    // Common 16:9 / 4:3 windowed modes if not already listed
    for (Mode common : std::initializer_list<Mode>{{1280, 720}, {1920, 1080}, {2560, 1440}}) {
        Mode desk = Desktop();
        if (common.width <= desk.width && common.height <= desk.height) push_unique(common);
    }
#endif
    auto smaller = [](Mode a, Mode b) {
        if (a.width != b.width) return a.width < b.width;
        return a.height < b.height;
    };
    std::sort(list.begin(), list.end(), smaller);
    return list;
}

// the monitor setting beside s: the held one beside the held display settings
std::string& MonitorSetting(const Settings& s) {
    if (&s == &Get()) return game::Opt().monitor;
    return g_display_monitor;
}

// the setting's monitor in the list, the primary's index when it is not connected
int MonitorIndex(const std::vector<game::Display>& list, const std::string& monitor) {
    int primary = 0;
    for (size_t i = 0; i < list.size(); i++) {
        if (list[i].device == monitor) return int(i);
        if (list[i].primary) primary = int(i);
    }
    return primary;
}

// the monitor the resolution row lists: the setting's, the primary when it is not connected
struct ModeMonitor {
    std::string device;
    Mode desktop;
};

ModeMonitor ShownMonitor(const Settings& s) {
    std::vector<game::Display> list = game::Displays();
    if (list.empty()) return {std::string(), Desktop()};
    const game::Display& d = list[size_t(MonitorIndex(list, MonitorSetting(s)))];
    return {d.device, d.desktop};
}

Mode ShownMode(const Settings& s, Mode desktop) {
    bool custom = s.width != 0 && s.height != 0;
    return custom ? Mode{s.width, s.height} : desktop;
}

int ModeIndex(const std::vector<Mode>& modes, Mode mode) {
    int index = 0;
    for (size_t i = 0; i < modes.size(); i++) {
        if (SameMode(modes[i], mode)) index = int(i);
    }
    return index;
}

// Row steps. Each function steps its setting when step is not zero, then returns the text the row shows.

std::string OnOff(bool on) { return on ? "ON" : "OFF"; }

std::string StepMonitor(Settings& s, int step) {
    std::vector<game::Display> list = game::Displays();
    if (list.empty()) return "PRIMARY";
    int current = MonitorIndex(list, MonitorSetting(s));
    int i = StepIndex(current, step, int(list.size()));
    const game::Display& d = list[size_t(i)];
    // another monitor starts on its own desktop mode
    if (step && i != current) {
        MonitorSetting(s) = d.device;
        s.width = 0;
        s.height = 0;
    }
    const char* format = d.primary ? "%d: %ux%u (PRIMARY)" : "%d: %ux%u";
    char text[64];
    std::snprintf(text, sizeof(text), format, i + 1, d.desktop.width, d.desktop.height);
    return text;
}

std::string StepDisplayMode(Settings& s, int step) {
    if (step) s.display_mode = DisplayMode(StepIndex(int(s.display_mode), step, kDisplayModeCount));
    return kDisplayModeNames[std::min(int(s.display_mode), kDisplayModeCount - 1)];
}

void StepResolutionMode(Settings& s, int step) {
    ModeMonitor monitor = ShownMonitor(s);
    const std::vector<Mode>& modes = Modes(monitor.device);
    if (modes.empty()) return;
    int next = StepIndex(ModeIndex(modes, ShownMode(s, monitor.desktop)), step, int(modes.size()));
    // the desktop's own mode is kept as 0, which follows the desktop
    Mode picked = modes[size_t(next)];
    bool native = SameMode(picked, monitor.desktop);
    s.width = native ? 0 : picked.width;
    s.height = native ? 0 : picked.height;
}

std::string StepResolution(Settings& s, int step) {
    if (step) StepResolutionMode(s, step);
    Mode mode = ShownMode(s, ShownMonitor(s).desktop);
    return std::to_string(mode.width) + "x" + std::to_string(mode.height);
}

// a render resolution as a percentage of the output and its size
std::string RenderSize(uint32_t percent) {
    Mode out = Output();
    std::string size = std::to_string(out.width * percent / 100) + "x";
    size += std::to_string(out.height * percent / 100);
    return std::to_string(percent) + "% (" + size + ")";
}

// with FSR3, its range in fives and its modes' percentages, named
constexpr uint32_t kFsrPercents[] = {33, 35, 40, 45, 50, 55, 59, 60, 65, 67, 70, 75, 80, 85, 90, 95, 100};

std::string StepFsrResolution(Settings& s, int step) {
    uint32_t percent = kFsrPercents[StepTable(kFsrPercents, s.render_percent, step)];
    for (const fsr::ModePoint& m : fsr::kModes) {
        if (m.percent == percent) return std::to_string(percent) + "% " + m.name;
    }
    return RenderSize(percent);
}

std::string StepRenderResolution(Settings& s, int step) {
    if (game::Opt().fsr) return StepFsrResolution(s, step);
    if (step) {
        int percent = std::clamp(int(s.render_percent), kRenderMin, kRenderMax);
        int slot = StepIndex((percent - kRenderMin) / kRenderStep, step, kRenderSlots);
        s.render_percent = uint32_t(kRenderMin + kRenderStep * slot);
    }
    return RenderSize(s.render_percent);
}

std::string StepVsync(Settings& s, int step) {
    if (step) s.vsync = !s.vsync;
    return OnOff(s.vsync);
}

std::string StepHdrOutput(Settings&, int step) {
    if (!game::g_hdr_display) return "NOT SUPPORTED";
    bool& on = game::Opt().hdr_output;
    if (step) on = !on;
    return OnOff(on);
}

// in menu order
constexpr app::Renderer kRendererOrder[] = {app::Renderer::D3D12, app::Renderer::D3D11, app::Renderer::Vulkan};
const char* const kRendererNames[] = {"DIRECTX 12", "DIRECTX 11", "VULKAN"};

// Direct3D 12 and Vulkan only where the GPU has them
bool RendererSupported(app::Renderer r) {
#ifdef _WIN32
    if (r == app::Renderer::D3D12) return gpu::D3D12Supported();
    if (r == app::Renderer::Vulkan) return gpu::VulkanSupported();
    return true;
#else
    return r == app::Renderer::Vulkan;
#endif
}

// a step swaps the renderer at the next frame
std::string StepRenderer(Settings& s, int step) {
    static const std::vector<int> rows = [] {
        std::vector<int> supported;
        for (int i = 0; i < int(std::size(kRendererOrder)); i++) {
            if (RendererSupported(kRendererOrder[i])) supported.push_back(i);
        }
        return supported;
    }();
    app::Renderer now = gpu::Renderer(s.renderer);
    auto shown = [&](int row) { return kRendererOrder[row] == now; };
    auto at = std::find_if(rows.begin(), rows.end(), shown);
    int i = std::min(int(at - rows.begin()), int(rows.size()) - 1);
    if (step) {
        i = StepIndex(i, step, int(rows.size()));
        s.renderer = kRendererOrder[rows[i]];
    }
    return kRendererNames[rows[i]];
}

std::string StepMaxFps(Settings& s, int step) {
    uint32_t cap = kFpsCaps[StepTable(kFpsCaps, s.fps_cap, step)];
    if (cap == kFpsCapRefresh) return "REFRESH RATE";
    return cap ? std::to_string(cap) : "UNLIMITED";
}

constexpr uint32_t kColourBlindModes[] = {0, 1, 2, 3};
const char* const kColourBlindNames[] = {"OFF", "PROTANOPIA", "DEUTERANOPIA", "TRITANOPIA"};

std::string StepColourBlind(Settings&, int step) {
    return kColourBlindNames[StepTable(kColourBlindModes, game::Opt().colour_blind, step)];
}

constexpr uint32_t kFmvScales[] = {0, 1};
const char* const kFmvScaleNames[] = {"FILL", "4:3"};

std::string StepFmvScale(Settings&, int step) {
    return kFmvScaleNames[StepTable(kFmvScales, game::Opt().fmv_scale, step)];
}

std::string StepFpsCounter(Settings&, int step) {
    bool& on = game::Opt().fps_counter;
    if (step) on = !on;
    return OnOff(on);
}

// MSAA's sample counts, then TAA and FSR3
std::string StepAntiAliasing(Settings&, int step) {
    game::Options& o = game::Opt();
    constexpr int kTaa = int(std::size(kMsaaValues));
    constexpr int kFsr = kTaa + 1;
    int i = NearestIndex(kMsaaValues, o.msaa);
    if (o.taa) i = kTaa;
    if (o.fsr) i = kFsr;
    if (step) {
        i = StepIndex(i, step, kFsr + 1);
        o.taa = i == kTaa;
        o.fsr = i == kFsr;
        o.msaa = i < kTaa ? kMsaaValues[i] : 0;
    }
    if (i < kTaa) return kMsaaNames[i];
    if (i == kTaa) return "TAA";
    return std::string("FSR3") + fsr::StatusNote(fsr::UpscalingStatus());
}

std::string StepAo(Settings&, int step) {
    return kAoNames[StepTable(kAoValues, game::Opt().ambient_occlusion, step)];
}

std::string StepAniso(Settings& s, int step) { return kAnisoNames[StepTable(kAnisoValues, s.aniso, step)]; }

std::string StepTextureReplacement(Settings& s, int step) {
    if (step) s.custom_textures = !s.custom_textures;
    return OnOff(s.custom_textures);
}

std::string StepTextureDumping(Settings& s, int step) {
    if (step) s.dump_textures = !s.dump_textures;
    return OnOff(s.dump_textures);
}

constexpr uint32_t kDumpFormats[] = {0, 1};
const char* const kDumpFormatNames[] = {"PNG", "DDS"};

std::string StepDumpFormat(Settings& s, int step) {
    return kDumpFormatNames[StepTable(kDumpFormats, s.texture_dump_format, step)];
}

std::string StepSkipIntros(Settings&, int step) {
    bool& on = game::Opt().skip_intros;
    if (step) on = !on;
    return OnOff(on);
}

constexpr uint32_t kAudioOutputs[] = {audio::kOutputAuto, audio::kOutputMono, audio::kOutputStereo,
                                      audio::kOutputSurround};
const char* const kAudioOutputNames[] = {"AUTOMATIC", "MONO", "2.0 STEREO", "5.1 SURROUND"};

constexpr int kVolumeStep = 5;  // the game's slider has 20 steps
constexpr int kVolumeMax = 100;

std::string StepPercent(uint32_t& volume, int step) {
    int slot = std::clamp(int(volume), 0, kVolumeMax) / kVolumeStep;
    if (step) volume = uint32_t(std::clamp(slot + step, 0, kVolumeMax / kVolumeStep) * kVolumeStep);
    return std::to_string(volume) + "%";
}

std::string StepVoiceVolume(Settings&, int step) { return StepPercent(game::Opt().voice_volume, step); }

std::string StepAudioOutput(Settings& s, int step) {
    uint32_t& mode = s.audio_output;
    const char* name = kAudioOutputNames[StepTable(kAudioOutputs, mode, step)];
    audio::SetOutputMode(mode);
    return name;
}

std::string StepPauseOnFocusLoss(Settings&, int step) {
    bool& on = game::Opt().pause_on_focus_loss;
    if (step) on = !on;
    return OnOff(on);
}

// AUTOMATIC then the game's languages, in game::Options::language order
constexpr uint32_t kLanguageSettings[] = {0, 1, 2, 3, 4, 5, 6, 7};
const char* const kLanguageNames[] = {"AUTOMATIC", "ENGLISH", "FRENCH", "GERMAN", "ITALIAN", "SPANISH", "DUTCH", "SWEDISH"};

// the game reads its language once at boot
std::string StepLanguage(Settings&, int step) {
    uint32_t& language = game::Opt().language;
    std::string name = kLanguageNames[StepTable(kLanguageSettings, language, step)];
    bool restart = game::LanguageId(language) != game::GameLanguage();
    return restart ? name + " (RESTART)" : name;
}

std::string SensitivityText(int tenths) {
    char text[16];
    std::snprintf(text, sizeof(text), "%.1f", float(tenths) / kTenthsPerUnit);
    return text;
}

// 0.1 to 5.0 in tenths
std::string StepTenths(float& sensitivity, int step) {
    int tenths = int(std::lround(sensitivity * kTenthsPerUnit));
    if (step) {
        int slot = std::clamp(tenths, 1, kSensitivitySlots) - 1;
        tenths = StepIndex(slot, step, kSensitivitySlots) + 1;
        sensitivity = float(tenths) / kTenthsPerUnit;
    }
    return SensitivityText(tenths);
}

std::string StepShownTenths(float& sensitivity, int step) {
    int tenths = int(std::lround(sensitivity * kShownPerStored * kTenthsPerUnit));
    int slot = std::clamp(tenths, 1, kShownSlots) - 1;
    if (step) {
        slot = StepIndex(slot, step, kShownSlots);
        sensitivity = float(slot + 1) / (kShownPerStored * kTenthsPerUnit);
    }
    return SensitivityText(slot + 1);
}

template <float game::Options::*Value>
std::string StepSensitivity(Settings&, int step) {
    return StepShownTenths(game::Opt().*Value, step);
}

// 0.1 to 1.0 in tenths, the game's own shown until one is picked
std::string StepDeadZone(Settings&, int step) {
    float& zone = game::Opt().pad_dead_zone;
    float shown = zone > 0.0f ? zone : game::kGameDeadZone;
    if (step) {
        int slot = std::clamp(int(std::lround(shown * kTenthsPerUnit)), 1, kTenthsPerUnit) - 1;
        zone = float(StepIndex(slot, step, kTenthsPerUnit) + 1) / kTenthsPerUnit;
    }
    char text[24];
    bool game_zone = zone == 0.0f || zone == game::kGameDeadZone;
    if (game_zone) std::snprintf(text, sizeof(text), "%.1f (DEFAULT)", game::kGameDeadZone);
    else std::snprintf(text, sizeof(text), "%.1f", zone);
    return text;
}

// 10% to 200% in steps of 10
std::string StepVibration(Settings&, int step) {
    constexpr uint32_t kStep = 10;
    constexpr int kSlots = int(game::kMaxVibration / kStep);
    uint32_t& strength = game::Opt().vibration_strength;
    if (step) {
        int slot = std::clamp(int(strength / kStep), 1, kSlots) - 1;
        strength = uint32_t(StepIndex(slot, step, kSlots) + 1) * kStep;
    }
    if (strength == game::Options{}.vibration_strength) return "100% (DEFAULT)";
    return std::to_string(strength) + "%";
}

std::string StepGyroSensitivity(Settings&, int step) { return StepTenths(game::Opt().gyro.sensitivity, step); }

// one of names, stepped first
template <size_t N>
std::string StepName(uint32_t& value, const char* const (&names)[N], int step) {
    value = uint32_t(StepIndex(int(std::min<size_t>(value, N - 1)), step, int(N)));
    return names[value];
}

std::string StepGyroAxis(Settings&, int step) { return StepName(game::Opt().gyro.axis, gyro::kAxisNames, step); }

std::string StepGyroButton(Settings&, int step) {
    return StepName(game::Opt().gyro.button, gyro::kButtonNames, step);
}

std::string StepGyroButtonMode(Settings&, int step) {
    return StepName(game::Opt().gyro.button_mode, gyro::kButtonModeNames, step);
}

std::string StepGyroRecenter(Settings&, int step) {
    return StepName(game::Opt().gyro.recenter_button, gyro::kButtonNames, step);
}

std::string StepGyroCalibrate(Settings&, int step) {
    if (step) gyro::StartCalibration();
    return gyro::Calibrating() ? "KEEP STILL" : "START";
}

constexpr int kFovMin = 45;
constexpr int kFovMax = 140;
constexpr int kFovSlots = kFovMax - kFovMin + 1;

template <uint32_t game::Options::*Value>
std::string StepFov(Settings&, int step) {
    uint32_t& fov = game::Opt().*Value;
    if (step) {
        int slot = std::clamp(int(fov), kFovMin, kFovMax) - kFovMin;
        fov = uint32_t(kFovMin + StepIndex(slot, step, kFovSlots));
    }
    std::string text = std::to_string(fov);
    return fov == game::kGameFov ? text + " (DEFAULT)" : text;
}

template <bool game::Options::*Value>
std::string StepToggle(Settings&, int step) {
    bool& on = game::Opt().*Value;
    if (step) on = !on;
    return OnOff(on);
}

std::string StepGyroAiming(Settings&, int step) {
    bool& on = game::Opt().gyro.enabled;
    if (step) on = !on;
    return OnOff(on);
}

// INPUT DEVICES: what each player port has plugged in. A step goes to the next choice whose devices no other
// player has; player 1 never has none, so something always drives the game.
constexpr game::PlayerPort kPortChoices[] = {{false, -1}, {true, 0},  {true, 1},  {true, 2},  {true, 3},
                                             {true, -1},  {false, 0}, {false, 1}, {false, 2}, {false, 3}};

std::string PortText(const game::PlayerPort& p) {
    if (p.keyboard && p.pad >= 0) return "KEYBOARD + CONTROLLER " + std::to_string(p.pad + 1);
    if (p.keyboard) return "KEYBOARD";
    if (p.pad >= 0) return "CONTROLLER " + std::to_string(p.pad + 1);
    return "NOT CONNECTED";
}

bool SamePort(const game::PlayerPort& a, const game::PlayerPort& b) {
    return a.keyboard == b.keyboard && a.pad == b.pad;
}

bool SharesDevice(const game::PlayerPort& a, const game::PlayerPort& b) {
    return (a.keyboard && b.keyboard) || (a.pad >= 0 && a.pad == b.pad);
}

bool Available(int player, const game::PlayerPort& choice) {
    bool empty = !choice.keyboard && choice.pad < 0;
    if (player == 0 && empty) return false;
    if (choice.pad >= 0 && !game::ControllerPlugged(choice.pad)) return false;
    const auto& players = game::Opt().players;
    for (int other = 0; other < game::kPlayers; other++) {
        if (other != player && SharesDevice(choice, players[size_t(other)])) return false;
    }
    return true;
}

std::string StepPlayer(int player, int step) {
    game::PlayerPort& port = game::Opt().players[size_t(player)];
    constexpr int count = int(std::size(kPortChoices));
    int index = 0;
    for (int i = 0; i < count; i++) {
        if (SamePort(kPortChoices[i], port)) index = i;
    }
    for (int tries = 1; step && tries < count; tries++) {
        index = StepIndex(index, step, count);
        if (Available(player, kPortChoices[index])) {
            port = kPortChoices[index];
            break;
        }
    }
    std::string text = PortText(port);
    bool unplugged = port.pad >= 0 && !game::ControllerPlugged(port.pad);
    return unplugged ? text + " (UNPLUGGED)" : text;
}

template <int Player>
std::string StepPlayerPort(Settings&, int step) {
    return StepPlayer(Player, step);
}

// The rows, shared with the pause menu. A value row's id picks its step, held rows wait for Apply.
using StepFn = std::string (*)(Settings& s, int step);

enum RowId {
    kDisplayModeRow,
    kResolutionRow,
    kRenderResolutionRow,
    kVsyncRow,
    kMaxFpsRow,
    kAnisoRow,
    kSkipIntrosRow,
    kMouseHorizontalRow,
    kInvertYRow,
    kMonitorRow,
    kPlayer1Row,
    kPlayer2Row,
    kPlayer3Row,
    kPlayer4Row,
    kFpsCounterRow,
    kPauseOnFocusLossRow,
    kMouseVerticalRow,
    kAimHorizontalRow,
    kAimVerticalRow,
    kInvertXRow,
    kPadHorizontalRow,
    kPadVerticalRow,
    kPadAimHorizontalRow,
    kPadAimVerticalRow,
    kPadInvertXRow,
    kFovRow,
    kViewmodelFovRow,
    kFmvScaleRow,
    kAntiAliasingRow,
    kSmaaRow,
    kAoRow,
    kHdrOutputRow,
    kColourBlindRow,
    kAudioOutputRow,
    kDeadZoneRow,
    kVibrationRow,
    kGyroAimingRow,
    kGyroSensitivityRow,
    kGyroAxisRow,
    kGyroButtonRow,
    kGyroButtonModeRow,
    kGyroRecenterRow,
    kGyroCalibrateRow,
    kTextureReplacementRow,
    kTextureDumpingRow,
    kDumpFormatRow,
    kLanguageRow,
    kVoiceVolumeRow,
    kMouseStaticAimRow,
    kPadStaticAimRow,
    kRendererRow,
    kInvincibilityRow,
    kInfiniteAmmoRow,
    kNoclipRow,
};

// in RowId order
constexpr StepFn kSteps[] = {
    StepDisplayMode,
    StepResolution,
    StepRenderResolution,
    StepVsync,
    StepMaxFps,
    StepAniso,
    StepSkipIntros,
    StepSensitivity<&game::Options::mouse_sensitivity>,
    StepToggle<&game::Options::invert_mouse>,
    StepMonitor,
    StepPlayerPort<0>,
    StepPlayerPort<1>,
    StepPlayerPort<2>,
    StepPlayerPort<3>,
    StepFpsCounter,
    StepPauseOnFocusLoss,
    StepSensitivity<&game::Options::mouse_vertical_sensitivity>,
    StepSensitivity<&game::Options::aim_horizontal_sensitivity>,
    StepSensitivity<&game::Options::aim_vertical_sensitivity>,
    StepToggle<&game::Options::invert_mouse_x>,
    StepSensitivity<&game::Options::pad_horizontal_sensitivity>,
    StepSensitivity<&game::Options::pad_vertical_sensitivity>,
    StepSensitivity<&game::Options::pad_aim_horizontal_sensitivity>,
    StepSensitivity<&game::Options::pad_aim_vertical_sensitivity>,
    StepToggle<&game::Options::invert_pad_x>,
    StepFov<&game::Options::fov>,
    StepFov<&game::Options::viewmodel_fov>,
    StepFmvScale,
    StepAntiAliasing,
    StepToggle<&game::Options::smaa>,
    StepAo,
    StepHdrOutput,
    StepColourBlind,
    StepAudioOutput,
    StepDeadZone,
    StepVibration,
    StepGyroAiming,
    StepGyroSensitivity,
    StepGyroAxis,
    StepGyroButton,
    StepGyroButtonMode,
    StepGyroRecenter,
    StepGyroCalibrate,
    StepTextureReplacement,
    StepTextureDumping,
    StepDumpFormat,
    StepLanguage,
    StepVoiceVolume,
    StepToggle<&game::Options::mouse_static_aim>,
    StepToggle<&game::Options::pad_static_aim>,
    StepRenderer,
    StepToggle<&game::Options::invincibility>,
    StepToggle<&game::Options::infinite_ammo>,
    StepToggle<&game::Options::noclip>,
};

bool Held(int id) { return id == kMonitorRow || id == kDisplayModeRow || id == kResolutionRow; }

// The game's own options follow the panel's rows, one id each in the game's order
constexpr int kFirstGameOption = int(std::size(kSteps));

std::string StepGameOption(const game::GameOption& option, int step) {
    if (step) game::g_options_changed = true;
    if (option.kind == game::OptionKind::Volume) return StepPercent(kernel::G<uint32_t>(option.address), step);
    uint8_t& value = kernel::G<uint8_t>(option.address);
    if (step) value = value ? 0 : 1;
    if (option.kind == game::OptionKind::HoldToggle) return value ? "TOGGLE" : "HOLD";
    if (option.kind == game::OptionKind::OffWhenSet) return OnOff(value == 0);
    return OnOff(value != 0);
}

std::string StepRow(int id, Settings& s, int step) {
    if (id < kFirstGameOption) return kSteps[id](s, step);
    size_t count = 0;
    const game::GameOption* options = game::GameOptions(&count);
    return StepGameOption(options[size_t(id - kFirstGameOption)], step);
}

using rows::Kind;
using rows::Row;

constexpr Row kSettingsRows[] = {
    {Kind::Heading, -1, "DISPLAY"},
    {Kind::Value, kMonitorRow, "MONITOR"},
    {Kind::Value, kDisplayModeRow, "DISPLAY MODE"},
    {Kind::Value, kResolutionRow, "RESOLUTION"},
    {Kind::Value, kRenderResolutionRow, "RENDER RESOLUTION"},
    {Kind::Value, kFovRow, "FIELD OF VIEW"},
    {Kind::Value, kViewmodelFovRow, "VIEWMODEL FIELD OF VIEW"},
    {Kind::Value, kVsyncRow, "VERTICAL SYNC"},
    {Kind::Value, kHdrOutputRow, "HDR OUTPUT"},
    {Kind::Value, kMaxFpsRow, "MAX FRAME RATE"},
    {Kind::Value, kFpsCounterRow, "FPS COUNTER"},
    {Kind::Value, kFmvScaleRow, "FMV SCALE"},
    {Kind::Value, kColourBlindRow, "COLOUR BLIND MODE"},
    {Kind::Heading, -1, "GRAPHICS"},
    {Kind::Value, kRendererRow, "RENDERER"},
    {Kind::Value, kAoRow, "AMBIENT OCCLUSION"},
    {Kind::Value, kAntiAliasingRow, "ANTI ALIASING"},
    {Kind::Value, kSmaaRow, "SMAA"},
    {Kind::Value, kAnisoRow, "ANISOTROPIC FILTERING"},
    {Kind::Heading, -1, "GENERAL"},
    {Kind::Value, kSkipIntrosRow, "SKIP INTROS"},
    {Kind::Value, kPauseOnFocusLossRow, "PAUSE ON FOCUS LOSS"},
    {Kind::Value, kLanguageRow, "LANGUAGE"},
    {Kind::Value, kAudioOutputRow, "AUDIO OUTPUT"},
    {Kind::Value, kVoiceVolumeRow, "VOICE VOLUME"},
    {Kind::Heading, -1, "INPUT DEVICES"},
    {Kind::Value, kPlayer1Row, "PLAYER 1"},
    {Kind::Value, kPlayer2Row, "PLAYER 2"},
    {Kind::Value, kPlayer3Row, "PLAYER 3"},
    {Kind::Value, kPlayer4Row, "PLAYER 4"},
    {Kind::Heading, -1, "TEXTURES"},
    {Kind::Value, kTextureReplacementRow, "TEXTURE REPLACEMENT"},
    {Kind::Value, kTextureDumpingRow, "TEXTURE DUMPING"},
    {Kind::Value, kDumpFormatRow, "DUMP FORMAT"},
};

constexpr std::string_view kNoclipAction = "noclip";  // bound on the debug page

// the mouse rows, then a bind row for each keyboard and mouse action
const std::vector<Row>& InputRows() {
    static const std::vector<Row> list = [] {
        std::vector<Row> out = {
            {Kind::Heading, -1, "MOUSE"},
            {Kind::Value, kMouseHorizontalRow, "HORIZONTAL SENSITIVITY"},
            {Kind::Value, kMouseVerticalRow, "VERTICAL SENSITIVITY"},
            {Kind::Value, kAimHorizontalRow, "AIM HORIZONTAL SENSITIVITY"},
            {Kind::Value, kAimVerticalRow, "AIM VERTICAL SENSITIVITY"},
            {Kind::Value, kInvertXRow, "INVERT X AXIS"},
            {Kind::Value, kInvertYRow, "INVERT Y AXIS"},
            {Kind::Value, kMouseStaticAimRow, "STATIC MANUAL AIM"},
            {Kind::Heading, -1, "KEYBOARD"},
        };
        size_t count = 0;
        const input::Action* actions = input::Actions(&count);
        const char* section = nullptr;
        for (size_t i = 0; i < count; i++) {
            if (actions[i].id == kNoclipAction) continue;
            if (actions[i].section != section) {
                section = actions[i].section;
                out.push_back({Kind::Heading, -1, section});
            }
            out.push_back({Kind::Bind, int(i), actions[i].label});
        }
        return out;
    }();
    return list;
}

constexpr Row kPadRows[] = {
    {Kind::Heading, -1, "GENERAL"},
    {Kind::Value, kPadHorizontalRow, "HORIZONTAL SENSITIVITY"},
    {Kind::Value, kPadVerticalRow, "VERTICAL SENSITIVITY"},
    {Kind::Value, kPadAimHorizontalRow, "AIM HORIZONTAL SENSITIVITY"},
    {Kind::Value, kPadAimVerticalRow, "AIM VERTICAL SENSITIVITY"},
    {Kind::Value, kPadInvertXRow, "INVERT X AXIS"},
    {Kind::Value, kDeadZoneRow, "DEADZONE"},
    {Kind::Value, kVibrationRow, "VIBRATION STRENGTH"},
    {Kind::Value, kPadStaticAimRow, "STATIC MANUAL AIM"},
    {Kind::Heading, -1, "GYRO"},
    {Kind::Value, kGyroAimingRow, "GYRO AIMING"},
    {Kind::Value, kGyroSensitivityRow, "GYRO SENSITIVITY"},
    {Kind::Value, kGyroAxisRow, "GYRO AXIS"},
    {Kind::Value, kGyroButtonRow, "GYRO BUTTON"},
    {Kind::Value, kGyroButtonModeRow, "GYRO BUTTON MODE"},
    {Kind::Value, kGyroRecenterRow, "RECENTER BUTTON"},
    {Kind::Value, kGyroCalibrateRow, "CALIBRATE GYRO"},
};

// the missions in the game's order (0x17C580) and their parts (0x17E180), as default.xbe's level ids
struct DebugLevel {
    const char* label;
    uint32_t level;
};
constexpr DebugLevel kDebugLevels[] = {
    {"PARIS PRELUDE", 0x09000001},
    {"THE EXCHANGE PART 1", 0x07000005},
    {"THE EXCHANGE PART 2", 0x07000006},
    {"THE EXCHANGE PART 3", 0x07000007},
    {"THE EXCHANGE PART 4", 0x07000008},
    {"ALPINE ESCAPE", 0x09000005},
    {"ENEMIES VANQUISHED", 0x09000006},
    {"DOUBLE CROSS PART 1", 0x07000001},
    {"DOUBLE CROSS PART 2", 0x07000002},
    {"DOUBLE CROSS PART 3", 0x07000003},
    {"DOUBLE CROSS PART 4", 0x07000004},
    {"NIGHT SHIFT PART 1", 0x07000009},
    {"NIGHT SHIFT PART 2", 0x0700000A},
    {"NIGHT SHIFT PART 3", 0x0700000B},
    {"CHAIN REACTION PART 1", 0x0700000C},
    {"CHAIN REACTION PART 2", 0x0700000D},
    {"PHOENIX FIRE PART 1", 0x07000011},
    {"PHOENIX FIRE PART 2", 0x07000012},
    {"PHOENIX FIRE PART 3", 0x0700004A},
    {"PHOENIX FIRE PART 4", 0x07000013},
    {"DEEP DESCENT", 0x09000002},
    {"ISLAND INFILTRATION", 0x09000003},
    {"COUNTDOWN PART 1", 0x07000014},
    {"COUNTDOWN PART 2", 0x07000015},
    {"COUNTDOWN PART 3", 0x07000016},
    {"EQUINOX", 0x0700001B},
};

const std::vector<Row>& DebugRows() {
    static const std::vector<Row> list = [] {
        std::vector<Row> out = {
            {Kind::Heading, -1, "CHEATS"},
            {Kind::Value, kInvincibilityRow, "INVINCIBILITY"},
            {Kind::Value, kInfiniteAmmoRow, "INFINITE AMMO"},
        };
        if (game::HasNoclip()) {
            size_t count = 0;
            const input::Action* actions = input::Actions(&count);
            auto noclip = [](const input::Action& a) { return a.id == kNoclipAction; };
            const input::Action* key = std::find_if(actions, actions + count, noclip);
            out.push_back({Kind::Value, kNoclipRow, "NOCLIP"});
            out.push_back({Kind::Bind, int(key - actions), key->label});
        }
        out.push_back({Kind::Heading, -1, "LOAD LEVEL"});
        for (int i = 0; i < int(std::size(kDebugLevels)); i++) {
            out.push_back({Kind::Level, i, kDebugLevels[size_t(i)].label});
        }
        return out;
    }();
    return list;
}

// the game's options for a section, inserted before rows[at]
void InsertGameOptions(std::vector<Row>& rows, size_t at, game::OptionPlace place) {
    size_t count = 0;
    const game::GameOption* options = game::GameOptions(&count);
    std::vector<Row> joined;
    for (size_t i = 0; i < count; i++) {
        if (options[i].place == place) joined.push_back({Kind::Value, kFirstGameOption + int(i), options[i].label});
    }
    rows.insert(rows.begin() + std::ptrdiff_t(at), joined.begin(), joined.end());
}

size_t IndexOfHeading(const std::vector<Row>& rows, std::string_view label) {
    auto heading = [label](const Row& r) { return r.kind == Kind::Heading && r.label == label; };
    return size_t(std::find_if(rows.begin(), rows.end(), heading) - rows.begin());
}

bool HasGameOption(game::OptionPlace place) {
    size_t count = 0;
    const game::GameOption* options = game::GameOptions(&count);
    return std::any_of(options, options + count, [place](const game::GameOption& o) { return o.place == place; });
}

// GAMEPLAY between GRAPHICS and GENERAL, the game's volumes before VOICE VOLUME at the end of GENERAL
const std::vector<Row>& SettingsRows() {
    static const std::vector<Row> list = [] {
        std::vector<Row> out(std::begin(kSettingsRows), std::end(kSettingsRows));
        auto voice = std::find_if(out.begin(), out.end(), [](const Row& r) { return r.id == kVoiceVolumeRow; });
        InsertGameOptions(out, size_t(voice - out.begin()), game::OptionPlace::General);
        size_t general = IndexOfHeading(out, "GENERAL");
        InsertGameOptions(out, general, game::OptionPlace::Gameplay);
        if (HasGameOption(game::OptionPlace::Gameplay)) {
            out.insert(out.begin() + std::ptrdiff_t(general), {Kind::Heading, -1, "GAMEPLAY"});
        }
        return out;
    }();
    return list;
}

// the game's vibration switch and auto aim before the deadzone, then a bind row for each controller action
const std::vector<Row>& PadRows() {
    static const std::vector<Row> list = [] {
        std::vector<Row> out(std::begin(kPadRows), std::end(kPadRows));
        auto deadzone = std::find_if(out.begin(), out.end(), [](const Row& r) { return r.id == kDeadZoneRow; });
        InsertGameOptions(out, size_t(deadzone - out.begin()), game::OptionPlace::Controller);
        out.push_back({Kind::Heading, -1, "BUTTONS"});
        size_t count = 0;
        const input::PadAction* actions = input::PadActions(&count);
        for (size_t i = 0; i < count; i++) out.push_back({Kind::PadBind, int(i), actions[i].label});
        return out;
    }();
    return list;
}

bool SameDisplay(const Settings& a, const Settings& b) {
    bool same_monitor = MonitorSetting(a) == MonitorSetting(b);
    return same_monitor && a.display_mode == b.display_mode && a.width == b.width && a.height == b.height;
}

void CopyDisplay(Settings& to, const Settings& from) {
    MonitorSetting(to) = MonitorSetting(from);
    to.display_mode = from.display_mode;
    to.width = from.width;
    to.height = from.height;
}

void ApplyLiveStep(const Row& row, int step) {
    StepRow(row.id, Get(), step);
    Save();
}

void ApplyHeldStep(const Row& row, int step) {
    const Settings& live = Get();
    if (!g_display_held) CopyDisplay(g_display, live);
    StepRow(row.id, g_display, step);
    g_display_held = !SameDisplay(g_display, live);
}

void Apply() {
    CopyDisplay(Get(), g_display);
    g_display_held = false;
    ApplyDisplay();
    Save();
}

void CancelCapture() { g_capture.action = -1; }

void RestoreMouseDefaults() {
    const game::Options defaults;
    game::Options& o = game::Opt();
    o.mouse_sensitivity = defaults.mouse_sensitivity;
    o.mouse_vertical_sensitivity = defaults.mouse_vertical_sensitivity;
    o.aim_horizontal_sensitivity = defaults.aim_horizontal_sensitivity;
    o.aim_vertical_sensitivity = defaults.aim_vertical_sensitivity;
    o.invert_mouse = defaults.invert_mouse;
    o.invert_mouse_x = defaults.invert_mouse_x;
    o.mouse_static_aim = defaults.mouse_static_aim;
    input::ResetBindings();
}

void RestorePadDefaults() {
    const game::Options defaults;
    game::Options& o = game::Opt();
    o.pad_horizontal_sensitivity = defaults.pad_horizontal_sensitivity;
    o.pad_vertical_sensitivity = defaults.pad_vertical_sensitivity;
    o.pad_aim_horizontal_sensitivity = defaults.pad_aim_horizontal_sensitivity;
    o.pad_aim_vertical_sensitivity = defaults.pad_aim_vertical_sensitivity;
    o.invert_pad_x = defaults.invert_pad_x;
    o.pad_dead_zone = defaults.pad_dead_zone;
    o.pad_static_aim = defaults.pad_static_aim;
    o.vibration_strength = defaults.vibration_strength;
    o.gyro = defaults.gyro;
    input::ResetPadBindings();
}

void RestoreDefaults(int page) {
    CancelCapture();
    if (page == kInputPage) {
        RestoreMouseDefaults();
        return;
    }
    if (page == kPadPage) {
        RestorePadDefaults();
        return;
    }
    if (page == kDebugPage) {
        game::Opt().invincibility = false;
        game::Opt().infinite_ammo = false;
        game::Opt().noclip = false;
        Save();
        return;
    }
    Settings& s = Get();
    std::string join_ip = s.join_ip;
    s = Settings{};
    s.join_ip = join_ip;
    s.fps_cap = kFpsCapRefresh;
    game::Opt().skip_intros = game::Options{}.skip_intros;
    game::Opt().fov = game::Options{}.fov;
    game::Opt().viewmodel_fov = game::Options{}.viewmodel_fov;
    game::Opt().fps_counter = game::Options{}.fps_counter;
    game::Opt().fmv_scale = game::Options{}.fmv_scale;
    game::Opt().hdr_output = game::Options{}.hdr_output;
    game::Opt().colour_blind = game::Options{}.colour_blind;
    game::Opt().msaa = game::Options{}.msaa;
    game::Opt().taa = game::Options{}.taa;
    game::Opt().fsr = game::Options{}.fsr;
    game::Opt().smaa = game::Options{}.smaa;
    game::Opt().ambient_occlusion = game::Options{}.ambient_occlusion;
    game::Opt().pause_on_focus_loss = game::Options{}.pause_on_focus_loss;
    game::Opt().language = game::Options{}.language;
    game::Opt().voice_volume = game::Options{}.voice_volume;
    audio::SetOutputMode(s.audio_output);
    game::Opt().monitor = game::Options{}.monitor;
    game::Opt().players = game::Options{}.players;
    g_display_held = false;
    ApplyDisplay();
    Save();
}

// Drawing. A row has the label left, then an arrow either side of the value on the right.

struct RowLayout {
    ImVec2 origin;
    float width;
    float height;
    float value_width;
    float block_x;  // left edge of the first arrow
    float value_x;
    float inc_x;    // the second arrow
};

RowLayout MeasureRow() {
    const ImGuiStyle& style = ImGui::GetStyle();
    RowLayout row;
    row.origin = ImGui::GetCursorPos();
    row.width = ImGui::GetContentRegionAvail().x;
    row.height = ImGui::GetFrameHeight();
    row.value_width = ImGui::GetFontSize() * kValueEms;
    float block_width = row.height * kArrowCount + row.value_width + style.ItemSpacing.x * kArrowCount;
    row.block_x = row.origin.x + row.width - block_width;
    row.value_x = row.block_x + row.height + style.ItemSpacing.x;
    row.inc_x = row.value_x + row.value_width + style.ItemSpacing.x;
    return row;
}

// the row is the only nav stop, filled while focused; true once clicked or accepted
bool DrawNavStop(const RowLayout& row) {
    bool pressed = ImGui::Selectable("##row", false, ImGuiSelectableFlags_AllowOverlap, ImVec2(row.width, row.height));
    if (ImGui::IsItemFocused()) {
        ImU32 fill = ImGui::GetColorU32(ImGuiCol_Header);
        ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), fill);
    }
    return pressed;
}

// the focused row steps on the left and right keys
int FocusedStep(const RowLayout& row) {
    DrawNavStop(row);
    if (!ImGui::IsItemFocused()) return 0;
    if (ImGui::IsKeyPressed(ImGuiKey_LeftArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadLeft)) return -1;
    if (ImGui::IsKeyPressed(ImGuiKey_RightArrow) || ImGui::IsKeyPressed(ImGuiKey_GamepadDpadRight)) return 1;
    return 0;
}

void DrawLabel(const RowLayout& row, const char* label) {
    ImGui::SetCursorPos(ImVec2(row.origin.x + ImGui::GetStyle().ItemInnerSpacing.x, row.origin.y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(game::PanelText(label).c_str());
}

void DrawValueText(const RowLayout& row, const char* english) {
    std::string text = game::PanelText(english);
    const char* value = text.c_str();
    float centred = (row.value_width - ImGui::CalcTextSize(value).x) * 0.5f;
    ImGui::SetCursorPos(ImVec2(row.value_x + std::max(centred, 0.0f), row.origin.y));
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(value);
}

// the arrows keep stepping while held
int DrawValueBlock(const RowLayout& row, const char* value) {
    int step = 0;
    ImGui::PushItemFlag(ImGuiItemFlags_NoNav | ImGuiItemFlags_ButtonRepeat, true);
    ImGui::SetCursorPos(ImVec2(row.block_x, row.origin.y));
    if (ImGui::ArrowButton("##dec", ImGuiDir_Left)) step = -1;
    DrawValueText(row, value);
    ImGui::SetCursorPos(ImVec2(row.inc_x, row.origin.y));
    if (ImGui::ArrowButton("##inc", ImGuiDir_Right)) step = 1;
    ImGui::PopItemFlag();
    return step;
}

// closes the PushID a row opened and moves past the row
void EndRow(const RowLayout& row) {
    ImGui::PopID();
    ImGui::SetCursorPos(row.origin);
    ImGui::Dummy(ImVec2(row.width, row.height));
}

// the step asked for this frame, 0 for none
int OptionRow(const char* label, const char* value) {
    RowLayout row = MeasureRow();
    ImGui::PushID(label);
    int key_step = FocusedStep(row);
    DrawLabel(row, label);
    int arrow_step = DrawValueBlock(row, value);
    EndRow(row);
    return arrow_step ? arrow_step : key_step;
}

void DrawHeading(const char* title) {
    float em = ImGui::GetFontSize();
    ImGui::Dummy(ImVec2(0, em * kHeadingGapEms));
    ImGui::PushStyleColor(ImGuiCol_Text, kHeading);
    ImGui::TextUnformatted(game::PanelText(title).c_str());
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0, em * kHeadingAfterEms));
}

void DrawValueRow(const Row& row) {
    bool held = Held(row.id);
    Settings& shown = held && g_display_held ? g_display : Get();
    std::string value = StepRow(row.id, shown, 0);
    int step = OptionRow(row.label, value.c_str());
    if (step == 0) return;
    if (held) {
        ApplyHeldStep(row, step);
    } else {
        ApplyLiveStep(row, step);
    }
}

// Key bindings.

constexpr const char* kUnbound = "UNBOUND";

std::string KeyText(std::string keys) {
    if (keys.empty()) return kUnbound;
    for (char& c : keys) c = c == ',' ? '/' : char(std::toupper(uint8_t(c)));
    return keys;
}

void StartCapture(int action, int slot, bool pad = false) {
    g_capture.action = action;
    g_capture.slot = slot;
    g_capture.pad = pad;
    g_capture.armed = false;
}

void EndCapture() {
    CancelCapture();
    g_capture.held = true;
    g_capture.done_frame = ImGui::GetFrameCount();
}

// a row or a tab was just bound or chosen: nothing may start on the frame after a bind
bool BindingSettled() { return !Capturing() && ImGui::GetFrameCount() > g_capture.done_frame + 1; }

// the row waiting for its key or button, and the prompt it shows
bool CapturingRow(const Row& row) {
    return Capturing() && g_capture.action == row.id && g_capture.pad == (row.kind == Kind::PadBind);
}

const char* CapturePrompt() { return g_capture.pad ? "PRESS A BUTTON" : "PRESS A KEY"; }

// Escape cancels, any other bindable key or mouse button binds; a controller row takes a controller button instead
void PollCapture() {
    if (g_capture.held && input::PressedKey() == 0 && input::PressedPadButton() < 0) g_capture.held = false;
    if (!Capturing()) return;
    int vk = input::PressedKey();
    int button = g_capture.pad ? input::PressedPadButton() : -1;
    if (!g_capture.armed) {
        g_capture.armed = vk == 0 && button < 0;
        return;
    }
    size_t action = size_t(g_capture.action.load());
    if (button >= 0) input::BindPad(action, button);
    else if (vk == 0 || (g_capture.pad && vk != VK_ESCAPE)) return;
    else if (vk != VK_ESCAPE) input::Bind(action, vk, g_capture.slot);
    EndCapture();
}

// the action's key and its alternate as their boxes show them, the alternate blank when there is none
std::vector<std::string> KeyBoxes(size_t action) {
    std::string keys = input::Binding(action);
    size_t comma = keys.find(',');
    std::string second;
    if (comma != std::string::npos) second = keys.substr(comma + 1);
    second = second.substr(0, second.find(','));
    if (!second.empty()) second = KeyText(second);
    return {KeyText(keys.substr(0, comma)), second};
}

constexpr float kKeyBoxEms = 10.0f;  // a key box's width when the row has two

struct KeyBox {
    float x;
    float width;
    bool capturing;
};

// what one box saw this frame
struct BoxInput {
    bool pressed = false;
    bool cleared = false;  // right clicked, or Delete while focused
    bool pointed = false;  // under the mouse or focused
};

// lit while focused, hovered or capturing
BoxInput DrawKeyBox(const RowLayout& row, const KeyBox& box, const std::string& key) {
    ImGui::SetCursorPos(ImVec2(box.x, row.origin.y));
    BoxInput seen;
    seen.pressed = ImGui::InvisibleButton("##key", ImVec2(box.width, row.height));
    bool deleted = ImGui::IsItemFocused() && ImGui::IsKeyPressed(ImGuiKey_Delete, false);
    seen.cleared = ImGui::IsItemClicked(ImGuiMouseButton_Right) || deleted;
    seen.pointed = ImGui::IsItemHovered() || ImGui::IsItemFocused();
    bool lit = box.capturing || ImGui::IsItemFocused() || ImGui::IsItemHovered();
    ImU32 fill = ImGui::GetColorU32(lit ? ImGuiCol_Header : ImGuiCol_FrameBg);
    ImGui::GetWindowDrawList()->AddRectFilled(ImGui::GetItemRectMin(), ImGui::GetItemRectMax(), fill);
    std::string text = game::PanelText(box.capturing ? CapturePrompt() : key);
    float centred = (box.width - ImGui::CalcTextSize(text.c_str()).x) * 0.5f;
    ImGui::SetCursorPos(ImVec2(box.x + std::max(centred, 0.0f), row.origin.y));
    ImGui::AlignTextToFramePadding();
    if (box.capturing) ImGui::PushStyleColor(ImGuiCol_Text, kHeading);
    ImGui::TextUnformatted(text.c_str());
    if (box.capturing) ImGui::PopStyleColor();
    return seen;
}

// what a bind row's boxes saw this frame, each a box or -1
struct BindInput {
    int pressed = -1;
    int cleared = -1;
    int pointed = -1;  // only a box with a key in it
};

// label left, a box per key (the key and its alternate side by side) ending where the other rows' values do;
// Enter or a click on a box starts its capture, a right click or Delete clears it
BindInput BindRow(const char* label, const std::vector<std::string>& keys, int capturing) {
    RowLayout row = MeasureRow();
    ImGui::PushID(label);
    DrawLabel(row, label);
    int count = int(keys.size());
    float spacing = ImGui::GetStyle().ItemSpacing.x;
    float width = count > 1 ? ImGui::GetFontSize() * kKeyBoxEms : row.value_width;
    float end = row.value_x + row.value_width;
    BindInput seen;
    for (int i = 0; i < count; i++) {
        const std::string& key = keys[size_t(i)];
        float x = end - float(count - i) * width - float(count - 1 - i) * spacing;
        ImGui::PushID(i);
        BoxInput box = DrawKeyBox(row, {x, width, capturing == i}, key);
        ImGui::PopID();
        if (box.pressed) seen.pressed = i;
        if (box.cleared) seen.cleared = i;
        if (box.pointed && !key.empty() && key != kUnbound) seen.pointed = i;
    }
    EndRow(row);
    return seen;
}

void DrawBindRow(const Row& row) {
    int capturing = CapturingRow(row) ? g_capture.slot : -1;
    BindInput seen = BindRow(row.label, KeyBoxes(size_t(row.id)), capturing);
    if (seen.pointed >= 0) g_hovered_box = seen.pointed;
    // a Delete that answered a capture is no clear
    if (seen.cleared >= 0 && BindingSettled()) input::Bind(size_t(row.id), 0, seen.cleared);
    if (seen.pressed >= 0 && BindingSettled()) StartCapture(row.id, seen.pressed);
}

// one box; a button moves between actions, so none is cleared
void DrawPadBindRow(const Row& row) {
    std::string button = KeyText(input::PadBindingName(size_t(row.id)));
    BindInput seen = BindRow(row.label, {button}, CapturingRow(row) ? 0 : -1);
    if (seen.pressed >= 0 && BindingSettled()) StartCapture(row.id, 0, true);
}

// a click or accept asks default.xbe for the level and closes the panel
void DrawLevelRow(const Row& row) {
    RowLayout layout = MeasureRow();
    ImGui::PushID(row.label);
    bool chosen = DrawNavStop(layout);
    DrawLabel(layout, row.label);
    EndRow(layout);
    if (!chosen) return;
    game::Opt().debug_level = kDebugLevels[size_t(row.id)].level;
    Save();
    ToggleMenu();
}

void DrawRow(const Row& row) {
    if (row.kind == Kind::Heading) {
        DrawHeading(row.label);
    } else if (row.kind == Kind::Bind) {
        DrawBindRow(row);
    } else if (row.kind == Kind::PadBind) {
        DrawPadBindRow(row);
    } else if (row.kind == Kind::Level) {
        DrawLevelRow(row);
    } else {
        DrawValueRow(row);
    }
}

// Pages. LB and RB step the tabs, one tab a page as wide as they share the line.

int TabStep() {
    return int(ImGui::IsKeyPressed(ImGuiKey_GamepadR1, false)) - int(ImGui::IsKeyPressed(ImGuiKey_GamepadL1, false));
}

// the page's tab, selected by a step when stepped is set; a click selects it
void DrawTab(int page, float width, bool stepped) {
    ImGui::SetNextItemWidth(width);
    ImGuiTabItemFlags flags = stepped && page == g_page ? ImGuiTabItemFlags_SetSelected : 0;
    std::string label = game::PanelText(kPages[page]) + "###" + kPages[page];
    if (!ImGui::BeginTabItem(label.c_str(), nullptr, flags)) return;
    bool clicked = !stepped && page != g_page;
    if (clicked) {
        g_page = page;
        CancelCapture();
    }
    ImGui::EndTabItem();
}

void DrawTabs() {
    // a selection made here shows from the next frame, the tab drawn this one still reads as selected
    int step = TabStep();
    bool stepped = step != 0 && BindingSettled();
    if (stepped) g_page = StepIndex(g_page, step, PageCount());
    ImGui::PushStyleColor(ImGuiCol_Tab, kField);
    ImGui::PushStyleColor(ImGuiCol_TabHovered, kFieldHovered);
    ImGui::PushStyleColor(ImGuiCol_TabSelected, kHighlight);
    ImGui::PushStyleColor(ImGuiCol_TabSelectedOverline, kHeading);
    ImGui::PushStyleVar(ImGuiStyleVar_TabRounding, 0.0f);
    if (ImGui::BeginTabBar("##pages")) {
        int count = PageCount();
        float spacing = ImGui::GetStyle().ItemInnerSpacing.x * float(count - 1);
        float width = (ImGui::GetContentRegionAvail().x - spacing) / float(count);
        for (int page = 0; page < count; page++) DrawTab(page, width, stepped);
        ImGui::EndTabBar();
    }
    ImGui::PopStyleVar();
    ImGui::PopStyleColor(4);
}

void DrawTitle() {
    std::string text = game::PanelText("SETTINGS");
    const char* title = text.c_str();
    float spare = ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize(title).x;
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(spare * 0.5f, 0.0f));
    ImGui::TextUnformatted(title);
}

void DrawHint() {
    const char* hint = "";
    if (Capturing() && g_capture.pad) {
        hint = "Press a controller button to bind, Escape cancels";
    } else if (Capturing()) {
        hint = "Press a key or mouse button to bind, Escape cancels";
    } else if (g_page == kInputPage && g_hovered_box >= 0) {
        hint = "Right click or Delete clears the key";
    } else if (g_page == kDebugPage) {
        hint = "Enter or a click loads the level, from the main menu or in game";
    }
    ImGui::PushStyleColor(ImGuiCol_Text, kDim);
    ImGui::TextUnformatted(game::PanelText(hint).c_str());
    ImGui::PopStyleColor();
}

void DrawFooter() {
    float em = ImGui::GetFontSize();
    float button_width = em * kButtonEms;
    float spacing = ImGui::GetStyle().ItemSpacing.x;
    float spare = ImGui::GetContentRegionAvail().x - button_width * kFooterButtons - spacing * (kFooterButtons - 1);
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max(spare, 0.0f));
    if (ImGui::Button(game::PanelText("Back").c_str(), ImVec2(button_width, 0))) ToggleMenu();
    ImGui::SameLine();
    if (ImGui::Button(game::PanelText("Defaults").c_str(), ImVec2(button_width, 0))) RestoreDefaults(g_page);
    ImGui::SameLine();
    ImGui::BeginDisabled(!g_display_held);
    if (ImGui::Button(game::PanelText("Apply").c_str(), ImVec2(button_width, 0))) Apply();
    ImGui::EndDisabled();
}

// colours and square corners for the panel's window, undone when it goes out of scope
struct PanelStyle {
    PanelStyle() {
        float em = ImGui::GetFontSize();
        for (const auto& [slot, color] : kPanelColors) ImGui::PushStyleColor(slot, color);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, kBorderSize);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, 0.0f);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(em * kPaddingXEms, em * kPaddingYEms));
    }
    ~PanelStyle() {
        ImGui::PopStyleVar(4);
        ImGui::PopStyleColor(int(std::size(kPanelColors)));
    }
};

void DrawPanel() {
    float em = ImGui::GetFontSize();
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(em * kWindowWidthEms, em * kWindowHeightEms), ImGuiCond_Always);
    PanelStyle style;
    if (ImGui::Begin("##settings", nullptr, kWindowFlags)) {
        DrawTitle();
        DrawTabs();
        float footer = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeightWithSpacing() + em;
        ImGui::BeginChild("##rows", ImVec2(0, -footer), ImGuiChildFlags_NavFlattened);
        g_hovered_box = -1;
        size_t count = 0;
        const Row* list = rows::Page(g_page, &count);
        for (size_t i = 0; i < count; i++) DrawRow(list[i]);
        ImGui::EndChild();
        ImGui::Separator();
        DrawHint();
        DrawFooter();
    }
    ImGui::End();
}

}  // namespace

const rows::Row* rows::Page(int page, size_t* count) {
    *count = 0;
    if (page == 0) {
        *count = SettingsRows().size();
        return SettingsRows().data();
    }
    if (page == kPadPage) {
        *count = PadRows().size();
        return PadRows().data();
    }
    if (page == kDebugPage && game::kDebug) {
        *count = DebugRows().size();
        return DebugRows().data();
    }
    if (page != kInputPage) return nullptr;
    *count = InputRows().size();
    return InputRows().data();
}

// the pause menu applies a change at once, display rows too
std::string rows::Value(const Row& row, int step) {
    if (row.kind != Kind::Value && CapturingRow(row)) return CapturePrompt();
    if (row.kind == Kind::Bind) return KeyText(input::Binding(size_t(row.id)));
    if (row.kind == Kind::PadBind) return KeyText(input::PadBindingName(size_t(row.id)));
    if (row.kind != Kind::Value) return {};
    std::string text = StepRow(row.id, Get(), step);
    if (step == 0) return text;
    if (Held(row.id)) ApplyDisplay();
    Save();
    return text;
}

void rows::Defaults(int page) {
    if (page >= 0 && page < PageCount()) RestoreDefaults(page);
}

void rows::Bind(const Row& row) {
    if (Capturing()) return;
    if (row.kind == Kind::Bind) StartCapture(row.id, 0);
    if (row.kind == Kind::PadBind) StartCapture(row.id, 0, true);
}

bool MenuOpen() { return g_open.load(std::memory_order_relaxed); }

bool Capturing() { return g_capture.action >= 0; }

bool CapturingPad() { return Capturing() && g_capture.pad; }

bool BindingHeld() { return Capturing() || g_capture.held; }

void RefreshCursor() {
#ifdef _WIN32
    void* hwnd = Window();
    if (hwnd) PostMessageW(HWND(hwnd), WM_SETCURSOR, WPARAM(hwnd), MAKELPARAM(HTCLIENT, WM_MOUSEMOVE));
#else
    PostRefreshCursor();
#endif
}

void ToggleMenu() {
    g_open.store(!MenuOpen(), std::memory_order_relaxed);
    g_display_held = false;
    CancelCapture();
    input::Settle();
    RefreshCursor();
}

void ToggleTextureReplacement() {
    Get().custom_textures = !Get().custom_textures;
    Save();
}

// ImGui sets the cursor only while the panel is open
void UpdateCursorFlag(ImGuiIO& io) {
    if (MenuOpen()) {
        io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
    } else {
        io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    }
}

void DrawUi(double fps) {
    game::g_fps = float(fps);
    ImGuiIO& io = ImGui::GetIO();
    UpdateCursorFlag(io);
    io.KeyRepeatRate = kRepeatSeconds;
    io.FontGlobalScale = std::max(kMinFontScale, io.DisplaySize.y / kFontScaleLines);
    PollCapture();  // a bind started in the pause menu waits here too
    if (MenuOpen()) DrawPanel();
}

}  // namespace app
