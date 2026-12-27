// breakdown-recomp patch (native Linux build): mixer output through an SDL3 audio stream (PipeWire, PulseAudio or
// ALSA, as SDL finds them), in place of XAudio2. Same pacing as xaudio2.cpp: 10 ms buffers, at least 30 ms queued,
// one more 10 ms each time the device ran dry, up to 100 ms.
#include <SDL3/SDL.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "app/app.h"
#include "core/log.h"
#include "platform/linux/linux_host.h"  // app::Testing

namespace audio {

namespace {

// mechassault-recomp patch: the test switches of xaudio2.cpp. XBE_TEST_NO_AUDIO=1: the device fails to open, as with
// no device at all; XBE_TEST_AUDIO_LOSS=<seconds> (or _STALL): that long after it opened the device stops taking
// sound, as a lost one would
bool TestNoDevice() {
    static const bool on = [] {
        const char* v = std::getenv("XBE_TEST_NO_AUDIO");
        return v && *v && *v != '0';
    }();
    return on;
}

double TestLossSeconds() {
    static const double s = [] {
        const char* v = std::getenv("XBE_TEST_AUDIO_LOSS");
        if (!v) v = std::getenv("XBE_TEST_AUDIO_STALL");
        return v ? std::atof(v) : 0.0;
    }();
    return s;
}

SDL_AudioStream* Open() {
    if (TestNoDevice()) {
        SDL_SetError("no device (XBE_TEST_NO_AUDIO)");
        return nullptr;
    }
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) return nullptr;
    SDL_AudioSpec spec{SDL_AUDIO_F32, 2, int(kRate)};
    SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
    if (!stream) return nullptr;
    LOGI("audio: SDL %s output", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
    if (app::Testing()) SDL_SetAudioStreamGain(stream, 0.0f);  // a test run is silent
    SDL_ResumeAudioStreamDevice(stream);
    return stream;
}

}  // namespace

// mechassault-recomp patch: the stream packets of dsound.cpp complete only as render mixes them, so speech and music
// streams finish only while something keeps calling it. Before, a failed open (no device, no sound server) left
// nothing calling render and every stream stood still: no briefing or radio line played or ended. Now, as in
// xaudio2.cpp, without a device render runs on a silent real-time clock (10 ms blocks at kRate, the sound thrown
// away) and the default device is tried again every few seconds. A device lost while open SDL handles itself: a
// stream opened on the default device moves to the new default, and a vanished device keeps taking sound at its rate
// until one comes. The one case left, a stream that took nothing for a second, is closed and opened again the same way.
void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::thread([render] {
        using Clock = std::chrono::steady_clock;
        using std::chrono::milliseconds;
        constexpr uint32_t kFrames = kRate / 100;
        constexpr uint32_t kMinQueued = 3, kMaxQueued = 10;
        constexpr int kBufferBytes = int(kFrames * 2 * sizeof(float));
        constexpr auto kBlock = milliseconds(10);
        constexpr auto kRetry = milliseconds(3000);
        constexpr auto kStall = milliseconds(1000);
        std::vector<float> buf(kFrames * 2);
        SDL_AudioStream* stream = nullptr;
        uint32_t depth = kMinQueued, n = 0, tries = 0;
        bool ever_opened = false, test_stopped = false;
        auto now = Clock::now();
        auto retry = now, tick = now, opened = now, fed = now;
        for (;;) {
            now = Clock::now();
            if (!stream) {
                if (now >= retry) {
                    stream = Open();
                    if (stream) {
                        if (tries || ever_opened) LOGR("audio: output open on the default device again");
                        ever_opened = true, test_stopped = false;
                        tries = 0, n = 0, depth = kMinQueued;
                        opened = fed = now;
                        continue;
                    }
                    tries++;
                    if (tries == 1)
                        LOGE("audio: no output device (%s): the sound goes on silently, trying again every %d s",
                             SDL_GetError(), int(kRetry.count() / 1000));
                    else if (tries <= 5 || tries % 20 == 0)
                        LOGW("audio: still no output device (%s), try %u", SDL_GetError(), tries);
                    retry = now + kRetry;
                }
                // the silent clock: one block every 10 ms, the sound thrown away; far behind, it starts from now
                if (now < tick) {
                    std::this_thread::sleep_for(std::max<Clock::duration>(milliseconds(1), tick - now));
                    continue;
                }
                render(buf.data(), kFrames);
                tick += kBlock;
                if (now - tick > 10 * kBlock) tick = now + kBlock;
                continue;
            }
            if (!test_stopped && TestLossSeconds() > 0 &&
                now - opened >= std::chrono::duration<double>(TestLossSeconds())) {
                test_stopped = true;
                LOGR("audio: test, output stalled");
                SDL_PauseAudioStreamDevice(stream);
            }
            int queued = SDL_GetAudioStreamQueued(stream);
            if (queued < 0 || (queued >= int(depth) * kBufferBytes && now - fed > kStall)) {
                LOGW("audio: output stalled, opening the default device again");
                SDL_DestroyAudioStream(stream);
                stream = nullptr;
                tick = now;
                retry = now - opened < kRetry ? now + kRetry : now;
                continue;
            }
            // a starved stream crackles: queue one buffer more each time, up to kMaxQueued
            if (n && queued <= 0 && depth < kMaxQueued) {
                depth++;
                LOGI("audio: output starved, queueing %u ms", depth * 10);
            }
            if (queued >= int(depth) * kBufferBytes) {
                std::this_thread::sleep_for(milliseconds(2));
                continue;
            }
            render(buf.data(), kFrames);
            SDL_PutAudioStreamData(stream, buf.data(), kBufferBytes);
            fed = Clock::now();
            n++;
        }
    }).detach();
}

}  // namespace audio
