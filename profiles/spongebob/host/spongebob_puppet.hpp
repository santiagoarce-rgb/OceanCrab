#pragma once
// Co-op puppet: a second, real CSpongeBobEnt that stands for the remote player.
//
// How it is made (see NOTES.md, session 17):
//  * Spawned the way the level loader spawns the player (0x0880DAE0):
//    0x0880D1BC("sb01.ent", "sb01_002", &out, 1) then out->vfunc_05 (post-load:
//    collision...). The prefab stays cached after sb_main.pkg is unloaded.
//  * Only right after a level load, before the level's first checkpoint save:
//    the checkpoint serializes every entity, so a clone added later makes the
//    next checkpoint load read past the saved data and crash.
//  * The constructor registers itself as the session's player; we put the real
//    player back.
//  * Its embedded CSpongeBobController gets a private vtable whose update slot
//    (vfunc_02, once per frame) is a host trampoline: around the original call
//    the global pad (CPSPController) is swapped for a virtual stick that walks
//    the puppet towards the remote player's position, plus the remote buttons.
//    So it moves, jumps and attacks with the game's own animations.

#include "psprecomp/runtime.hpp"

#include <cstdint>

namespace spongebob {

// What the puppet should do this frame (filled by co-op).
struct PuppetTarget {
    bool active{};              // a remote player is in a level
    float position[3]{};        // remote player position
    std::uint32_t held_buttons{};  // remote PSP button mask
};

struct PuppetStatus {
    std::uint32_t entity{};     // 0 = none in this level
    bool driving{};
    float distance{};           // to the target
    std::uint64_t updates{};    // controller updates run through the trampoline
    std::uint64_t teleports{};
};

// At startup: registers the host trampolines.
void puppet_install(psprecomp::Runtime &rt);

// Once per VBlank wait. `want_puppet`: spawn one at the next level load.
// `caller` is the waiting guest thread's context (host calls run on its stack).
void puppet_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::uint64_t frame,
                 bool want_puppet, const PuppetTarget &target);

[[nodiscard]] const PuppetStatus &puppet_status();

}  // namespace spongebob
