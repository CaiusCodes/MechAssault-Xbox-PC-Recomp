// mixer output through XAudio2
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <mmdeviceapi.h>
#include <xaudio2.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "core/diag.h"
#include "core/log.h"

namespace audio {

namespace {

// mechassault-recomp patch: XBE_AUDIO_WAV=<file> records what is played into a 16-bit stereo WAV, from second
// XBE_AUDIO_WAV_FROM (default 0) for XBE_AUDIO_WAV_SECONDS (default 60), so a test run's sound can be listened to later
struct WavRecorder {
    FILE* f = nullptr;
    uint64_t skip = 0, left = 0, frames = 0;
    WavRecorder() {
        const char* path = std::getenv("XBE_AUDIO_WAV");
        if (!path) return;
        const char* from = std::getenv("XBE_AUDIO_WAV_FROM");
        const char* secs = std::getenv("XBE_AUDIO_WAV_SECONDS");
        skip = uint64_t(from ? std::atof(from) * kRate : 0);
        left = uint64_t((secs ? std::atof(secs) : 60.0) * kRate);
        f = std::fopen(path, "wb");
        if (!f) return;
        uint8_t header[44] = {};
        std::fwrite(header, 1, sizeof(header), f);  // written properly once the length is known
        LOGR("audio: recording to %s", path);
    }
    void Add(const float* b, uint32_t n) {
        if (!f || !left) return;
        uint32_t start = 0;
        if (skip) {
            uint32_t s = uint32_t(std::min<uint64_t>(skip, n));
            skip -= s;
            start = s;
        }
        for (uint32_t i = start; i < n && left; i++, left--, frames++) {
            int16_t s[2];
            for (int c = 0; c < 2; c++) s[c] = int16_t(std::lround(std::clamp(b[i * 2 + c], -1.0f, 1.0f) * 32767.0f));
            std::fwrite(s, sizeof(s), 1, f);
        }
        if (!left) Finish();
    }
    void Finish() {
        if (!f) return;
        auto u32 = [&](uint32_t v) { std::fwrite(&v, 4, 1, f); };
        auto u16 = [&](uint16_t v) { std::fwrite(&v, 2, 1, f); };
        uint32_t data = uint32_t(frames * 4);
        std::fseek(f, 0, SEEK_SET);
        std::fwrite("RIFF", 1, 4, f), u32(36 + data), std::fwrite("WAVEfmt ", 1, 8, f);
        u32(16), u16(1), u16(2), u32(kRate), u32(kRate * 4), u16(4), u16(16);
        std::fwrite("data", 1, 4, f), u32(data);
        std::fclose(f);
        f = nullptr;
        LOGR("audio: recording finished, %.1f s", double(frames) / kRate);
    }
};

// mechassault-recomp patch: test-only switches, so a missing or lost sound device can be tried without touching the
// PC's real devices. XBE_TEST_NO_AUDIO=1 makes the output device fail to open, as on a PC with no device at all;
// XBE_TEST_AUDIO_LOSS=<seconds> stops the engine that long after each open and raises XAudio2's critical error, as a
// lost device does (headphones unplugged, a Bluetooth drop); XBE_TEST_AUDIO_STALL=<seconds> only stops the engine, so
// the voice takes no more buffers without any error.
bool TestNoDevice() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_TEST_NO_AUDIO");
        return v && *v && *v != '0';
    }();
    return on;
}

double TestSeconds(const char* name) {
    const char* v = std::getenv(name);
    return v ? std::atof(v) : 0.0;
}
double TestLossSeconds() {
    static const double s = TestSeconds("XBE_TEST_AUDIO_LOSS");
    return s;
}
double TestStallSeconds() {
    static const double s = TestSeconds("XBE_TEST_AUDIO_STALL");
    return s;
}

// mechassault-recomp patch: with XBE_PERF, the output's peak and RMS every 10 s (is anything playing)
void PerfLevels(const float* b, uint32_t frames) {
    if (!diag::Perf()) return;
    static double sum = 0;
    static float peak = 0;
    static uint64_t count = 0;
    static auto next = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    for (uint32_t i = 0; i < frames * 2; i++) {
        sum += double(b[i]) * b[i];
        peak = std::max(peak, std::fabs(b[i]));
    }
    count += frames * 2;
    if (std::chrono::steady_clock::now() >= next) {
        LOGR("audio: peak %.3f, rms %.4f over 10 s", peak, std::sqrt(sum / double(count ? count : 1)));
        sum = 0, peak = 0, count = 0;
        next += std::chrono::seconds(10);
    }
}

