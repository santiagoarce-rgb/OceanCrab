#include "spongebob_adhoc.hpp"
#include "spongebob_audio_output.hpp"
#include "spongebob_audio_mixer.hpp"
#include "display_window.hpp"
#include "spongebob_render_config.hpp"

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <string>
#include <vector>

#include <SDL.h>

namespace spongebob {
namespace {

struct SdlAudioDevice {
    SDL_AudioDeviceID device{};
    std::vector<std::int16_t> block;
    bool opened{};
    bool failed{};

    [[nodiscard]] const char *backend_name() const noexcept { return "SDL"; }

    bool ensure_open(AudioMixer &mixer) {
        if (opened) return true;
        if (failed) return false;
        if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
            std::cerr << "[audio-host] SDL_InitSubSystem failed: " << SDL_GetError() << "\n";
            failed = true;
            return false;
        }
        SDL_AudioSpec want{};
        want.freq = static_cast<int>(AudioMixer::kSampleRate);
        want.format = AUDIO_S16SYS;
        want.channels = static_cast<Uint8>(AudioMixer::kOutputChannels);
        want.samples = static_cast<Uint16>(AudioMixer::kBlockFrames);
        SDL_AudioSpec got{};
        device = SDL_OpenAudioDevice(nullptr, 0, &want, &got, 0);
        if (device == 0) {
            std::cerr << "[audio-host] SDL_OpenAudioDevice failed: " << SDL_GetError() << "\n";
            failed = true;
            return false;
        }
        SDL_PauseAudioDevice(device, 1);
        block.resize(AudioMixer::kBlockSamples);
        opened = true;
        mixer.note_device_opened();
        std::cerr << "[audio-host] SDL " << got.freq << "Hz channels="
                  << static_cast<int>(got.channels) << " prebuffer_ms="
                  << (mixer.prebuffer_blocks() * AudioMixer::kBlockFrames * 1000u /
                      AudioMixer::kSampleRate) << "\n";
        return true;
    }

    [[nodiscard]] std::size_t outstanding_blocks() const {
        if (device == 0) return 0u;
        return SDL_GetQueuedAudioSize(device) /
            (AudioMixer::kBlockSamples * sizeof(std::int16_t));
    }

    bool begin_block(std::int16_t *&samples) {
        if (outstanding_blocks() >= AudioMixer::kBlockCount) return false;
        if (block.size() != AudioMixer::kBlockSamples) block.resize(AudioMixer::kBlockSamples);
        samples = block.data();
        return true;
    }

    bool commit_block() {
        return SDL_QueueAudio(device, block.data(),
                              static_cast<Uint32>(AudioMixer::kBlockSamples * sizeof(std::int16_t))) == 0;
    }

    void pause_playback() { SDL_PauseAudioDevice(device, 1); }
    void resume_playback() { SDL_PauseAudioDevice(device, 0); }

    void close_device(bool) {
        if (!opened || device == 0) return;
        SDL_PauseAudioDevice(device, 1);
        SDL_ClearQueuedAudio(device);
        SDL_CloseAudioDevice(device);
        device = 0;
        opened = false;
        block.clear();
    }
};

using AudioDevice = SdlAudioDevice;


struct AudioHost {
    std::mutex mutex;
    AudioMixer mixer;
    AudioDevice device;
};

AudioHost &audio_host() {
    static AudioHost host;
    return host;
}

}

bool audio_output_enabled() {
    static const bool enabled = [] {
        if (const char *text = std::getenv("PSPRECOMP_AUDIO"))
            return *text != '\0' && std::string(text) != "0";
        return true;
    }();
    return enabled;
}

void audio_output_submit(std::span<const std::int16_t> pcm, std::uint32_t frames,
                         bool stereo, std::uint32_t left, std::uint32_t right,
                         std::uint32_t source_rate, std::uint32_t channel,
                         std::uint64_t start_time_us, std::uint64_t now_us) {
    if (!audio_output_enabled()) return;
    // Volumes from the F1 menu / [Audio]: master x (game | video), and an
    // optional mute while the window is in the background. Applied as the
    // buffer is queued, so a change is heard after the ~6 prebuffered blocks.
    const AudioConfiguration &audio = spongebob_render_configuration().audio;
    std::uint64_t percent = static_cast<std::uint64_t>(audio.volume) *
                            (channel == kAudioVideoChannel ? audio.video_volume : audio.game_volume);
    if (audio.mute_when_unfocused && !display_window_focused() && adhoc_seat() == 0) percent = 0u;
    if (adhoc_seat() == 2) percent = 0u;  // local mini games: player 2's window is silent (the sound is the same)
    left = static_cast<std::uint32_t>(left * percent / 10000u);
    right = static_cast<std::uint32_t>(right * percent / 10000u);
    AudioHost &host = audio_host();
    std::lock_guard<std::mutex> guard(host.mutex);
    host.mixer.submit(pcm, frames, stereo, left, right, source_rate, channel,
                      start_time_us, now_us, host.device);
}

void audio_output_advance(std::uint64_t guest_time_us) {
    if (!audio_output_enabled()) return;
    AudioHost &host = audio_host();
    std::lock_guard<std::mutex> guard(host.mutex);
    host.mixer.advance(guest_time_us, host.device);
    host.mixer.write_summary(guest_time_us, host.device);
}

void audio_output_reset_channel(std::uint32_t channel) {
    AudioHost &host = audio_host();
    std::lock_guard<std::mutex> guard(host.mutex);
    host.mixer.reset_channel(channel);
}

void audio_output_shutdown() {
    AudioHost &host = audio_host();
    std::lock_guard<std::mutex> guard(host.mutex);
    host.mixer.shutdown(host.device);
}

}
