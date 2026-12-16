#pragma once
// Live view of the game world for the F1 menu tools and cheats: the runtime
// (the menu runs on the guest thread, inside the display HLE, so it may read
// and write guest memory directly) and the list of live enemies, refreshed
// by scanning the heap for CStdEnemyEnt objects (game/spongebob_enemy.hpp).

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <deque>
#include <string>
#include <vector>

namespace spongebob {

// PSPRECOMP_ENGINE_HEAP_BLOCKS: list the engine heap's blocks in use (see spongebob_world.cpp).
void world_dump_heap_blocks(psprecomp::GuestMemory &mem, const char *when);

// Called once per VBlank wait by the profile.
void world_tick(psprecomp::Runtime &rt, std::uint64_t frame);

// The runtime, once the game is running (nullptr before).
[[nodiscard]] psprecomp::Runtime *world_runtime() noexcept;

// Presented frames so far (the profile's frame_present_count).
[[nodiscard]] std::uint64_t world_frame() noexcept;

struct EnemyRef {
    std::uint32_t entity{};   // CStdEnemyEnt*
    std::uint32_t control{};  // CStdEnemyControl* (or a subclass)
    std::uint32_t control_vtable{};
    bool npc{};               // CDummyControl: hub townsfolk, not an enemy
};

// Enemies found by the last scan whose vtable still matches (re-checked on
// every call). The scan runs every 30 frames, or now if `rescan`.
[[nodiscard]] const std::vector<EnemyRef> &world_enemies(bool rescan = false);

// Name of the loaded level ("hub", "sl07" for level 9...): the game session's
// kSessionLevelName, or "" before the session exists.
[[nodiscard]] std::string world_level_name();

// Engine debug log lines ([game] ...), newest last, for the F1 log console.
// Filled while the printf hook is installed (PSPRECOMP_GAME_LOG or
// Diagnostics.CaptureGameLog).
void world_log_line(std::string line);
[[nodiscard]] const std::deque<std::string> &world_log();
void world_log_clear();
[[nodiscard]] bool world_log_capturing() noexcept;
void world_log_set_capturing(bool capturing) noexcept;

}  // namespace spongebob