// mechassault-recomp patch: the stream packets of dsound.cpp complete only as Render mixes them, so the game's speech
// and music streams finish only while something keeps calling render. Before, a PC with no sound device (or a
// device that failed to open) never started the output at all, and a device lost while playing (headphones
// unplugged, a Bluetooth drop, the default device taken away) left the voice taking no more buffers: either way the
// mixer stopped and every stream stood still: no briefing or radio line played or ended (Mission 1's opening line
// stayed at its start for good), and the game waits on lines that never end. Now this thread never stops calling
// render. Without a working device it calls it on a silent real-time clock (the same 10 ms blocks at kRate, the
// output thrown away) and tries to open the default device again every few seconds, or at once when Windows reports
// a new device or default; a device lost while open (XAudio2's OnCriticalError, or a voice that took no buffer for a
// second) is closed and opened again on the current default device, the silent clock running meanwhile. The
// teardown and the new engine are made here, on this thread: the callbacks only raise flags.
std::atomic<bool> g_critical{false};       // XAudio2's OnCriticalError
std::atomic<HRESULT> g_critical_hr{S_OK};
std::atomic<bool> g_default_changed{false};  // Windows' default playback device changed
std::atomic<bool> g_device_came{false};      // a playback device was added or became active

struct EngineWatch final : IXAudio2EngineCallback {
    void STDMETHODCALLTYPE OnProcessingPassStart() noexcept override {}
    void STDMETHODCALLTYPE OnProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnCriticalError(HRESULT hr) noexcept override {
        g_critical_hr = hr;
        g_critical = true;
    }
};

// mechassault-recomp patch: a mastering voice made on the default device stays on that device when Windows' default
// changes (headphones plugged in, a Bluetooth headset connected), so the output follows the default by opening again
struct DeviceWatch final : IMMNotificationClient {
    ULONG STDMETHODCALLTYPE AddRef() override { return 1; }  // one static object, never freed
    ULONG STDMETHODCALLTYPE Release() override { return 1; }
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** out) override {
        if (iid == __uuidof(IUnknown) || iid == __uuidof(IMMNotificationClient)) {
            *out = static_cast<IMMNotificationClient*>(this);
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eConsole) g_default_changed = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override {
        g_device_came = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD state) override {
        if (state == DEVICE_STATE_ACTIVE) g_device_came = true;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

void WatchDevices() {
    static DeviceWatch watch;
    IMMDeviceEnumerator* e = nullptr;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&e)))) return;
    if (FAILED(e->RegisterEndpointNotificationCallback(&watch))) LOGW("audio: device changes are not reported");
    // the enumerator is kept: releasing it would end the notifications
}

struct Output {
    IXAudio2* xa = nullptr;
    IXAudio2MasteringVoice* master = nullptr;
    IXAudio2SourceVoice* voice = nullptr;
    EngineWatch watch;
    bool test_stopped = false;  // the test switches stopped this engine

