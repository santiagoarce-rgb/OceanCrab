#pragma once
// Levels: the list (story order), loading one from the F1 menu (level select)
// and going back to the last checkpoint (when SpongeBob is stuck). Both use the
// game's own code paths, found in Game.LoadLevel and the death handling of
// CModeMainGame (NOTES.md, 2026-12-14):
//   - The game modes are a linked list: [0x08A825D4] = mode manager, +0x10 first
//     mode, +0x08 next, +0x14 id. Id 7 = CModeMainGame (vtable 0x08A77BC0).
//   - Game.LoadLevel("sl01.xxx"): the name without its extension goes to the
//     session (+0x0C), then the main game's vfunc_04 (fade out; layer status
//     +0x10 = 128, leaving) and mode+0x358 = 7 (the mode that follows: the main
//     game again, which loads the session's level; it is 7 while playing too).
//     Game.SetNextLevelSpawn writes the spawn point's name to session+0x6C.
//   - mode+0x344 is the death sequence: 0 playing, 1 waiting after a death
//     (+0x340 timer; then a life is taken), 2 fade out and reload the last
//     checkpoint (CCheckPointData at mode+0x34C, 0x08817498), back to 0.
// Online co-op: both computers must do it at the same tick, so these run from
// cheat events (spongebob_cheats.hpp), never directly from the menu.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <filesystem>
#include <span>
#include <string>

namespace spongebob {

struct LevelInfo {
    const char *code;   // session name: "hub", "sl07"...
    const char *title;  // the game's own name for it (strdb_en.pkg, NAM_*)
    int number;         // story order (the level select's, Act 1-3), 0 = the hub, kUnusedLevel = cut content
};
inline constexpr int kUnusedLevel = -1;
[[nodiscard]] std::span<const LevelInfo> level_list() noexcept;
inline constexpr int kStoryLevelCount = 12;
// Null if `code` is not in the list.
[[nodiscard]] const LevelInfo *level_info(const std::string &code) noexcept;

// CModeMainGame, or 0 when not in a level (menus, credits...).
[[nodiscard]] std::uint32_t level_main_game(psprecomp::GuestMemory &mem) noexcept;

// Whether the player is in a level and neither dying nor loading.
[[nodiscard]] bool level_can_change(psprecomp::GuestMemory &mem) noexcept;

// Back to the last checkpoint, as after a death but without losing a life.
bool level_reset_checkpoint(psprecomp::GuestMemory &mem);

// The cut levels predate the "<level>_bms.pkg" packages: the loader opens one,
// takes "<level>.bms" and "<level>.ocs" out of it and stops at "problem reading
// the disc" when it is missing. Their scenery is in "<scene>_scene.bms" of the
// level's own package (same format, version 1), and there is no .ocs at all, so
// this builds the package once per run in a temporary folder: the level's files,
// the .bms under its new name and an empty octree. Objects that name collision
// meshes no package has get a stand-in in a copy of "<level>.pkg". Returns the
// host file to open instead of `guest_path`, or an empty path.
[[nodiscard]] std::filesystem::path level_file_stand_in(const psprecomp::Runtime &rt, const std::string &guest_path);

// Load level_list()[index] from its start, as the game's doors do.
bool level_load(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::size_t index);

}  // namespace spongebob
