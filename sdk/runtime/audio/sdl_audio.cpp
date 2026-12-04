// breakdown-recomp patch (native Linux build): mixer output through an SDL3 audio stream (PipeWire, PulseAudio or
// ALSA, as SDL finds them), in place of XAudio2. Same pacing as xaudio2.cpp: 10 ms buffers, at least 30 ms queued,
// one more 10 ms each time the device ran dry, up to 100 ms.
#include <SDL3/SDL.h>

#include <chrono>
#include <thread>
#include <vector>

#include "audio/audio.h"
#include "app/app.h"
#include "core/log.h"
#include "platform/linux/linux_host.h"  // app::Testing

namespace audio {

void StartOutput(std::function<void(float*, uint32_t)> render) {
    std::thread([render] {
        if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
            LOGE("audio: SDL audio unavailable (%s), no sound", SDL_GetError());
            return;
        }
        SDL_AudioSpec spec{SDL_AUDIO_F32, 2, int(kRate)};
        SDL_AudioStream* stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
        if (!stream) {
            LOGE("audio: no output device (%s), no sound", SDL_GetError());
            return;
        }
        LOGI("audio: SDL %s output", SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
        if (app::Testing()) SDL_SetAudioStreamGain(stream, 0.0f);  // a test run is silent
        SDL_ResumeAudioStreamDevice(stream);
        constexpr uint32_t kFrames = kRate / 100;
        constexpr uint32_t kMinQueued = 3, kMaxQueued = 10;
        constexpr int kBufferBytes = int(kFrames * 2 * sizeof(float));
        std::vector<float> buf(kFrames * 2);
        uint32_t depth = kMinQueued;
        for (uint32_t n = 0;;) {
            int queued = SDL_GetAudioStreamQueued(stream);
            // a starved stream crackles: queue one buffer more each time, up to kMaxQueued
            if (n && queued <= 0 && depth < kMaxQueued) {
                depth++;
                LOGI("audio: output starved, queueing %u ms", depth * 10);
            }
            if (queued >= int(depth) * kBufferBytes) {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
                continue;
            }
            render(buf.data(), kFrames);
            SDL_PutAudioStreamData(stream, buf.data(), kBufferBytes);
            n++;
        }
    }).detach();
}

}  // namespace audio
