// The recompiled game code is built on the player's machine, so a release carries none of it: xbe_recomp translates each
// xbe of GameInfo::images to C++, clang compiles that and links it into <exe>.dll / <exe>.dylib beside the executable,
// all from the compiler folder. The first start does this behind a progress window. Finished objects are kept, so a
// closed window or a crash loses only the files in progress and the next start carries on.
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <xinput.h>
#else
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <spawn.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>
#ifdef __APPLE__
#include <CoreFoundation/CoreFoundation.h>
#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <IOKit/pwr_mgt/IOPMLib.h>
#include <sys/sysctl.h>
#endif
#include "core/win_compat.h"
extern char** environ;
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <fstream>
#include <string_view>
#include <thread>
#include <vector>

#include <toml++/toml.hpp>

#include <SDL3/SDL.h>

#include "app/app.h"
#include "core/input.h"
#include "core/log.h"
#include "hook_exports.h"
#include "image_symbols.h"
#include "kernel/disc.h"

namespace dispatch {
bool Load(const std::filesystem::path& dll);  // cpu/dispatch.cpp
}

namespace app {

namespace {

namespace fs = std::filesystem;

#ifdef _WIN32
// an executable and the xbe recompiled into it, from GameInfo::images, with the config that names that xbe
struct Image {
    std::wstring exe;
    std::string xbe;
    fs::path config;
};

// as CMakePresets.json and CMakeLists.txt compile it for build.bat
constexpr wchar_t kClangFlags[] =
    L"-target x86_64-pc-windows-msvc -fms-compatibility-version=19.40 -std=c++20 -O2 -march=x86-64-v2 "
    L"-fno-strict-aliasing -DNDEBUG -DX86_GAME_CODE -nostdinc -nostdinc++ -w";
constexpr wchar_t kLinkFlags[] = L"/dll /noentry /nodefaultlib /machine:x64 /opt:noicf";
constexpr uint64_t kJobMemory = 512ull << 20;  // a compiler's peak on the biggest file is about half of this
constexpr uint64_t kDiskNeeded = 1ull << 30;    // both images' sources, objects and DLLs, with room to spare

// the F10 panel's colours
constexpr COLORREF kBackground = RGB(33, 8, 10);
constexpr COLORREF kText = RGB(255, 217, 176);
constexpr COLORREF kDim = RGB(173, 92, 84);
constexpr COLORREF kBarEmpty = RGB(56, 15, 13);
constexpr COLORREF kBarFull = RGB(189, 82, 28);

enum class Stage { Translating, Compiling, Linking, Ready };

// written by the build thread, read by the window
struct Progress {
    std::atomic<Stage> stage{Stage::Translating};
    std::atomic<uint64_t> bytes_done{0};
    std::atomic<uint64_t> bytes_total{0};
    std::atomic<uint32_t> files_done{0};
    std::atomic<uint32_t> files_total{0};
    std::atomic<uint32_t> first_wave{1};  // files compiled before the time left is worth showing
    std::atomic<int64_t> compile_start{0};  // steady clock ms
    std::atomic<bool> cancel{false};
};

Progress g_progress;
std::wstring g_failure;  // the step that failed, written by the build thread before it ends
HWND g_window = nullptr;
bool g_start = false;  // the player picked Start once the game was ready
bool g_delete_compiler = false;  // ticked on the ready page
uint64_t g_compiler_bytes = 0;
constexpr UINT kBuildDone = WM_APP + 1;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

fs::path CompilerDir() { return ExeDir() / "compiler"; }

// the config in compiler\config whose [xbe] path is this xbe; an included one has no path
fs::path ConfigFor(const std::string& xbe) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(CompilerDir() / "config", ec)) {
        try {
            toml::table t = toml::parse_file(e.path().string());
            if (fs::path(t["xbe"]["path"].value_or(std::string())).filename() == xbe) return e.path();
        } catch (const toml::parse_error&) {
        }
    }
    return {};
}

std::vector<Image> Images() {
    std::vector<Image> images;
    for (auto& [xbe, exe] : kGame.images) {
        std::string name = exe;
        images.push_back({std::wstring(name.begin(), name.end()), xbe, ConfigFor(xbe)});
    }
    return images;
}

fs::path WorkDir(const Image& image) { return CompilerDir() / "work" / image.exe; }
fs::path CodeDll(const Image& image) { return ExeDir() / (image.exe + L".dll"); }
// the image's runtime, which nightfire.exe loads, and the import library of its exports
fs::path RuntimeDll(const Image& image) { return ExeDir() / (image.exe + L"Runtime.dll"); }
fs::path RuntimeLib(const Image& image) { return CompilerDir() / (image.exe + L"Runtime.lib"); }
fs::path StampFile(const Image& image) { return WorkDir(image) / "built.txt"; }
std::wstring Quote(const fs::path& path) { return L"\"" + path.wstring() + L"\""; }
fs::path CompileLog() { return ExeDir() / "logs" / "compile.log"; }

// keeps the failed step for the message the player sees; false, to return
bool RecordFailure(const std::wstring& what) {
    g_failure = what;
    LOGE("Game code: %ls", what.c_str());
    return false;
}

// an image to build, with what its finished DLL is stamped with
struct Target {
    const Image* image = nullptr;
    std::vector<uint8_t> xbe;
    std::string stamp;
};

// a DLL serves the runtime it was linked against and the xbe it was translated from
bool StampFor(const Image& image, const std::vector<uint8_t>& xbe, std::string& stamp) {
    WIN32_FILE_ATTRIBUTE_DATA exe{};
    fs::path path = RuntimeDll(image);
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &exe)) return false;
    uint64_t size = (uint64_t(exe.nFileSizeHigh) << 32) | exe.nFileSizeLow;
    uint64_t time = (uint64_t(exe.ftLastWriteTime.dwHighDateTime) << 32) | exe.ftLastWriteTime.dwLowDateTime;
    stamp = std::to_string(size) + " " + std::to_string(time) + " " + Sha1(xbe);
    return true;
}

// build.bat's DLL has no stamp: it is current when newer than the runtime it was linked against
bool Current(const Target& target) {
    std::error_code ec;
    fs::file_time_type built = fs::last_write_time(CodeDll(*target.image), ec);
    if (ec) return false;
    std::ifstream f(StampFile(*target.image));
    if (!f) return built > fs::last_write_time(RuntimeDll(*target.image), ec);
    std::string line;
    return std::getline(f, line) && line == target.stamp;
}

// an image's xbe from the game in assets: the extracted file, else the mounted disc image
bool ReadXbe(const GameFiles& game, const char* name, std::vector<uint8_t>& out) {
    if (std::string_view(name) == IMAGE_XBE) {
        out = game.xbe;
        return true;
    }
    std::ifstream f(game.dir / name, std::ios::binary);
    if (f) {
        out.assign(std::istreambuf_iterator<char>(f), {});
        return true;
    }
    const kernel::Disc* disc = kernel::MountedDisc();
    return disc && disc->Load(name, out);
}

std::vector<Target> StaleTargets(const GameFiles& game, const std::vector<Image>& images) {
    std::vector<Target> stale;
    for (const Image& image : images) {
        Target target{&image};
        if (!ReadXbe(game, image.xbe.c_str(), target.xbe)) {
            LOGR("Game code: no %s in the game files, %ls is not built", image.xbe.c_str(), image.exe.c_str());
            continue;
        }
        if (!StampFor(image, target.xbe, target.stamp) || Current(target)) continue;
        stale.push_back(std::move(target));
    }
    return stale;
}

// a source to compile and the object it makes
struct Job {
    fs::path source;
    fs::path object;
    uint64_t bytes = 0;
};

uint32_t PartitionCount(const Image& image) {
    try {
        toml::table t = toml::parse_file(image.config.string());
        return uint32_t(t["xbe"]["partitions"].value_or(int64_t(0)));
    } catch (const toml::parse_error&) {
        return 0;
    }
}

// the newest of what every object of an image is built from besides its own source
fs::file_time_type SharedInputsTime(const Image& image) {
    std::error_code ec;
    fs::file_time_type newest = fs::last_write_time(WorkDir(image) / "x86_recomp_shared.h", ec);
    newest = std::max(newest, fs::last_write_time(CompilerDir() / "clang.exe", ec));
    for (auto& e : fs::recursive_directory_iterator(CompilerDir() / "include", ec))
        newest = std::max(newest, e.last_write_time(ec));
    return newest;
}

// the image's sources whose object is missing or older than what it is built from
void AddJobs(const Image& image, std::vector<Job>& jobs) {
    fs::path work = WorkDir(image);
    std::vector<std::string> names{"x86_func_mapping"};
    for (uint32_t i = 0; i < PartitionCount(image); i++) names.push_back("x86_recomp." + std::to_string(i));
    fs::file_time_type shared = SharedInputsTime(image);
    for (const std::string& name : names) {
        Job job{work / (name + ".cpp"), work / (name + ".obj")};
        std::error_code ec;
        job.bytes = fs::file_size(job.source, ec);
        fs::file_time_type built = fs::last_write_time(job.object, ec);
        if (!ec && built > shared && built > fs::last_write_time(job.source, ec)) continue;
        jobs.push_back(std::move(job));
    }
}

