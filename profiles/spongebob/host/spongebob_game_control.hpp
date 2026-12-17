#pragma once
// F1 menu > Game: pause, frame advance, game speed and restart. Set by the menu, read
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
    // Start the game over from the boot (F1 > Game > Restart): the run stops at the
    // next VBlank wait and main() starts the program again, as for co-op.
    std::atomic<bool> restart{false};
};

GameControl &game_control();

// True while the game should stay parked at the VBlank wait (paused, or the
// menu is open with "pause while open"); consumes frame-advance steps.
[[nodiscard]] bool game_should_pause();

}  // namespace spongebob
