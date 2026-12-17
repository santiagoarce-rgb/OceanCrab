#pragma once
// Speedrun timer ([Speedrun], F1 > Game > Speedrun): an on-screen timer with
// real time and time without loads, a split at every level change and the
// run's end at the ending movie (gameoutro*.bik). It starts when a level
// begins after a reset (New Game, or any level for practice). With
// [Speedrun] LiveSplit = <host:port> (LiveSplit Server, default port 16834) it
// also drives LiveSplit: start, split, reset and the time without loads.
//
// Achievements (spongebob_achievements.hpp) use the same level tracking.

#include <cstdint>
#include <string>

namespace psprecomp {
class GuestMemory;
}

namespace spongebob {

struct SpeedrunConfiguration;

// One [Speedrun] key (lowercase). False if unknown or out of range.
bool apply_speedrun_key(SpeedrunConfiguration &settings, const std::string &key, const std::string &value);

// Every game tick (cheats_tick).
void speedrun_tick(psprecomp::GuestMemory &memory);

// Whether the timer is drawn (the menu then draws even when closed).
[[nodiscard]] bool speedrun_overlay_visible();
void speedrun_overlay();

// F1 > Game > Speedrun.
void speedrun_menu();

}  // namespace spongebob
