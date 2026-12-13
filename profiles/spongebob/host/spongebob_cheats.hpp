#pragma once
// Cheats and testing helpers, toggled from the F1 menu (Cheats tab) and
// hotkeys, applied once per frame by the profile (cheats_tick in
// spongebob_profile.cpp) using the reverse-engineered layouts in game/.

#include <atomic>
#include <cstdint>

namespace spongebob {

struct CheatState {
    // Menu toggles.
    std::atomic<bool> infinite_health{false};
    std::atomic<bool> infinite_lives{false};
    std::atomic<bool> moon_jump_enabled{false};  // jump again in mid-air, as often as wanted (J toggles)
    std::atomic<bool> turbo_enabled{true};       // Tab held = no frame pacing
    std::atomic<std::uint32_t> move_speed_percent{100u};  // scales the player's horizontal movement
    std::atomic<bool> one_hit_kills{false};      // enemies keep 1 health point
    std::atomic<bool> fly{false};                // F6: fly / no-clip (Developer)
    std::atomic<std::uint32_t> fly_speed{8u};    // units per second
    // One-shot edits from the menu (-1 = none).
    std::atomic<std::int64_t> set_lives_request{-1};
    std::atomic<std::int64_t> set_score_request{-1};
    // Teleport (Developer > Player / Entities): x, y, z as float bits.
    std::atomic<bool> teleport_request{false};
    std::atomic<std::uint32_t> teleport_x{0u}, teleport_y{0u}, teleport_z{0u};
    // Co-op: bring one player to the other (F8: player 2 to player 1, F9: player 1 to player 2).
    std::atomic<bool> player2_to_player1_request{false};
    std::atomic<bool> player1_to_player2_request{false};
    // Live key state / one-shot requests (set by the window layer).
    std::atomic<bool> turbo_held{false};
    std::atomic<bool> save_position_request{false};  // F5
    std::atomic<bool> load_position_request{false};  // F7
    // Feedback for the menu.
    std::atomic<bool> position_saved{false};
};

CheatState &cheats();

}  // namespace spongebob
