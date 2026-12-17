#pragma once
// What spongebob_profile.cpp shares with the modules split out of it (for now
// spongebob_cheats.cpp). Not for other code: use the modules' own headers.

#include "psprecomp/guest_memory.hpp"
#include "psprecomp/runtime.hpp"

#include <cstdint>

namespace spongebob {

// Frames presented so far (the same count PSPRECOMP_INPUT_SCRIPT and the dump
// variables use).
[[nodiscard]] std::uint64_t profile_frame_count() noexcept;

// The game's CApplication object (found once by its vtable), or 0.
[[nodiscard]] std::uint32_t profile_find_application(psprecomp::GuestMemory &mem);

// Once per game frame, from the sceDisplayWaitVblank hook: applies both players'
// cheats, then runs difficulty, speedrun, achievements and rumble
// (spongebob_cheats.cpp).
void cheats_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx);

}  // namespace spongebob
