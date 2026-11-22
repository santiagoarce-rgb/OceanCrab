#pragma once
// F1 menu > Game: pause, frame advance and game speed. Set by the menu, read
// at every VBlank wait (sceDisplayWaitVblank* in spongebob_profile.cpp) and
// by the frame pacer.

#include <atomic>
#include <cstdint>

namespace spongebob {

struct GameControl {
    std::atomic<bool> paused{false};
    std::atomic<bool> pause_with_menu{false};     // Timing.PauseWhenMenuOpen
    std::atomic<std::uint32_t> advance_frames{0u}; // frames to run while paused
    std::atomic<std::uint32_t> speed_percent{100u}; // frame pacing target (100 = real time)
    std::atomic<bool> unlimited{false};           // no frame pacing at all
};

GameControl &game_control();

// True while the game should stay parked at the VBlank wait (paused, or the
// menu is open with "pause while open"); consumes frame-advance steps.
[[nodiscard]] bool game_should_pause();

}  // namespace spongebob