// compilers that run at once: one a logical processor, as many as the free memory holds
size_t Slots() {
    MEMORYSTATUSEX mem{sizeof(mem)};
    GlobalMemoryStatusEx(&mem);
    size_t by_memory = size_t(mem.ullAvailPhys / kJobMemory);
    size_t by_cpu = GetActiveProcessorCount(ALL_PROCESSOR_GROUPS);
    return std::clamp<size_t>(std::min(by_memory, by_cpu), 1, MAXIMUM_WAIT_OBJECTS);
}

// starts and waits on the build's processes; closing the job, or this process ending, ends them all
class Processes {
public:
    Processes() {
        job_ = CreateJobObjectW(nullptr, nullptr);
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limit{};
        limit.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limit, sizeof(limit));
        SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
        DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        DWORD attributes = FILE_ATTRIBUTE_NORMAL;
        log_ = CreateFileW(CompileLog().c_str(), FILE_APPEND_DATA, share, &inherit, CREATE_ALWAYS, attributes, nullptr);
    }
    ~Processes() {
        CloseHandle(job_);
        if (log_ != INVALID_HANDLE_VALUE) CloseHandle(log_);
    }

    // null when it did not start; its output goes to logs\compile.log
    HANDLE Start(std::wstring command, const fs::path& dir) {
        STARTUPINFOW si{sizeof(si)};
        si.dwFlags = STARTF_USESTDHANDLES;
        si.hStdOutput = log_;
        si.hStdError = log_;
        PROCESS_INFORMATION pi{};
        DWORD flags = CREATE_NO_WINDOW | CREATE_SUSPENDED | BELOW_NORMAL_PRIORITY_CLASS;
        if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, flags, nullptr, dir.c_str(), &si, &pi)) {
            LOGE("game code: could not start %ls (%lu)", command.c_str(), GetLastError());
            return nullptr;
        }
        AssignProcessToJobObject(job_, pi.hProcess);
        ResumeThread(pi.hThread);
        CloseHandle(pi.hThread);
        return pi.hProcess;
    }

    // closes the process; 0 when it exited cleanly
    static DWORD ExitCode(HANDLE process) {
        DWORD code = 1;
        GetExitCodeProcess(process, &code);
        CloseHandle(process);
        return code;
    }
    static bool Succeeded(HANDLE process) { return ExitCode(process) == 0; }

    // false when cancelled, which ends every process of the build
    bool WaitAll(std::vector<HANDLE>& processes) {
        while (WaitForMultipleObjects(DWORD(processes.size()), processes.data(), TRUE, 250) == WAIT_TIMEOUT)
            if (g_progress.cancel) return Cancel();
        return true;
    }

    bool Cancel() {
        TerminateJobObject(job_, 1);
        return false;
    }

private:
    HANDLE job_ = nullptr;
    HANDLE log_ = INVALID_HANDLE_VALUE;
};

// xbe_recomp writes each image's C++ into its work folder, the images side by side
bool Translate(std::vector<Target>& targets, Processes& run) {
    std::vector<HANDLE> processes;
    for (Target& target : targets) {
        fs::path work = WorkDir(*target.image);
        fs::path xbe = work / target.image->xbe;
        std::ofstream(xbe, std::ios::binary).write(reinterpret_cast<const char*>(target.xbe.data()), target.xbe.size());
        std::wstring command = Quote(CompilerDir() / "xbe_recomp.exe") + L" " + Quote(target.image->config);
        command += L" " + Quote(xbe) + L" " + Quote(work) + L" --xdk " + Quote(CompilerDir() / "xdk");
        HANDLE process = run.Start(command, work);
        if (!process) return RecordFailure(L"xbe_recomp.exe could not be started.");
        processes.push_back(process);
    }
    if (!run.WaitAll(processes)) return false;
    bool ok = true;
    constexpr DWORD kDllNotFound = 0xC0000135;  // STATUS_DLL_NOT_FOUND, the process never started
    const wchar_t* missing_runtime = L"xbe_recomp.exe needs msvcp140.dll and vcruntime140.dll beside it in the compiler folder. Extract the whole release again, then start the game.";
    for (size_t i = 0; i < processes.size(); i++) {
        DWORD code = Processes::ExitCode(processes[i]);
        const std::string& xbe = targets[i].image->xbe;
        if (code == kDllNotFound) ok = RecordFailure(missing_runtime);
        else if (code) ok = RecordFailure(L"Translating " + std::wstring(xbe.begin(), xbe.end()) + L" failed.");
    }
    return ok;
}

std::wstring CompileCommand(const Job& job) {
    fs::path include = CompilerDir() / "include";
    std::wstring command = Quote(CompilerDir() / "clang.exe") + L" " + kClangFlags;
    command += L" -isystem " + Quote(include / "freestanding") + L" -I" + Quote(include) + L" -c ";
    return command + job.source.filename().wstring() + L" -o " + job.object.filename().wstring() + L".tmp";
}

// an object is written beside its final name and moved there once whole
bool FinishJob(const Job& job, HANDLE process) {
    std::wstring name = job.source.parent_path().filename().wstring() + L"\\" + job.source.filename().wstring();
    if (!Processes::Succeeded(process)) return RecordFailure(L"Compiling " + name + L" failed.");
    fs::path temp = job.object;
    temp += ".tmp";
    std::error_code ec;
    fs::rename(temp, job.object, ec);
    if (ec) return RecordFailure(L"Saving the compiled " + name + L" failed.");
    g_progress.bytes_done += job.bytes;
    g_progress.files_done++;
    return true;
}

// the biggest files first, as many at once as Slots allows
bool Compile(std::vector<Job>& jobs, Processes& run) {
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.bytes > b.bytes; });
    size_t slots = Slots();
    LOGR("Game code: compiling %zu files, %zu at a time", jobs.size(), slots);
    for (const Job& job : jobs) g_progress.bytes_total += job.bytes;
    g_progress.files_total = uint32_t(jobs.size());
    g_progress.first_wave = uint32_t(std::min(slots, jobs.size()));
    g_progress.compile_start = NowMs();
    g_progress.stage = Stage::Compiling;

    std::vector<HANDLE> running;
    std::vector<const Job*> running_jobs;
    size_t next = 0;
    while (next < jobs.size() || !running.empty()) {
        for (; running.size() < slots && next < jobs.size(); next++) {
            HANDLE process = run.Start(CompileCommand(jobs[next]), jobs[next].source.parent_path());
            if (!process) {
                RecordFailure(L"clang.exe could not be started.");
                return run.Cancel();
            }
            running.push_back(process);
            running_jobs.push_back(&jobs[next]);
        }
        DWORD wait = WaitForMultipleObjects(DWORD(running.size()), running.data(), FALSE, 250);
        if (g_progress.cancel) return run.Cancel();
        if (wait == WAIT_TIMEOUT) continue;
        size_t done = wait - WAIT_OBJECT_0;
        if (done >= running.size()) {
            RecordFailure(L"Waiting on the compilers failed.");
            return run.Cancel();
        }
        if (!FinishJob(*running_jobs[done], running[done])) return run.Cancel();
        running.erase(running.begin() + done);
        running_jobs.erase(running_jobs.begin() + done);
    }
    return true;
}

// lld links the objects against the runtime's exports into the DLL, then the stamp says what it was built from
bool Link(const Target& target, Processes& run) {
    const Image& image = *target.image;
    fs::path work = WorkDir(image);
    std::wstring command = Quote(CompilerDir() / "lld-link.exe") + L" " + kLinkFlags + L" /def:exports.def";
    command += L" /implib:code.lib /out:" + Quote(CodeDll(image));
    command += L" " + Quote(RuntimeLib(image)) + L" x86_func_mapping.obj";
    for (uint32_t i = 0; i < PartitionCount(image); i++) command += L" x86_recomp." + std::to_wstring(i) + L".obj";
    std::wstring dll = CodeDll(image).filename().wstring();
    std::vector<HANDLE> process{run.Start(command, work)};
    if (!process[0]) return RecordFailure(L"lld-link.exe could not be started.");
    if (!run.WaitAll(process)) return false;
    if (!Processes::Succeeded(process[0])) {
        std::wstring hint = L" If the game is already running, close it, then start it again.";
        return RecordFailure(L"Linking " + dll + L" failed." + hint);
    }
    std::ofstream(StampFile(image)) << target.stamp << "\n";
    return true;
}

bool Build(std::vector<Target>& targets) {
    Processes run;
    if (!Translate(targets, run)) return false;
    std::vector<Job> jobs;
    for (const Target& target : targets) AddJobs(*target.image, jobs);
    if (!Compile(jobs, run)) return false;
    g_progress.stage = Stage::Linking;
    for (const Target& target : targets)
        if (!Link(target, run)) return false;
    return true;
}

// what stops a build before it starts, for the player to fix; empty when nothing does
std::wstring Blocker(const std::vector<Target>& targets) {
    for (const wchar_t* tool : {L"clang.exe", L"lld-link.exe", L"xbe_recomp.exe"}) {
        std::error_code ec;
        if (!fs::exists(CompilerDir() / tool, ec))
            return L"The compiler folder is missing files. Extract the whole release again, then start the game.";
    }
    for (const Target& target : targets) {
        if (target.image->config.empty())
            return L"The compiler folder is missing files. Extract the whole release again, then start the game.";
        std::error_code ec;
        fs::create_directories(WorkDir(*target.image), ec);
        if (ec)
            return L"The game's folder cannot be written to. Move it somewhere you can write to, such as Documents.";
    }
    ULARGE_INTEGER free{};
    if (GetDiskFreeSpaceExW(CompilerDir().c_str(), &free, nullptr, nullptr) && free.QuadPart < kDiskNeeded)
        return L"Preparing the game needs 1 GB of free space on the drive it is on.";
    return {};
}