    HRESULT Open() {
        WAVEFORMATEX wf{};
        wf.wFormatTag = WAVE_FORMAT_IEEE_FLOAT;
        wf.nChannels = 2;
        wf.nSamplesPerSec = kRate;
        wf.wBitsPerSample = 32;
        wf.nBlockAlign = 8;
        wf.nAvgBytesPerSec = kRate * 8;
        g_critical = false;
        test_stopped = false;
        HRESULT hr = XAudio2Create(&xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
        if (SUCCEEDED(hr)) hr = xa->RegisterForCallbacks(&watch);
        if (SUCCEEDED(hr) && TestNoDevice()) hr = HRESULT_FROM_WIN32(ERROR_NOT_FOUND);
        if (SUCCEEDED(hr)) hr = xa->CreateMasteringVoice(&master);
        if (SUCCEEDED(hr)) hr = xa->CreateSourceVoice(&voice, &wf);
        if (SUCCEEDED(hr)) hr = voice->Start();
        if (FAILED(hr)) Close();
        return hr;
    }
    void Close() {
        // the voices go first: once DestroyVoice returns, XAudio2 reads none of the buffers it was given
        if (voice) voice->DestroyVoice();
        if (master) master->DestroyVoice();
        if (xa) {
            xa->UnregisterForCallbacks(&watch);
            xa->StopEngine();
            xa->Release();
        }
        voice = nullptr, master = nullptr, xa = nullptr;
    }
};

}  // namespace

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::thread([render] {
        using Clock = std::chrono::steady_clock;
        using std::chrono::milliseconds;
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        WatchDevices();
        constexpr uint32_t kFrames = kRate / 100;
        constexpr uint32_t kMinQueued = 3;
        constexpr uint32_t kMaxQueued = 10;
        // one slot more than can be queued, so the one rendered is never one XAudio2 still reads
        constexpr uint32_t kSlots = kMaxQueued + 1;
        constexpr auto kBlock = milliseconds(10);
        constexpr auto kRetry = milliseconds(3000);  // a missing device is tried again this often
        constexpr auto kStall = milliseconds(1000);  // a voice that took no buffer this long has lost its device
        std::vector<float> bufs(kSlots * kFrames * 2);
        Output out;
        uint32_t depth = kMinQueued, n = 0, slot = 0, tries = 0;
        bool ever_opened = false;
        auto now = Clock::now();
        auto retry = now, tick = now, opened = now, fed = now;
        for (;;) {
            now = Clock::now();
            if (!out.voice) {
                bool came = g_device_came.exchange(false) | g_default_changed.exchange(false);
                if (now >= retry || came) {
                    HRESULT hr = out.Open();
                    if (SUCCEEDED(hr)) {
                        if (tries || ever_opened) LOGR("audio: output open on the default device again");
                        ever_opened = true;
                        tries = 0, n = 0, depth = kMinQueued;
                        opened = fed = now;
                        continue;
                    }
                    tries++;
                    if (tries == 1)
                        LOGE("audio: no output device (%08X): the sound goes on silently, trying again every %d s",
                             unsigned(hr), int(kRetry.count() / 1000));
                    else if (tries <= 5 || tries % 20 == 0)
                        LOGW("audio: still no output device (%08X), try %u", unsigned(hr), tries);
                    retry = now + kRetry;
                }
                // the silent clock: one block every 10 ms, as the device would take them, the sound thrown away.
                // Behind by more than a few blocks (a long render, the PC asleep), it starts again from now
                // rather than racing through the backlog.
                if (now < tick) {
                    Sleep(DWORD(std::max<int64_t>(1, std::chrono::duration_cast<milliseconds>(tick - now).count())));
                    continue;
                }
                render(&bufs[0], kFrames);
                tick += kBlock;
                if (now - tick > 10 * kBlock) tick = now + kBlock;
                continue;
            }
            // mechassault-recomp patch: the test switches' lost device, every XBE_TEST_AUDIO_LOSS (or _STALL)
            // seconds after the output opened: the engine stops, with or without its critical error
            for (double s : {TestLossSeconds(), TestStallSeconds()}) {
                if (s > 0 && now - opened >= std::chrono::duration<double>(s) && !out.test_stopped) {
                    out.test_stopped = true;
                    out.xa->StopEngine();
                    if (s == TestLossSeconds()) {
                        LOGR("audio: test, output device lost");
                        out.watch.OnCriticalError(XAUDIO2_E_DEVICE_INVALIDATED);
                    } else {
                        LOGR("audio: test, output stalled");
                    }
                }
            }
            const char* why = nullptr;
            if (g_critical) why = "device lost";
            else if (g_default_changed.exchange(false)) why = "default device changed";
            XAUDIO2_VOICE_STATE st;
            out.voice->GetState(&st, XAUDIO2_VOICE_NOSAMPLESPLAYED);
            if (!why && st.BuffersQueued >= depth && now - fed > kStall) why = "output stalled";
            if (why) {
                if (g_critical)
                    LOGW("audio: %s (%08X), opening the default device again", why, unsigned(g_critical_hr.load()));
                else
                    LOGW("audio: %s, opening the default device again", why);
                out.Close();
                g_device_came = false;
                tick = now;
                // a device lost again right after it opened waits for the next try, rather than opening in a loop
                retry = now - opened < kRetry ? now + kRetry : now;
                continue;
            }
            // a starved voice crackles: queue one buffer more each time, up to kMaxQueued
            if (n && !st.BuffersQueued && depth < kMaxQueued) {
                depth++;
                LOGI("audio: output starved, queueing %u ms", depth * 10);
            }
            if (st.BuffersQueued >= depth) {
                Sleep(2);
                continue;
            }
            float* b = &bufs[(slot % kSlots) * kFrames * 2];
            render(b, kFrames);
            static WavRecorder recorder;
            recorder.Add(b, kFrames);
            PerfLevels(b, kFrames);
            XAUDIO2_BUFFER xb{};
            xb.AudioBytes = kFrames * 8;
            xb.pAudioData = reinterpret_cast<const BYTE*>(b);
            out.voice->SubmitSourceBuffer(&xb);
            fed = Clock::now();
            n++, slot++;  // only a submitted buffer takes a slot, XAudio2 still reads the queued ones
        }
    }).detach();
}

}  // namespace audio
