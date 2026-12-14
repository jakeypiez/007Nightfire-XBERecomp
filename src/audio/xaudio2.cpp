// mixer output through XAudio2 (Windows) or SDL3 AudioStream (macOS / POSIX)
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmreg.h>
#include <xaudio2.h>
#else
#include <SDL3/SDL.h>
#include <chrono>
#endif

#include <atomic>
#include <future>
#include <optional>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "audio/output.h"
#include "core/log.h"

namespace audio {

namespace {

// the console's stereo downmix in the DOLBY image: centre and back pair at -3 dB, no sub
constexpr float kCentreFold = 0.707f;
constexpr float kBackFold = 0.707f;

std::atomic<bool> g_surround{false};
std::atomic<bool> g_mono{false};
std::atomic<uint32_t> g_mode{kOutputAuto};
std::atomic<bool> g_mode_changed{false};
std::atomic<bool> g_paused{false};

const char* OutputName() {
    if (g_mono) return "mono";
    return g_surround ? "5.1" : "stereo";
}

#ifdef _WIN32
constexpr DWORD kFront = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT | SPEAKER_FRONT_CENTER | SPEAKER_LOW_FREQUENCY;
constexpr DWORD kBack = SPEAKER_BACK_LEFT | SPEAKER_BACK_RIGHT;
constexpr DWORD kSide = SPEAKER_SIDE_LEFT | SPEAKER_SIDE_RIGHT;
// the speaker of each source channel, in Speaker order
constexpr DWORD kSourceSpeaker[kChannels] = {SPEAKER_FRONT_LEFT, SPEAKER_FRONT_RIGHT, SPEAKER_FRONT_CENTER,
                                             SPEAKER_LOW_FREQUENCY, SPEAKER_BACK_LEFT, SPEAKER_BACK_RIGHT};

struct Output {
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
};

// the master's speakers have a centre, a sub and a back or side pair
bool HasSurround(DWORD mask) {
    bool back = (mask & kBack) == kBack;
    bool side = (mask & kSide) == kSide;
    return (mask & kFront) == kFront && (back || side);
}

bool WantSurround(uint32_t mode, DWORD mask) {
    if (mode == kOutputAuto) return HasSurround(mask);
    return mode == kOutputSurround;
}

WAVEFORMATEXTENSIBLE MixFormat() {
    // KSDATAFORMAT_SUBTYPE_IEEE_FLOAT: ksmedia.h needs ks.h, which breaks GUID_NULL
    static const GUID kFloat = {0x00000003, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
    WAVEFORMATEXTENSIBLE wf{};
    wf.Format.wFormatTag = WAVE_FORMAT_EXTENSIBLE;
    wf.Format.nChannels = kChannels;
    wf.Format.nSamplesPerSec = kRate;
    wf.Format.wBitsPerSample = 32;
    wf.Format.nBlockAlign = kChannels * sizeof(float);
    wf.Format.nAvgBytesPerSec = kRate * kChannels * sizeof(float);
    wf.Format.cbSize = sizeof(WAVEFORMATEXTENSIBLE) - sizeof(WAVEFORMATEX);
    wf.Samples.wValidBitsPerSample = 32;
    wf.dwChannelMask = kFront | kBack;
    wf.SubFormat = kFloat;
    return wf;
}

// output index of a speaker in a channel mask, outputs follow the mask's bit order
int OutputOf(DWORD mask, DWORD speaker) {
    if (!(mask & speaker)) return -1;
    DWORD below = mask & (speaker - 1);
    int index = 0;
    for (; below; below &= below - 1) index++;
    return index;
}

// every source channel on its own speaker, the back pair on the side pair when the master has no back pair
std::vector<float> SurroundMatrix(DWORD mask, uint32_t outputs) {
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool no_back = (mask & kBack) != kBack;
    for (uint32_t s = 0; s < kChannels; s++) {
        DWORD speaker = kSourceSpeaker[s];
        if (no_back && speaker == SPEAKER_BACK_LEFT) speaker = SPEAKER_SIDE_LEFT;
        if (no_back && speaker == SPEAKER_BACK_RIGHT) speaker = SPEAKER_SIDE_RIGHT;
        int o = OutputOf(mask, speaker);
        if (o >= 0) m[o * kChannels + s] = 1.0f;
    }
    return m;
}

// L = FL + kCentreFold C + kBackFold BL and R = FR + kCentreFold C + kBackFold BR without the sub, on the first two
// outputs. Mono, or a mono master, hears the average of the two, as the console's mono downmix.
std::vector<float> FoldToStereo(uint32_t outputs, bool mono) {
    static const float kLeft[kChannels] = {1, 0, kCentreFold, 0, kBackFold, 0};
    static const float kRight[kChannels] = {0, 1, kCentreFold, 0, 0, kBackFold};
    std::vector<float> m(outputs * kChannels, 0.0f);
    bool average = mono || outputs == 1;
    for (uint32_t s = 0; s < kChannels; s++) {
        float left = kLeft[s];
        float right = kRight[s];
        if (average) {
            left = (kLeft[s] + kRight[s]) * 0.5f;
            right = left;
        }
        m[s] = left;
        if (outputs > 1) m[kChannels + s] = right;
    }
    return m;
}

uint32_t MasterOutputs(IXAudio2MasteringVoice* master) {
    XAUDIO2_VOICE_DETAILS details{};
    master->GetVoiceDetails(&details);
    return details.InputChannels;
}

DWORD MasterMask(IXAudio2MasteringVoice* master, uint32_t outputs) {
    DWORD mask = 0;
    master->GetChannelMask(&mask);
    // a stereo device that names no speakers is the front pair
    if (!mask && outputs == 2) mask = SPEAKER_FRONT_LEFT | SPEAKER_FRONT_RIGHT;
    return mask;
}

void ApplyMatrix(Output& out) {
    uint32_t outputs = MasterOutputs(out.master);
    DWORD mask = MasterMask(out.master, outputs);
    uint32_t mode = g_mode;
    g_surround = WantSurround(mode, mask);
    g_mono = mode == kOutputMono;
    // a 5.1 mix on a device without 5.1 speakers is folded to stereo
    bool own_speakers = g_surround && HasSurround(mask);
    std::vector<float> m = own_speakers ? SurroundMatrix(mask, outputs) : FoldToStereo(outputs, g_mono);
    out.voice->SetOutputMatrix(out.master, kChannels, outputs, m.data());
    LOGR("audio: %s output, %u device channels", OutputName(), outputs);
}

std::optional<Output> Open() {
    Output out;
    if (FAILED(XAudio2Create(&out.xa, 0, XAUDIO2_DEFAULT_PROCESSOR))) return std::nullopt;
    if (FAILED(out.xa->CreateMasteringVoice(&out.master))) return std::nullopt;
    WAVEFORMATEXTENSIBLE wf = MixFormat();
    if (FAILED(out.xa->CreateSourceVoice(&out.voice, &wf.Format))) return std::nullopt;
    ApplyMatrix(out);
    return out;
}

void Pump(Output& out, const std::function<void(float*, uint32_t)>& render) {
    out.voice->Start();
    constexpr uint32_t kFrames = kRate / 100;
    constexpr uint32_t kMinQueued = 3;
    constexpr uint32_t kMaxQueued = 10;
    // one slot more than can be queued, so the one rendered is never one XAudio2 still reads
    constexpr uint32_t kSlots = kMaxQueued + 1;
    std::vector<float> bufs(kSlots * kFrames * kChannels);
    uint32_t depth = kMinQueued;
    bool stopped = false;
    for (uint32_t n = 0;;) {
        if (g_mode_changed.exchange(false)) ApplyMatrix(out);
        if (g_paused != stopped) {
            stopped = !stopped;
            if (stopped) out.voice->Stop();
            else out.voice->Start();
        }
        if (stopped) {
            Sleep(10);
            continue;
        }
        XAUDIO2_VOICE_STATE st;
        out.voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
        // a starved voice crackles: queue one buffer more each time, up to kMaxQueued
        if (n && !st.BuffersQueued && depth < kMaxQueued) {
            depth++;
            LOGI("audio: output starved, queueing %u ms", depth * 10);
        }
        if (st.BuffersQueued >= depth) {
            Sleep(2);
            continue;
        }
        float* b = &bufs[(n % kSlots) * kFrames * kChannels];
        render(b, kFrames);
        XAUDIO2_BUFFER xb{};
        xb.AudioBytes = kFrames * kChannels * sizeof(float);
        xb.pAudioData = reinterpret_cast<const BYTE*>(b);
        out.voice->SubmitSourceBuffer(&xb);
        n++;  // only a submitted buffer takes a slot, XAudio2 still reads the queued ones
    }
}
#else
struct Output {
    SDL_AudioStream* stream = nullptr;
    uint32_t device_channels = 2;
    uint32_t stream_channels = 2;
};

void UpdateMode(Output& out) {
    uint32_t mode = g_mode;
    bool has_surround = out.device_channels >= 6;
    if (mode == kOutputAuto) g_surround = has_surround;
    else g_surround = (mode == kOutputSurround);
    g_mono = (mode == kOutputMono);
    LOGR("audio: %s output, %u device channels", OutputName(), out.device_channels);
}

std::optional<Output> Open() {
    if (!SDL_WasInit(SDL_INIT_AUDIO)) {
        if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            LOGE("audio: SDL_InitSubSystem(AUDIO) failed: %s", SDL_GetError());
            return std::nullopt;
        }
    }
    SDL_AudioSpec dev_spec{};
    int sample_frames = 0;
    uint32_t dev_ch = 2;
    if (SDL_GetAudioDeviceFormat(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &dev_spec, &sample_frames) && dev_spec.channels > 0) {
        dev_ch = uint32_t(dev_spec.channels);
    }
    uint32_t stream_ch = dev_ch >= 6 ? 6 : 2;
    SDL_AudioSpec spec{};
    spec.format = SDL_AUDIO_F32;
    spec.channels = int(stream_ch);
    spec.freq = int(kRate);
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) {
        LOGE("audio: SDL_OpenAudioDeviceStream failed: %s", SDL_GetError());
        return std::nullopt;
    }
    Output out{stream, dev_ch, stream_ch};
    UpdateMode(out);
    SDL_ResumeAudioStreamDevice(stream);
    return out;
}

void Fold(const float* src, float* dst, uint32_t frames, uint32_t out_ch, bool surround, bool mono) {
    if (surround && out_ch >= 6) {
        for (uint32_t i = 0; i < frames; i++) {
            const float* s = src + i * kChannels;
            float* d = dst + i * out_ch;
            for (uint32_t c = 0; c < kChannels; c++) d[c] = s[c];
        }
        return;
    }
    for (uint32_t i = 0; i < frames; i++) {
        const float* s = src + i * kChannels;
        float left = s[0] + kCentreFold * s[2] + kBackFold * s[4];
        float right = s[1] + kCentreFold * s[2] + kBackFold * s[5];
        if (mono) {
            float m = (left + right) * 0.5f;
            left = right = m;
        }
        float* d = dst + i * out_ch;
        d[0] = left;
        if (out_ch > 1) d[1] = right;
        for (uint32_t c = 2; c < out_ch; c++) d[c] = 0.0f;
    }
}

void Pump(Output& out, const std::function<void(float*, uint32_t)>& render) {
    constexpr uint32_t kFrames = kRate / 100;  // 10 ms
    constexpr uint32_t kMinQueued = 3;
    constexpr uint32_t kMaxQueued = 10;
    const uint32_t chunk_bytes = kFrames * out.stream_channels * sizeof(float);
    std::vector<float> src(kFrames * kChannels);
    std::vector<float> dst(kFrames * out.stream_channels);
    uint32_t depth = kMinQueued;
    bool stopped = false;
    for (uint32_t n = 0;;) {
        if (g_mode_changed.exchange(false)) UpdateMode(out);
        if (g_paused != stopped) {
            stopped = !stopped;
            if (stopped) SDL_PauseAudioStreamDevice(out.stream);
            else SDL_ResumeAudioStreamDevice(out.stream);
        }
        if (stopped) {
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            continue;
        }
        int queued = SDL_GetAudioStreamQueued(out.stream);
        if (n && queued <= 0 && depth < kMaxQueued) {
            depth++;
            LOGI("audio: output starved, queueing %u ms", depth * 10);
        }
        if (queued >= int(depth * chunk_bytes)) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            continue;
        }
        render(src.data(), kFrames);
        Fold(src.data(), dst.data(), kFrames, out.stream_channels, g_surround.load(), g_mono.load());
        SDL_PutAudioStreamData(out.stream, dst.data(), int(chunk_bytes));
        n++;
    }
}
#endif

}  // namespace

bool IsSurround() { return g_surround; }

bool IsMono() { return g_mono; }

void SetOutputMode(uint32_t mode) {
    if (g_mode.exchange(mode) != mode) g_mode_changed = true;
}

void SetPaused(bool paused) { g_paused = paused; }

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::promise<void> opened;
    std::future<void> known = opened.get_future();
    std::thread([render, opened = std::move(opened)]() mutable {
#ifdef _WIN32
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
#endif
        std::optional<Output> out = Open();
        opened.set_value();
        if (!out) {
            LOGE("audio: output unavailable, no sound");
            return;
        }
        Pump(*out, render);
    }).detach();
    known.wait();
}

}  // namespace audio