std::wstring StageText() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return L"Translating the game's code";
        case Stage::Compiling:
            return L"Compiling the game's code, file " +
                   std::to_wstring(std::min(g_progress.files_done + 1, g_progress.files_total.load())) + L" of " +
                   std::to_wstring(g_progress.files_total);
        case Stage::Linking:
            return L"Linking the game's code";
        default:
            return L"Start the game now?";
    }
}

// from the rate the files compiled so far went at, once every compiler has finished one
std::wstring TimeLeftText() {
    if (g_progress.stage != Stage::Compiling) return {};
    uint64_t done = g_progress.bytes_done;
    if (g_progress.files_done < g_progress.first_wave || !done) return L"Working out the time left";
    double elapsed = double(NowMs() - g_progress.compile_start);
    double left = elapsed * double(g_progress.bytes_total - done) / double(done);
    int minutes = int(left / 60000.0 + 0.5);
    if (minutes < 1) return L"Less than a minute left";
    return L"About " + std::to_wstring(minutes) + (minutes == 1 ? L" minute left" : L" minutes left");
}

float Fraction() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return 0.0f;
        case Stage::Compiling:
            return g_progress.bytes_total ? float(g_progress.bytes_done) / float(g_progress.bytes_total) : 0.0f;
        default:
            return 1.0f;
    }
}

void DrawLine(HDC dc, RECT row, const std::wstring& text, COLORREF color, UINT align) {
    SetTextColor(dc, color);
    DrawTextW(dc, text.c_str(), int(text.size()), &row, align | DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX);
}

void FillBox(HDC dc, const RECT& box, COLORREF color) {
    HBRUSH brush = CreateSolidBrush(color);
    FillRect(dc, &box, brush);
    DeleteObject(brush);
}

// top to bottom: a heading, the stage, the bar, then the percentage and time left, or the buttons once ready
struct Layout {
    RECT heading;
    RECT stage;
    RECT bar;
    RECT bottom;
    RECT start;
    RECT exit;
    RECT delete_toggle;
};

Layout Arrange(const RECT& client, int unit) {
    Layout l;
    l.heading = {client.left + unit, client.top + unit, client.right - unit, client.top + unit * 3};
    l.stage = l.heading;
    OffsetRect(&l.stage, 0, unit * 2);
    l.bar = {l.stage.left, l.stage.bottom + unit / 2, l.stage.right, l.stage.bottom + unit / 2 + unit};
    l.bottom = {l.bar.left, l.bar.bottom + unit / 2, l.bar.right, l.bar.bottom + unit / 2 + unit * 2};
    l.exit = {l.bottom.right - unit * 8, l.bottom.top, l.bottom.right, l.bottom.bottom};
    l.start = {l.exit.left - unit * 9, l.bottom.top, l.exit.left - unit, l.bottom.bottom};
    l.delete_toggle = {l.bottom.left, l.bottom.top, l.start.left - unit, l.bottom.bottom};
    return l;
}

// how lit each ready page control is, 0 to 1, fading with the cursor over it
struct Glow {
    float start = 0;
    float exit = 0;
    float toggle = 0;
};
Glow g_glow;
bool g_pad = false;  // a controller is connected, so the labels name its buttons
constexpr float kFadeMs = 120.0f;

COLORREF Mix(COLORREF from, COLORREF to, float t) {
    auto channel = [t](int a, int b) { return BYTE(a + (b - a) * t + 0.5f); };
    return RGB(channel(GetRValue(from), GetRValue(to)), channel(GetGValue(from), GetGValue(to)),
               channel(GetBValue(from), GetBValue(to)));
}

// the controller button that presses a control, shown only with a controller connected
std::wstring Label(const std::wstring& text, const wchar_t* button) {
    return g_pad ? text + L" (" + button + L")" : text;
}

void PaintButton(HDC dc, const RECT& box, const std::wstring& text, float glow) {
    FillBox(dc, box, Mix(kBarEmpty, kBarFull, glow));
    DrawLine(dc, box, text, Mix(kText, kBackground, glow), DT_CENTER);
}

void PaintChoices(HDC dc, const Layout& l, int unit) {
    PaintButton(dc, l.start, Label(L"Start", L"A"), g_glow.start);
    PaintButton(dc, l.exit, Label(L"Exit", L"B"), g_glow.exit);
    int middle = (l.delete_toggle.top + l.delete_toggle.bottom) / 2;
    RECT box{l.delete_toggle.left, middle - unit / 2, l.delete_toggle.left + unit, middle + unit / 2};
    FillBox(dc, box, Mix(kBarEmpty, kBarFull, g_glow.toggle));
    InflateRect(&box, -unit / 4, -unit / 4);
    if (g_delete_compiler) FillBox(dc, box, Mix(kBarFull, kBackground, g_glow.toggle));
    RECT label = l.delete_toggle;
    label.left += unit * 3 / 2;
    std::wstring megabytes = std::to_wstring(g_compiler_bytes >> 20);
    DrawLine(dc, label, Label(L"Delete the compiler files, " + megabytes + L" MB", L"X"), kText, DT_LEFT);
}

void Paint(HDC dc, const RECT& client, int unit) {
    Layout l = Arrange(client, unit);
    bool ready = g_progress.stage == Stage::Ready;
    FillBox(dc, client, kBackground);
    SetBkMode(dc, TRANSPARENT);
    const wchar_t* heading = ready ? L"The game is ready." : L"Preparing the game for this PC. This only happens once.";
    DrawLine(dc, l.heading, heading, kText, DT_LEFT);
    DrawLine(dc, l.stage, StageText(), kDim, DT_LEFT);
    FillBox(dc, l.bar, kBarEmpty);
    RECT filled = l.bar;
    filled.right = l.bar.left + LONG(float(l.bar.right - l.bar.left) * Fraction());
    FillBox(dc, filled, kBarFull);
    if (ready) {
        PaintChoices(dc, l, unit);
        return;
    }
    DrawLine(dc, l.bottom, std::to_wstring(int(Fraction() * 100.0f)) + L"%", kDim, DT_LEFT);
    DrawLine(dc, l.bottom, TimeLeftText(), kDim, DT_RIGHT);
}

int Unit(HWND hwnd) { return MulDiv(10, GetDpiForWindow(hwnd), 96); }

