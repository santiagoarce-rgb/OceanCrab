#pragma once
// The cut levels (st01, dkf1, dbb1 and their other builds level1/2/3): on the
// disc, never loaded by the game (NOTES.md, 2026-12-15). They predate several
// formats of the final game, so the loader asks for files they do not have;
// these are made on the host, once per run, in $TMPDIR/oceancrab-cut-levels:
//   - "<level>_bms.pkg": the shipped levels keep their scenery there. Here: all
//     of "<level>.pkg", "<level>_scene.bms" as "<level>.bms", and the world
//     collision as an octree ("<level>.ocs" + ".ocd") built from the level's old
//     collision ("<level>_scene.cms" placing "col_*.cmh" meshes), which the
//     final game no longer reads.
//   - "<level>.pkg": a copy where the old SpongeBob object "sb01_001.ent" is a
//     SpawnPoint named sb_spawn01, plus stand-ins for collision meshes that no
//     package has.
//   - "level_<level>.lua": a minimal level script, in source form (the game's
//     Lua keeps its parser).

#include "psprecomp/runtime.hpp"

#include <filesystem>
#include <string>

namespace spongebob {

// The host file to open instead of `guest_path` (sceIoOpen/getstat), or an empty
// path when it is not one of the cut levels' files.
// Also Incoming!!'s package with the prototype terrain, when that is on, and with
// PSPRECOMP_FILE_OVERRIDE=<folder>, any file found there.
[[nodiscard]] std::filesystem::path cut_level_file(const psprecomp::Runtime &rt, const std::string &guest_path);

// Incoming!! plays on the terrain of its unused "test_terrain" scene (all maps).
// Read when the mini game loads its package. PSPRECOMP_INCOMING_PROTOTYPE=1.
[[nodiscard]] bool incoming_prototype_terrain() noexcept;
void set_incoming_prototype_terrain(bool on) noexcept;

// The next load of `level` (e.g. "sl07") reads <level>bms.pkg, the older scenery
// left on the disc, instead of <level>_bms.pkg; "" turns it off. Any other
// level's scenery turns it off too, so the story loads the final one later.
void set_beta_scenery(const std::string &level);

}  // namespace spongebob
