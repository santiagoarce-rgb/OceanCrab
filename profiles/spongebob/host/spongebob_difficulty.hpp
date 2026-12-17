#pragma once
// Difficulty and assists ([Difficulty], F1 > Game > Difficulty):
//   Damage    easy (every other hit costs nothing), normal, hard (at most 2 of
//             the 4 health points), very hard (1: any hit knocks you out)
//   Enemies   normal, tough (twice the health), very tough (three times)
//   KeepLives a lost life comes back (lives never go down)
// They write the game's memory, so they are off in online co-op (the two
// computers would drift apart); local co-op applies them to both players.

#include "spongebob_render_config.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace psprecomp {
class GuestMemory;
}

namespace spongebob {

// One [Difficulty] key (lowercase). False if unknown or out of range.
bool apply_difficulty_key(DifficultyConfiguration &settings, const std::string &key, const std::string &value);

// Every game tick (cheats_tick): the players' entities (0 = none) and the progress block.
void difficulty_tick(psprecomp::GuestMemory &memory, const std::array<std::uint32_t, 2> &entity, std::uint32_t progress,
                     bool online);

// F1 > Game > Difficulty.
void difficulty_menu();

}  // namespace spongebob
