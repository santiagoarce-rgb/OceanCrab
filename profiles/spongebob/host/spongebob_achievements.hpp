#pragma once
// Ocean Crab's own achievements (F1 > Game > Achievements): goals the port
// adds, checked from the game's memory every tick (levels reached, score,
// lives, enemies defeated, the ending) and from Ocean Crab's features (photo
// mode, co-op, the speedrun timer). Unlocked ones are kept in
// <data>/achievements.txt (PSPRECOMP_ACHIEVEMENTS=<file>) with their date; a
// banner shows each new one for a few seconds. They only read memory, so they
// work online too, each computer for its own player's view.

#include <array>
#include <cstdint>

namespace psprecomp {
class GuestMemory;
}

namespace spongebob {

// Every game tick (cheats_tick): the players' entities (0 = none) and the progress block.
void achievements_tick(psprecomp::GuestMemory &memory, const std::array<std::uint32_t, 2> &entity,
                       std::uint32_t progress);

// The speedrun timer started at a level's start (true) or was reset (false).
void achievements_note_speedrun(bool running_from_level_start);

// Whether a banner is up (the menu then draws even when closed).
[[nodiscard]] bool achievements_banner_visible();
void achievements_overlay();

// F1 > Game > Achievements.
void achievements_menu();

}  // namespace spongebob
