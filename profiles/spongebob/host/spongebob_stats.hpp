#pragma once
// Frame statistics for the F1 menu's on-screen stats overlay. The same
// numbers PSPRECOMP_FRAME_PROFILE prints, collected only while the overlay is
// shown (or the variable is set).

#include <cstdint>

namespace spongebob {

struct FrameStats {
    bool valid{};
    double frame_ms{}, game_ms{}, ge_ms{}, vulkan_ms{}, present_ms{}, sleep_ms{};
    double gpu_ms{};                    // GPU time per frame (runs alongside the rest)
    double ge_commands{};               // per frame
    std::uint64_t frames_presented{};   // game frames since boot
    std::uint64_t vblank_waits{};
    std::uint64_t virtual_time_us{};    // emulated PSP clock
};

// Turn collection on/off for the overlay.
void frame_stats_set_live(bool live);

// Averages over the last ~30 frames (valid = false until the first window).
[[nodiscard]] FrameStats frame_stats();

}  // namespace spongebob
