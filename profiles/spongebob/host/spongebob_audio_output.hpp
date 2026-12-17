#pragma once
// Audio output: where every PSP audio call (sceAudioOutput*, the SAS mixer,
// Bink cutscenes) ends up. Applies the volume settings and feeds the mixer.

#include <cstdint>
#include <span>

namespace spongebob {

[[nodiscard]] bool audio_output_enabled();

void audio_output_submit(std::span<const std::int16_t> pcm, std::uint32_t frames,
                         bool stereo, std::uint32_t left, std::uint32_t right,
                         std::uint32_t source_rate, std::uint32_t channel,
                         std::uint64_t start_time_us, std::uint64_t now_us);

// Mixer channel used by sceAudioOutput2 (Bink cutscenes); 0-7 are the game's
// sceAudio channels. The F1 menu's volume sliders treat them separately.
inline constexpr std::uint32_t kAudioVideoChannel = 8u;

void audio_output_advance(std::uint64_t guest_time_us);

void audio_output_reset_channel(std::uint32_t channel);

void audio_output_shutdown();

}