// painted off screen, then copied, so the bar does not flicker
void PaintWindow(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    HDC memory = CreateCompatibleDC(dc);
    HBITMAP bitmap = CreateCompatibleBitmap(dc, client.right, client.bottom);
    HGDIOBJ old_bitmap = SelectObject(memory, bitmap);
    HGDIOBJ old_font = SelectObject(memory, reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
    Paint(memory, client, Unit(hwnd));
    BitBlt(dc, 0, 0, client.right, client.bottom, memory, 0, 0, SRCCOPY);
    SelectObject(memory, old_font);
    SelectObject(memory, old_bitmap);
    DeleteObject(bitmap);
    DeleteDC(memory);
    EndPaint(hwnd, &ps);
}

// what the compiler folder holds, shown beside the delete box
uint64_t CompilerBytes() {
    uint64_t bytes = 0;
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(CompilerDir(), ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    return bytes;
}

// the game runs from the DLLs alone; a later release brings the compiler again
void DeleteCompiler() {
    std::error_code ec;
    fs::remove_all(CompilerDir(), ec);
    if (ec) LOGE("Game code: deleting the compiler folder failed: %s", ec.message().c_str());
    else LOGR("Game code: compiler folder deleted");
}

void CloseWindowWith(HWND hwnd, bool start) {
    g_start = start;
    if (g_progress.stage == Stage::Ready && g_delete_compiler) DeleteCompiler();
    DeleteObject(reinterpret_cast<HFONT>(GetWindowLongPtrW(hwnd, GWLP_USERDATA)));
    DestroyWindow(hwnd);
}

// once ready: Start or Enter starts the game, Exit, Escape or the close button leaves, Space ticks the delete box
void OnClick(HWND hwnd, LPARAM lp) {
    if (g_progress.stage != Stage::Ready) return;
    RECT client;
    GetClientRect(hwnd, &client);
    Layout l = Arrange(client, Unit(hwnd));
    POINT at{short(LOWORD(lp)), short(HIWORD(lp))};
    if (PtInRect(&l.start, at)) CloseWindowWith(hwnd, true);
    else if (PtInRect(&l.exit, at)) CloseWindowWith(hwnd, false);
    else if (PtInRect(&l.delete_toggle, at)) g_delete_compiler = !g_delete_compiler;
}

float Approach(float glow, bool lit, float step) {
    return lit ? std::min(glow + step, 1.0f) : std::max(glow - step, 0.0f);
}

// read with each repaint: the cursor, so leaving the window or another window over it unlights too, and controllers
void UpdateReadyPage(HWND hwnd) {
    static int64_t last = NowMs();
    int64_t now = NowMs();
    float step = float(now - last) / kFadeMs;
    last = now;
    g_pad = SDL_HasGamepad();
    POINT at;
    GetCursorPos(&at);
    bool over = WindowFromPoint(at) == hwnd;
    ScreenToClient(hwnd, &at);
    RECT client;
    GetClientRect(hwnd, &client);
    Layout l = Arrange(client, Unit(hwnd));
    g_glow.start = Approach(g_glow.start, over && PtInRect(&l.start, at), step);
    g_glow.exit = Approach(g_glow.exit, over && PtInRect(&l.exit, at), step);
    g_glow.toggle = Approach(g_glow.toggle, over && PtInRect(&l.delete_toggle, at), step);
}

// a controller's A starts, B leaves and X ticks the delete box, once ready; on the press, not the hold
void PollController(HWND hwnd) {
    static uint16_t held = 0;
    uint16_t now = input::HeldOnAnyController();
    uint16_t pressed = now & ~held;
    held = now;
    if (g_progress.stage != Stage::Ready) return;
    if (pressed & XINPUT_GAMEPAD_X) g_delete_compiler = !g_delete_compiler;
    if (pressed & XINPUT_GAMEPAD_A) CloseWindowWith(hwnd, true);
    else if (pressed & XINPUT_GAMEPAD_B) CloseWindowWith(hwnd, false);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    bool ready = g_progress.stage == Stage::Ready;
    switch (msg) {
        case WM_PAINT:
            PaintWindow(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_TIMER:
            if (ready) UpdateReadyPage(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            PollController(hwnd);
            return 0;
        case WM_LBUTTONUP:
            OnClick(hwnd, lp);
            return 0;
        case WM_KEYDOWN:
            if (ready && wp == VK_SPACE) g_delete_compiler = !g_delete_compiler;
            if (ready && (wp == VK_RETURN || wp == VK_ESCAPE)) CloseWindowWith(hwnd, wp == VK_RETURN);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_CLOSE: {
            if (ready) {
                CloseWindowWith(hwnd, false);
                return 0;
            }
            const wchar_t* question = L"Stop preparing the game? What is done so far is kept, and the next start carries on.";
            if (MessageBoxW(hwnd, question, kGame.title, MB_YESNO | MB_ICONQUESTION) == IDYES) g_progress.cancel = true;
            return 0;
        }
        case kBuildDone:
            if (!wp) {
                CloseWindowWith(hwnd, false);  // failed or stopped; ready stays up for the player's pick
                return 0;
            }
            g_compiler_bytes = CompilerBytes();
            FlashWindow(hwnd, TRUE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// centred on the primary monitor, sized for its DPI, in the message font
HWND OpenWindow() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));  // IDC_ARROW
    std::wstring class_name = std::wstring(kGame.name) + L"GameCode";
    wc.lpszClassName = class_name.c_str();
    RegisterClassExW(&wc);
    UINT dpi = GetDpiForSystem();
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    RECT r{0, 0, MulDiv(520, dpi, 96), MulDiv(130, dpi, 96)};
    AdjustWindowRectExForDpi(&r, style, FALSE, 0, dpi);
    int w = r.right - r.left;
    int h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - h) / 2;
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, kGame.title, style, x, y, w, h, nullptr, nullptr, inst, nullptr);
    NONCLIENTMETRICSW metrics{sizeof(metrics)};
    SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0, dpi);
    SetWindowLongPtrW(hwnd, GWLP_USERDATA, LONG_PTR(CreateFontIndirectW(&metrics.lfMessageFont)));
    SetTimer(hwnd, 1, 16, nullptr);  // the controller and cursor are read with each repaint
    ShowWindow(hwnd, SW_SHOW);
    return hwnd;
}

// the last lines of logs\compile.log, where a compiler's error is
std::wstring CompileLogTail() {
    constexpr size_t kTailBytes = 1500;
    std::ifstream f(CompileLog(), std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamoff size = f.tellg();
    std::streamoff start = size > std::streamoff(kTailBytes) ? size - std::streamoff(kTailBytes) : 0;
    std::string tail(size_t(size - start), '\0');
    f.seekg(start);
    f.read(tail.data(), std::streamsize(tail.size()));
    if (start) tail.erase(0, tail.find('\n') + 1);  // from a whole line
    int length = MultiByteToWideChar(CP_UTF8, 0, tail.data(), int(tail.size()), nullptr, 0);
    std::wstring text(size_t(length), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, tail.data(), int(tail.size()), text.data(), length);
    return text;
}

void ShowFailure() {
    std::wstring text = L"Preparing the game failed. " + g_failure;
    if (std::wstring tail = CompileLogTail(); !tail.empty()) text += L"\n\nThe last lines of the log:\n\n" + tail;
    text += L"\n\nThe full details are in logs\\compile.log.";
    MessageBoxW(nullptr, text.c_str(), kGame.title, MB_ICONERROR);
}

// the build on its own thread, the window on this one; false when it failed, the player stopped it, or chose Exit
bool BuildWithWindow(std::vector<Target>& targets) {
    if (std::wstring blocker = Blocker(targets); !blocker.empty()) {
        MessageBoxW(nullptr, blocker.c_str(), kGame.title, MB_ICONERROR);
        return false;
    }
    SetThreadExecutionState(ES_CONTINUOUS | ES_SYSTEM_REQUIRED);  // no sleep while it works
    input::Init();
    g_window = OpenWindow();
    bool ok = false;
    std::thread worker([&] {
        ok = Build(targets);
        if (ok) g_progress.stage = Stage::Ready;
        PostMessageW(g_window, kBuildDone, ok, 0);
    });
    MSG msg;
    while (IsWindow(g_window) && GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    worker.join();
    SetThreadExecutionState(ES_CONTINUOUS);
    if (!ok && !g_progress.cancel) ShowFailure();
    return ok && g_start;
}
#else
struct Image {
    std::string exe;
    std::string xbe;
    fs::path config;
};

constexpr uint64_t kJobMemory = 512ull << 20;
constexpr uint64_t kDiskNeeded = 1ull << 30;

struct Rgba {
    uint8_t r, g, b;
};
constexpr Rgba kBackground{33, 8, 10};
constexpr Rgba kText{255, 217, 176};
constexpr Rgba kDim{173, 92, 84};
constexpr Rgba kBarEmpty{56, 15, 13};
constexpr Rgba kBarFull{189, 82, 28};

enum class Stage { Translating, Compiling, Linking, Ready };

struct Progress {
    std::atomic<Stage> stage{Stage::Translating};
    std::atomic<uint64_t> bytes_done{0};
    std::atomic<uint64_t> bytes_total{0};
    std::atomic<uint32_t> files_done{0};
    std::atomic<uint32_t> files_total{0};
    std::atomic<uint32_t> first_wave{1};
    std::atomic<int64_t> compile_start{0};
    std::atomic<bool> cancel{false};
};

Progress g_progress;
std::string g_failure;
bool g_start = false;
bool g_delete_compiler = false;
uint64_t g_compiler_bytes = 0;

int64_t NowMs() {
    using namespace std::chrono;
    return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

fs::path CompilerDir() { return ExeDir() / "compiler"; }

fs::path ConfigFor(const std::string& xbe) {
    std::error_code ec;
    for (auto& e : fs::directory_iterator(CompilerDir() / "config", ec)) {
        try {
            toml::table t = toml::parse_file(e.path().string());
            if (fs::path(t["xbe"]["path"].value_or(std::string())).filename() == xbe) return e.path();
        } catch (const toml::parse_error&) {
        }
    }
    return {};
}

std::vector<Image> Images() {
    std::vector<Image> images;
    for (auto& [xbe, exe] : kGame.images) {
        images.push_back({exe, xbe, ConfigFor(xbe)});
    }
    return images;
}

fs::path WorkDir(const Image& image) { return CompilerDir() / "work" / image.exe; }
#ifdef __APPLE__
fs::path CodeDll(const Image& image) { return ExeDir() / (image.exe + ".dylib"); }
fs::path RuntimeDll(const Image& image) { return ExeDir() / ("lib" + image.exe + "Runtime.dylib"); }
#else
fs::path CodeDll(const Image& image) { return ExeDir() / (image.exe + ".so"); }
fs::path RuntimeDll(const Image& image) { return ExeDir() / ("lib" + image.exe + "Runtime.so"); }
#endif
fs::path OverridesHeader(const Image& image) { return CompilerDir() / (image.exe + "Runtime.overrides.h"); }
fs::path StampFile(const Image& image) { return WorkDir(image) / "built.txt"; }
fs::path CompileLog() { return ExeDir() / "logs" / "compile.log"; }

bool RecordFailure(const std::string& what) {
    g_failure = what;
    LOGE("Game code: %s", what.c_str());
    return false;
}

std::string RunSingleLine(const char* cmd) {
    if (FILE* p = popen(cmd, "r")) {
        char buf[1024] = {};
        if (std::fgets(buf, sizeof(buf), p)) {
            size_t len = std::strlen(buf);
            while (len > 0 && (buf[len - 1] == '\n' || buf[len - 1] == '\r')) buf[--len] = '\0';
            int rc = pclose(p);
            if (rc == 0 && len > 0) return std::string(buf, len);
        } else {
            pclose(p);
        }
    }
    return {};
}

std::string FindSdkRoot() {
#ifdef __APPLE__
    std::string sdk = RunSingleLine("xcrun --show-sdk-path 2>/dev/null");
    if (!sdk.empty()) return sdk;
    const char* fallbacks[] = {
        "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk",
        "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
    };
    for (const char* f : fallbacks) {
        if (access(f, R_OK) == 0) return f;
    }
#endif
    return {};
}

std::string FindClang() {
    std::error_code ec;
    fs::path bundled = CompilerDir() / "clang++";
    if (fs::exists(bundled, ec)) return bundled.string();
#ifdef __APPLE__
    // Prefer xcrun-resolved clang++ (which verifies Xcode/CLT is actually installed without triggering GUI prompt)
    std::string found = RunSingleLine("xcrun -f clang++ 2>/dev/null");
    if (!found.empty() && access(found.c_str(), X_OK) == 0) return found;
    const char* candidates[] = {
        "/Library/Developer/CommandLineTools/usr/bin/clang++",
        "/Applications/Xcode.app/Contents/Developer/Toolchains/XcodeDefault.xctoolchain/usr/bin/clang++",
        "/opt/homebrew/opt/llvm/bin/clang++",
        "/usr/local/opt/llvm/bin/clang++",
    };
    for (const char* c : candidates) {
        if (access(c, X_OK) == 0) return c;
    }
    return {};
#else
    if (access("/usr/bin/clang++", X_OK) == 0) return "/usr/bin/clang++";
    return {};
#endif
}

struct Target {
    const Image* image = nullptr;
    std::vector<uint8_t> xbe;
    std::string stamp;
};

bool StampFor(const Image& image, const std::vector<uint8_t>& xbe, std::string& stamp) {
    struct stat st{};
    fs::path path = RuntimeDll(image);
    if (stat(path.c_str(), &st) != 0) return false;
#ifdef __APPLE__
    uint64_t t = uint64_t(st.st_mtimespec.tv_sec) * 1000000000ull + uint64_t(st.st_mtimespec.tv_nsec);
#else
    uint64_t t = uint64_t(st.st_mtim.tv_sec) * 1000000000ull + uint64_t(st.st_mtim.tv_nsec);
#endif
    stamp = std::to_string(uint64_t(st.st_size)) + " " + std::to_string(t) + " " + Sha1(xbe);
    return true;
}

bool Current(const Target& target) {
    std::error_code ec;
    fs::file_time_type built = fs::last_write_time(CodeDll(*target.image), ec);
    if (ec) return false;
    std::ifstream f(StampFile(*target.image));
    if (!f) return built > fs::last_write_time(RuntimeDll(*target.image), ec);
    std::string line;
    return std::getline(f, line) && line == target.stamp;
}

bool ReadXbe(const GameFiles& game, const char* name, std::vector<uint8_t>& out) {
    if (std::string_view(name) == IMAGE_XBE) {
        out = game.xbe;
        return true;
    }
    std::ifstream f(game.dir / name, std::ios::binary);
    if (f) {
        out.assign(std::istreambuf_iterator<char>(f), {});
        return true;
    }
    const kernel::Disc* disc = kernel::MountedDisc();
    return disc && disc->Load(name, out);
}

std::vector<Target> StaleTargets(const GameFiles& game, const std::vector<Image>& images) {
    std::vector<Target> stale;
    for (const Image& image : images) {
        Target target{&image};
        if (!ReadXbe(game, image.xbe.c_str(), target.xbe)) {
            LOGR("Game code: no %s in the game files, %s is not built", image.xbe.c_str(), image.exe.c_str());
            continue;
        }
        if (!StampFor(image, target.xbe, target.stamp) || Current(target)) continue;
        stale.push_back(std::move(target));
    }
    return stale;
}

struct Job {
    const Image* image = nullptr;
    fs::path source;
    fs::path object;
    uint64_t bytes = 0;
};

uint32_t PartitionCount(const Image& image) {
    try {
        toml::table t = toml::parse_file(image.config.string());
        return uint32_t(t["xbe"]["partitions"].value_or(int64_t(0)));
    } catch (const toml::parse_error&) {
        return 0;
    }
}

fs::file_time_type SharedInputsTime(const Image& image) {
    std::error_code ec;
    fs::file_time_type newest = fs::last_write_time(WorkDir(image) / "x86_recomp_shared.h", ec);
    fs::file_time_type ovr = fs::last_write_time(OverridesHeader(image), ec);
    if (!ec) newest = std::max(newest, ovr);
    for (auto& e : fs::recursive_directory_iterator(CompilerDir() / "include", ec))
        newest = std::max(newest, e.last_write_time(ec));
    return newest;
}

void AddJobs(const Image& image, std::vector<Job>& jobs) {
    fs::path work = WorkDir(image);
    std::vector<std::string> names{"x86_func_mapping"};
    for (uint32_t i = 0; i < PartitionCount(image); i++) names.push_back("x86_recomp." + std::to_string(i));
    fs::file_time_type shared = SharedInputsTime(image);
    for (const std::string& name : names) {
        Job job{&image, work / (name + ".cpp"), work / (name + ".o"), 0};
        std::error_code ec;
        job.bytes = fs::file_size(job.source, ec);
        fs::file_time_type built = fs::last_write_time(job.object, ec);
        if (!ec && built > shared && built > fs::last_write_time(job.source, ec)) continue;
        jobs.push_back(std::move(job));
    }
}

size_t Slots() {
    size_t by_cpu = 4;
    size_t by_mem = 4;
#ifdef __APPLE__
    uint32_t cpus = 0;
    size_t sz = sizeof(cpus);
    if (sysctlbyname("hw.ncpu", &cpus, &sz, nullptr, 0) == 0 && cpus > 0) by_cpu = cpus;
    uint64_t mem = 0;
    sz = sizeof(mem);
    if (sysctlbyname("hw.memsize", &mem, &sz, nullptr, 0) == 0 && mem > 0) by_mem = size_t(mem / (2 * kJobMemory));
#else
    long n = sysconf(_SC_NPROCESSORS_ONLN);
    if (n > 0) by_cpu = size_t(n);
#endif
    return std::clamp<size_t>(std::min(by_mem, by_cpu), 1, 32);
}

class Processes {
public:
    Processes() {
        std::error_code ec;
        fs::create_directories(CompileLog().parent_path(), ec);
        log_fd_ = open(CompileLog().c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_APPEND, 0644);
    }
    ~Processes() {
        Cancel();
        if (log_fd_ >= 0) close(log_fd_);
    }

    pid_t Start(const std::vector<std::string>& args, const fs::path& dir) {
        if (args.empty()) return -1;
        std::vector<char*> argv;
        argv.reserve(args.size() + 1);
        for (const std::string& a : args) argv.push_back(const_cast<char*>(a.c_str()));
        argv.push_back(nullptr);

        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        if (log_fd_ >= 0) {
            posix_spawn_file_actions_adddup2(&actions, log_fd_, STDOUT_FILENO);
            posix_spawn_file_actions_adddup2(&actions, log_fd_, STDERR_FILENO);
        }
#ifdef __APPLE__
        if (!dir.empty()) posix_spawn_file_actions_addchdir_np(&actions, dir.c_str());
#endif
        posix_spawnattr_t attr;
        posix_spawnattr_init(&attr);
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETPGROUP);
        posix_spawnattr_setpgroup(&attr, 0);

        pid_t pid = -1;
        int err = posix_spawn(&pid, args[0].c_str(), &actions, &attr, argv.data(), environ);
        posix_spawn_file_actions_destroy(&actions);
        posix_spawnattr_destroy(&attr);
        if (err != 0) {
            LOGE("game code: posix_spawn failed for %s (%d)", args[0].c_str(), err);
            return -1;
        }
        active_.push_back(pid);
        return pid;
    }

    bool WaitAll(const std::vector<pid_t>& pids, std::vector<int>& codes) {
        codes.assign(pids.size(), -1);
        size_t remaining = pids.size();
        while (remaining > 0) {
            if (g_progress.cancel) return Cancel();
            bool progressed = false;
            for (size_t i = 0; i < pids.size(); i++) {
                if (codes[i] != -1) continue;
                int status = 0;
                pid_t r = waitpid(pids[i], &status, WNOHANG);
                if (r == pids[i]) {
                    codes[i] = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
                    Untrack(pids[i]);
                    remaining--;
                    progressed = true;
                }
            }
            if (!progressed && remaining > 0) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        return true;
    }

    // Waits for any tracked process in `running` to finish; returns index in `running`, or size_t(-1) if cancelled
    size_t WaitAny(const std::vector<pid_t>& running, int& exit_code) {
        while (true) {
            if (g_progress.cancel) {
                Cancel();
                return size_t(-1);
            }
            for (size_t i = 0; i < running.size(); i++) {
                int status = 0;
                pid_t r = waitpid(running[i], &status, WNOHANG);
                if (r == running[i]) {
                    exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
                    Untrack(running[i]);
                    return i;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
    }

    bool Cancel() {
        for (pid_t p : active_) kill(-p, SIGTERM);
        if (!active_.empty()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
            for (pid_t p : active_) {
                kill(-p, SIGKILL);
                int status = 0;
                waitpid(p, &status, 0);
            }
            active_.clear();
        }
        return false;
    }

private:
    void Untrack(pid_t pid) {
        active_.erase(std::remove(active_.begin(), active_.end(), pid), active_.end());
    }

    int log_fd_ = -1;
    std::vector<pid_t> active_;
};

bool Translate(std::vector<Target>& targets, Processes& run) {
    std::vector<pid_t> pids;
    for (Target& target : targets) {
        fs::path work = WorkDir(*target.image);
        fs::path xbe = work / target.image->xbe;
        std::ofstream(xbe, std::ios::binary).write(reinterpret_cast<const char*>(target.xbe.data()), target.xbe.size());
        std::vector<std::string> args = {
            (CompilerDir() / "xbe_recomp").string(),
            target.image->config.string(),
            xbe.string(),
            work.string(),
            "--xdk",
            (CompilerDir() / "xdk").string(),
        };
        pid_t p = run.Start(args, work);
        if (p < 0) return RecordFailure("xbe_recomp could not be started.");
        pids.push_back(p);
    }
    std::vector<int> codes;
    if (!run.WaitAll(pids, codes)) return false;
    bool ok = true;
    for (size_t i = 0; i < codes.size(); i++) {
        if (codes[i] != 0) ok = RecordFailure("Translating " + targets[i].image->xbe + " failed.");
    }
    return ok;
}

std::vector<std::string> CompileArgs(const std::string& clang, const std::string& sdk, const Job& job) {
    fs::path include = CompilerDir() / "include";
    fs::path work = WorkDir(*job.image);
    std::vector<std::string> args = {clang};
#ifdef __APPLE__
#ifdef __aarch64__
    args.push_back("-arch");
    args.push_back("arm64");
#else
    args.push_back("-arch");
    args.push_back("x86_64");
#endif
    if (!sdk.empty()) {
        args.push_back("-isysroot");
        args.push_back(sdk);
    }
#else
    (void)sdk;
#endif
    args.push_back("-std=c++20");
    args.push_back("-O2");
    args.push_back("-fno-strict-aliasing");
    args.push_back("-DNDEBUG");
    args.push_back("-DX86_GAME_CODE");
    args.push_back("-fPIC");
    args.push_back("-w");
    args.push_back("-include");
    args.push_back(OverridesHeader(*job.image).string());
    args.push_back("-I" + include.string());
    args.push_back("-I" + work.string());
    args.push_back("-c");
    args.push_back(job.source.string());
    args.push_back("-o");
    args.push_back(job.object.string() + ".tmp");
    return args;
}

bool FinishJob(const Job& job, int code) {
    std::string name = job.source.parent_path().filename().string() + "/" + job.source.filename().string();
    if (code != 0) return RecordFailure("Compiling " + name + " failed.");
    fs::path temp = job.object;
    temp += ".tmp";
    std::error_code ec;
    fs::rename(temp, job.object, ec);
    if (ec) return RecordFailure("Saving the compiled " + name + " failed.");
    g_progress.bytes_done += job.bytes;
    g_progress.files_done++;
    return true;
}

bool Compile(const std::string& clang, const std::string& sdk, std::vector<Job>& jobs, Processes& run) {
    std::sort(jobs.begin(), jobs.end(), [](const Job& a, const Job& b) { return a.bytes > b.bytes; });
    size_t slots = Slots();
    LOGR("Game code: compiling %zu files, %zu at a time", jobs.size(), slots);
    for (const Job& job : jobs) g_progress.bytes_total += job.bytes;
    g_progress.files_total = uint32_t(jobs.size());
    g_progress.first_wave = uint32_t(std::min(slots, jobs.size()));
    g_progress.compile_start = NowMs();
    g_progress.stage = Stage::Compiling;

    std::vector<pid_t> running;
    std::vector<const Job*> running_jobs;
    size_t next = 0;
    while (next < jobs.size() || !running.empty()) {
        for (; running.size() < slots && next < jobs.size(); next++) {
            pid_t p = run.Start(CompileArgs(clang, sdk, jobs[next]), jobs[next].source.parent_path());
            if (p < 0) {
                RecordFailure("clang++ could not be started.");
                return run.Cancel();
            }
            running.push_back(p);
            running_jobs.push_back(&jobs[next]);
        }
        int code = 1;
        size_t done = run.WaitAny(running, code);
        if (done == size_t(-1)) return false;
        if (!FinishJob(*running_jobs[done], code)) return run.Cancel();
        running.erase(running.begin() + std::ptrdiff_t(done));
        running_jobs.erase(running_jobs.begin() + std::ptrdiff_t(done));
    }
    return true;
}

bool Link(const std::string& clang, const std::string& sdk, const Target& target, Processes& run) {
    const Image& image = *target.image;
    fs::path work = WorkDir(image);
    fs::path out_final = CodeDll(image);
    fs::path out_tmp = out_final;
    out_tmp += ".tmp";

    std::vector<std::string> args = {clang};
#ifdef __APPLE__
#ifdef __aarch64__
    args.push_back("-arch");
    args.push_back("arm64");
#else
    args.push_back("-arch");
    args.push_back("x86_64");
#endif
    if (!sdk.empty()) {
        args.push_back("-isysroot");
        args.push_back(sdk);
    }
    args.push_back("-shared");
    args.push_back("-Wl,-rpath,@loader_path");
    args.push_back("-Wl,-install_name,@loader_path/" + out_final.filename().string());
#else
    (void)sdk;
    args.push_back("-shared");
    args.push_back("-Wl,-rpath,$ORIGIN");
#endif
    args.push_back("-o");
    args.push_back(out_tmp.string());
    args.push_back(RuntimeDll(image).string());
    args.push_back((work / "x86_func_mapping.o").string());
    for (uint32_t i = 0; i < PartitionCount(image); i++)
        args.push_back((work / ("x86_recomp." + std::to_string(i) + ".o")).string());

    pid_t p = run.Start(args, work);
    if (p < 0) return RecordFailure("Linking " + out_final.filename().string() + " could not be started.");
    std::vector<int> codes;
    if (!run.WaitAll({p}, codes)) return false;
    if (codes[0] != 0) {
        return RecordFailure("Linking " + out_final.filename().string() + " failed.");
    }
    std::error_code ec;
    fs::rename(out_tmp, out_final, ec);
    if (ec) return RecordFailure("Saving " + out_final.filename().string() + " failed.");
    std::ofstream(StampFile(image)) << target.stamp << "\n";
    return true;
}

bool Build(const std::string& clang, std::vector<Target>& targets) {
    std::string sdk = FindSdkRoot();
    Processes run;
    if (!Translate(targets, run)) return false;
    std::vector<Job> jobs;
    for (const Target& target : targets) AddJobs(*target.image, jobs);
    if (!Compile(clang, sdk, jobs, run)) return false;
    g_progress.stage = Stage::Linking;
    for (const Target& target : targets)
        if (!Link(clang, sdk, target, run)) return false;
    return true;
}

std::string Blocker(const std::vector<Target>& targets, std::string& clang_out) {
    std::error_code ec;
    if (!fs::exists(CompilerDir() / "xbe_recomp", ec))
        return "The compiler folder is missing xbe_recomp. Re-extract or rebuild the application, then start again.";
    clang_out = FindClang();
    if (clang_out.empty()) {
        return "Xcode Command Line Tools (clang++) are required to prepare the game on this Mac.\n\n"
               "Run 'xcode-select --install' in Terminal, then start the game again.";
    }
    for (const Target& target : targets) {
        if (target.image->config.empty() || !fs::exists(OverridesHeader(*target.image), ec))
            return "The compiler folder is missing config or override files. Re-extract or rebuild the application.";
        fs::create_directories(WorkDir(*target.image), ec);
        if (ec)
            return "The game's folder cannot be written to. Move it somewhere you can write to, such as Applications or Documents.";
    }
    struct statvfs vfs{};
    if (statvfs(CompilerDir().c_str(), &vfs) == 0) {
        uint64_t avail = uint64_t(vfs.f_bavail) * uint64_t(vfs.f_frsize);
        if (avail < kDiskNeeded)
            return "Preparing the game needs 1 GB of free space on the drive it is on.";
    }
    return {};
}

std::string StageText() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return "Translating the game's code";
        case Stage::Compiling:
            return "Compiling the game's code, file " +
                   std::to_string(std::min(g_progress.files_done + 1, g_progress.files_total.load())) + " of " +
                   std::to_string(g_progress.files_total);
        case Stage::Linking:
            return "Linking the game's code";
        default:
            return "Start the game now?";
    }
}

std::string TimeLeftText() {
    if (g_progress.stage != Stage::Compiling) return {};
    uint64_t done = g_progress.bytes_done;
    if (g_progress.files_done < g_progress.first_wave || !done) return "Working out the time left";
    double elapsed = double(NowMs() - g_progress.compile_start);
    double left = elapsed * double(g_progress.bytes_total - done) / double(done);
    int minutes = int(left / 60000.0 + 0.5);
    if (minutes < 1) return "Less than a minute left";
    return "About " + std::to_string(minutes) + (minutes == 1 ? " minute left" : " minutes left");
}

float Fraction() {
    switch (g_progress.stage.load()) {
        case Stage::Translating:
            return 0.0f;
        case Stage::Compiling:
            return g_progress.bytes_total ? float(g_progress.bytes_done) / float(g_progress.bytes_total) : 0.0f;
        default:
            return 1.0f;
    }
}

uint64_t CompilerBytes() {
    uint64_t bytes = 0;
    std::error_code ec;
    for (auto& e : fs::recursive_directory_iterator(CompilerDir(), ec))
        if (e.is_regular_file(ec)) bytes += e.file_size(ec);
    return bytes;
}

void DeleteCompiler() {
    std::error_code ec;
    fs::remove_all(CompilerDir(), ec);
    if (ec) LOGE("Game code: deleting the compiler folder failed: %s", ec.message().c_str());
    else LOGR("Game code: compiler folder deleted");
}

struct Box {
    int x, y, w, h;
    bool Contains(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

struct Layout {
    Box heading;
    Box stage;
    Box bar;
    Box bottom;
    Box start;
    Box exit;
    Box delete_toggle;
};

Layout Arrange(int w, int h, int u) {
    (void)h;
    Layout l{};
    l.heading = {u, u, w - 2 * u, 2 * u};
    l.stage = {u, 3 * u, w - 2 * u, 2 * u};
    l.bar = {u, 5 * u + u / 2, w - 2 * u, u};
    l.bottom = {u, l.bar.y + l.bar.h + u / 2, w - 2 * u, 2 * u};
    l.exit = {l.bottom.x + l.bottom.w - 8 * u, l.bottom.y, 8 * u, l.bottom.h};
    l.start = {l.exit.x - 9 * u, l.bottom.y, 8 * u, l.bottom.h};
    l.delete_toggle = {l.bottom.x, l.bottom.y, l.start.x - u - l.bottom.x, l.bottom.h};
    return l;
}

struct Glow {
    float start = 0;
    float exit = 0;
    float toggle = 0;
};
Glow g_glow;
bool g_pad = false;
constexpr float kFadeMs = 120.0f;

Rgba Mix(Rgba a, Rgba b, float t) {
    auto ch = [t](uint8_t x, uint8_t y) { return uint8_t(std::clamp(int(x + (y - x) * t + 0.5f), 0, 255)); };
    return {ch(a.r, b.r), ch(a.g, b.g), ch(a.b, b.b)};
}

float Approach(float glow, bool lit, float step) {
    return lit ? std::min(glow + step, 1.0f) : std::max(glow - step, 0.0f);
}

std::string Label(const std::string& text, const char* button) {
    return g_pad ? text + " (" + button + ")" : text;
}

#ifdef __APPLE__
void FillBoxCg(CGContextRef ctx, int total_h, const Box& b, Rgba c) {
    CGContextSetRGBFillColor(ctx, c.r / 255.0, c.g / 255.0, c.b / 255.0, 1.0);
    CGContextFillRect(ctx, CGRectMake(b.x, total_h - (b.y + b.h), b.w, b.h));
}

void DrawLineCg(CGContextRef ctx, CTFontRef font, int total_h, const Box& b, const std::string& text, Rgba c, int align) {
    if (text.empty()) return;
    CFStringRef str = CFStringCreateWithBytes(nullptr, reinterpret_cast<const UInt8*>(text.data()), CFIndex(text.size()),
                                              kCFStringEncodingUTF8, false);
    if (!str) return;
    CGFloat comps[4] = {c.r / 255.0, c.g / 255.0, c.b / 255.0, 1.0};
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGColorRef cg_color = CGColorCreate(cs, comps);
    CGColorSpaceRelease(cs);

    const void* keys[] = {kCTFontAttributeName, kCTForegroundColorAttributeName};
    const void* vals[] = {font, cg_color};
    CFDictionaryRef attrs = CFDictionaryCreate(nullptr, keys, vals, 2, &kCFTypeDictionaryKeyCallBacks,
                                               &kCFTypeDictionaryValueCallBacks);
    CFAttributedStringRef attr_str = CFAttributedStringCreate(nullptr, str, attrs);
    CTLineRef line = CTLineCreateWithAttributedString(attr_str);

    CGFloat ascent = 0, descent = 0, leading = 0;
    double width = CTLineGetTypographicBounds(line, &ascent, &descent, &leading);
    double x = b.x;
    if (align == 1) x = b.x + (b.w - width) * 0.5;
    else if (align == 2) x = b.x + b.w - width;
    double box_bottom_cg = total_h - (b.y + b.h);
    double y = box_bottom_cg + (b.h - (ascent + descent)) * 0.5 + descent;

    CGContextSaveGState(ctx);
    CGContextClipToRect(ctx, CGRectMake(b.x, box_bottom_cg, b.w, b.h));
    CGContextSetTextMatrix(ctx, CGAffineTransformIdentity);
    CGContextSetTextPosition(ctx, x, y);
    CTLineDraw(line, ctx);
    CGContextRestoreGState(ctx);

    CFRelease(line);
    CFRelease(attr_str);
    CFRelease(attrs);
    CGColorRelease(cg_color);
    CFRelease(str);
}

void PaintWindowSdl(SDL_Window* win) {
    SDL_Surface* surf = SDL_GetWindowSurface(win);
    if (!surf) return;
    int w = surf->w, h = surf->h;
    int u = std::max(8, h / 11);
    Layout l = Arrange(w, h, u);
    bool ready = g_progress.stage == Stage::Ready;

    std::vector<uint32_t> pixels(size_t(w) * h, 0);
    CGColorSpaceRef cs = CGColorSpaceCreateDeviceRGB();
    CGContextRef ctx = CGBitmapContextCreate(pixels.data(), size_t(w), size_t(h), 8, size_t(w) * 4, cs,
                                             uint32_t(kCGImageAlphaPremultipliedFirst) | uint32_t(kCGBitmapByteOrder32Little));
    CGColorSpaceRelease(cs);
    if (!ctx) return;

    CTFontRef font = CTFontCreateUIFontForLanguage(kCTFontUIFontSystem, CGFloat(u) * 1.25, nullptr);

    FillBoxCg(ctx, h, {0, 0, w, h}, kBackground);
    const char* heading = ready ? "The game is ready." : "Preparing the game for this Mac. This only happens once.";
    DrawLineCg(ctx, font, h, l.heading, heading, kText, 0);
    DrawLineCg(ctx, font, h, l.stage, StageText(), kDim, 0);
    FillBoxCg(ctx, h, l.bar, kBarEmpty);
    Box filled = l.bar;
    filled.w = int(float(l.bar.w) * Fraction());
    if (filled.w > 0) FillBoxCg(ctx, h, filled, kBarFull);

    if (ready) {
        auto paint_btn = [&](const Box& b, const std::string& label, float glow) {
            FillBoxCg(ctx, h, b, Mix(kBarEmpty, kBarFull, glow));
            DrawLineCg(ctx, font, h, b, label, Mix(kText, kBackground, glow), 1);
        };
        paint_btn(l.start, Label("Start", "A"), g_glow.start);
        paint_btn(l.exit, Label("Exit", "B"), g_glow.exit);
        int mid = l.delete_toggle.y + l.delete_toggle.h / 2;
        Box cb{l.delete_toggle.x, mid - u / 2, u, u};
        FillBoxCg(ctx, h, cb, Mix(kBarEmpty, kBarFull, g_glow.toggle));
        if (g_delete_compiler) {
            Box inner{cb.x + u / 4, cb.y + u / 4, std::max(2, cb.w - u / 2), std::max(2, cb.h - u / 2)};
            FillBoxCg(ctx, h, inner, Mix(kBarFull, kBackground, g_glow.toggle));
        }
        Box lbl{l.delete_toggle.x + u * 3 / 2, l.delete_toggle.y, l.delete_toggle.w - u * 3 / 2, l.delete_toggle.h};
        std::string mb = std::to_string(g_compiler_bytes >> 20);
        DrawLineCg(ctx, font, h, lbl, Label("Delete the compiler files, " + mb + " MB", "X"), kText, 0);
    } else {
        DrawLineCg(ctx, font, h, l.bottom, std::to_string(int(Fraction() * 100.0f)) + "%", kDim, 0);
        DrawLineCg(ctx, font, h, l.bottom, TimeLeftText(), kDim, 2);
    }

    CFRelease(font);
    CGContextRelease(ctx);

    SDL_Surface* src = SDL_CreateSurfaceFrom(w, h, SDL_PIXELFORMAT_BGRA32, pixels.data(), w * 4);
    if (src) {
        SDL_BlitSurface(src, nullptr, surf, nullptr);
        SDL_DestroySurface(src);
        SDL_UpdateWindowSurface(win);
    }
}
#else
void PaintWindowSdl(SDL_Window* win) {
    SDL_Surface* surf = SDL_GetWindowSurface(win);
    if (!surf) return;
    SDL_FillSurfaceRect(surf, nullptr, SDL_MapSurfaceRGB(surf, kBackground.r, kBackground.g, kBackground.b));
    SDL_UpdateWindowSurface(win);
}
#endif

std::string CompileLogTail() {
    constexpr size_t kTailBytes = 1500;
    std::ifstream f(CompileLog(), std::ios::binary | std::ios::ate);
    if (!f) return {};
    std::streamoff size = f.tellg();
    std::streamoff start = size > std::streamoff(kTailBytes) ? size - std::streamoff(kTailBytes) : 0;
    std::string tail(size_t(size - start), '\0');
    f.seekg(start);
    f.read(tail.data(), std::streamsize(tail.size()));
    if (start) {
        size_t nl = tail.find('\n');
        if (nl != std::string::npos) tail.erase(0, nl + 1);
    }
    return tail;
}

void ShowFailure() {
    std::string text = "Preparing the game failed. " + g_failure;
    if (std::string tail = CompileLogTail(); !tail.empty()) text += "\n\nThe last lines of the log:\n\n" + tail;
    text += "\n\nThe full details are in logs/compile.log.";
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, WideToUtf8(kGame.title).c_str(), text.c_str(), nullptr);
}

bool BuildWithWindow(std::vector<Target>& targets) {
    std::string clang;
    if (std::string blocker = Blocker(targets, clang); !blocker.empty()) {
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, WideToUtf8(kGame.title).c_str(), blocker.c_str(), nullptr);
        return false;
    }

#ifdef __APPLE__
    IOPMAssertionID sleep_assertion = 0;
    bool has_assertion =
        IOPMAssertionCreateWithName(kIOPMAssertionTypePreventUserIdleSystemSleep, kIOPMAssertionLevelOn,
                                    CFSTR("Preparing 007 Nightfire"), &sleep_assertion) == kIOReturnSuccess;
#endif

    input::Init();
    g_progress.stage = Stage::Translating;
    g_progress.bytes_done = 0;
    g_progress.bytes_total = 0;
    g_progress.files_done = 0;
    g_progress.files_total = 0;
    g_progress.cancel = false;
    g_start = false;
    g_delete_compiler = false;
    g_glow = {};

    std::string title = WideToUtf8(kGame.title);
    SDL_Window* win = SDL_CreateWindow(title.c_str(), 560, 140, SDL_WINDOW_HIGH_PIXEL_DENSITY);
    if (win) SDL_SetWindowPosition(win, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED);

    std::atomic<bool> build_done{false};
    std::atomic<bool> build_ok{false};
    std::thread worker([&] {
        bool ok = Build(clang, targets);
        if (ok) {
            g_compiler_bytes = CompilerBytes();
            g_progress.stage = Stage::Ready;
        }
        build_ok.store(ok);
        build_done.store(true);
    });

    bool open = (win != nullptr);
    bool announced_ready = false;
    int64_t last_tick = NowMs();
    uint16_t pad_held = 0;
    float mx = -1.0f, my = -1.0f;
    bool mouse_in = false;

    auto close_with = [&](bool start) {
        g_start = start;
        if (g_progress.stage == Stage::Ready && g_delete_compiler) DeleteCompiler();
        open = false;
    };

    while (open) {
        if (build_done.load() && !announced_ready) {
            announced_ready = true;
            if (!build_ok.load()) {
                close_with(false);
                break;
            }
            if (win) SDL_FlashWindow(win, SDL_FLASH_UNTIL_FOCUSED);
        }

        SDL_Event ev;
        while (SDL_PollEvent(&ev)) {
            input::ProcessSdlEvent(&ev);
            bool ready = g_progress.stage == Stage::Ready;
            if (ev.type == SDL_EVENT_QUIT ||
                (ev.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && win &&
                 ev.window.windowID == SDL_GetWindowID(win))) {
                if (ready) {
                    close_with(false);
                } else {
                    const SDL_MessageBoxButtonData buttons[] = {
                        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "No"},
                        {0, 1, "Yes"},
                    };
                    SDL_MessageBoxData mb{};
                    mb.flags = SDL_MESSAGEBOX_INFORMATION;
                    mb.window = win;
                    mb.title = title.c_str();
                    mb.message = "Stop preparing the game? What is done so far is kept, and the next start carries on.";
                    mb.numbuttons = 2;
                    mb.buttons = buttons;
                    int pressed = 0;
                    if (SDL_ShowMessageBox(&mb, &pressed) && pressed == 1) g_progress.cancel = true;
                }
            } else if (ev.type == SDL_EVENT_MOUSE_MOTION) {
                mx = ev.motion.x;
                my = ev.motion.y;
                mouse_in = true;
            } else if (ev.type == SDL_EVENT_WINDOW_MOUSE_LEAVE) {
                mouse_in = false;
            } else if (ev.type == SDL_EVENT_MOUSE_BUTTON_UP && ev.button.button == SDL_BUTTON_LEFT && ready && win) {
                int lw = 0, lh = 0, pw = 0, ph = 0;
                SDL_GetWindowSize(win, &lw, &lh);
                SDL_GetWindowSizeInPixels(win, &pw, &ph);
                float sx = lw > 0 ? float(pw) / float(lw) : 1.0f;
                float sy = lh > 0 ? float(ph) / float(lh) : 1.0f;
                int u = std::max(8, ph / 11);
                Layout l = Arrange(pw, ph, u);
                int px = int(ev.button.x * sx);
                int py = int(ev.button.y * sy);
                if (l.start.Contains(px, py)) close_with(true);
                else if (l.exit.Contains(px, py)) close_with(false);
                else if (l.delete_toggle.Contains(px, py)) g_delete_compiler = !g_delete_compiler;
            } else if (ev.type == SDL_EVENT_KEY_DOWN && ready) {
                if (ev.key.scancode == SDL_SCANCODE_SPACE) g_delete_compiler = !g_delete_compiler;
                else if (ev.key.scancode == SDL_SCANCODE_RETURN || ev.key.scancode == SDL_SCANCODE_KP_ENTER) close_with(true);
                else if (ev.key.scancode == SDL_SCANCODE_ESCAPE) close_with(false);
            }
        }

        input::PollGamepadsMainThread();
        uint16_t pad_now = input::HeldOnAnyController();
        uint16_t pad_pressed = pad_now & ~pad_held;
        pad_held = pad_now;
        if (g_progress.stage == Stage::Ready) {
            if (pad_pressed & XINPUT_GAMEPAD_X) g_delete_compiler = !g_delete_compiler;
            if (pad_pressed & XINPUT_GAMEPAD_A) close_with(true);
            else if (pad_pressed & XINPUT_GAMEPAD_B) close_with(false);

            int64_t now = NowMs();
            float step = float(now - last_tick) / kFadeMs;
            last_tick = now;
            g_pad = SDL_HasGamepad();
            int lw = 0, lh = 0, pw = 0, ph = 0;
            SDL_GetWindowSize(win, &lw, &lh);
            SDL_GetWindowSizeInPixels(win, &pw, &ph);
            float sx = lw > 0 ? float(pw) / float(lw) : 1.0f;
            float sy = lh > 0 ? float(ph) / float(lh) : 1.0f;
            int u = std::max(8, ph / 11);
            Layout l = Arrange(pw, ph, u);
            int px = int(mx * sx);
            int py = int(my * sy);
            g_glow.start = Approach(g_glow.start, mouse_in && l.start.Contains(px, py), step);
            g_glow.exit = Approach(g_glow.exit, mouse_in && l.exit.Contains(px, py), step);
            g_glow.toggle = Approach(g_glow.toggle, mouse_in && l.delete_toggle.Contains(px, py), step);
        }

        if (open && win) PaintWindowSdl(win);
        if (open) std::this_thread::sleep_for(std::chrono::milliseconds(16));
    }

    worker.join();
    if (win) SDL_DestroyWindow(win);
#ifdef __APPLE__
    if (has_assertion) IOPMAssertionRelease(sleep_assertion);
#endif
    if (!build_ok.load() && !g_progress.cancel) ShowFailure();
    return build_ok.load() && g_start;
}
#endif

}  // namespace

bool PrepareGameCode(const GameFiles& game) {
#ifdef _WIN32
    // one build at a time: a second copy of the game started meanwhile waits for it, then finds the DLL current
    std::wstring mutex_name = std::wstring(kGame.name) + L"-GameCode";
    HANDLE lock = CreateMutexW(nullptr, FALSE, mutex_name.c_str());
    WaitForSingleObject(lock, INFINITE);
    std::vector<Image> images = Images();
    std::vector<Target> stale = StaleTargets(game, images);
    for (const Target& target : stale) LOGR("Game code: building %ls.dll", target.image->exe.c_str());
    bool built = stale.empty() || BuildWithWindow(stale);
    ReleaseMutex(lock);
    CloseHandle(lock);
    if (!built) return false;
    for (const Image& image : images)
        if (image.xbe == IMAGE_XBE && dispatch::Load(CodeDll(image))) return true;
    MessageBoxW(nullptr, L"The game's code could not be loaded, see the log in the logs folder.", kGame.title,
                MB_ICONERROR);
    return false;
#else
    std::error_code ec;
    fs::path lock_path = ExeDir() / "logs" / "gamecode.lock";
    fs::create_directories(lock_path.parent_path(), ec);
    int lock_fd = open(lock_path.c_str(), O_CREAT | O_RDWR, 0644);
    if (lock_fd >= 0) flock(lock_fd, LOCK_EX);

    std::vector<Image> images = Images();
    std::vector<Target> stale = StaleTargets(game, images);
    for (const Target& target : stale) LOGR("Game code: building %s", CodeDll(*target.image).filename().string().c_str());
    bool built = stale.empty() || BuildWithWindow(stale);

    if (lock_fd >= 0) {
        flock(lock_fd, LOCK_UN);
        close(lock_fd);
    }
    if (!built) return false;
    for (const Image& image : images)
        if (image.xbe == IMAGE_XBE && dispatch::Load(CodeDll(image))) return true;
    SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, WideToUtf8(kGame.title).c_str(),
                             "The game's code could not be loaded, see the log in the logs folder.", nullptr);
    return false;
#endif
}

}  // namespace app
