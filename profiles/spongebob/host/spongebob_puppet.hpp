#pragma once
// Co-op puppet: a second, real CSpongeBobEnt: player 2.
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
//  * During its own update the game's input state (CInputMgr) is swapped for
//    puppet_input(), player 2's controls: see spongebob_shared_world.hpp. So it
//    moves, jumps and attacks with the game's own animations.

#include "psprecomp/runtime.hpp"

#include <cstdint>

namespace spongebob {

// What the puppet should do this frame (filled by co-op).
struct PuppetTarget {
    bool active{};              // someone is playing it
    std::uint32_t held_buttons{};  // PSP button mask
    float stick[2]{};           // x right, y forward, -1..1
    std::uint8_t camera[2]{128u, 128u};  // right stick, PSP style (128 = centre, y down): split screen
    bool split_screen{};        // each player has a camera: player 2 may go further away
};

struct PuppetStatus {
    std::uint32_t entity{};     // 0 = none in this level
    bool driving{};
    float distance{};           // to player 1
    std::uint64_t updates{};    // updates run
    std::uint64_t teleports{};
    std::uint64_t hits{};       // health lost so far
    std::uint64_t knockouts{};  // times it lost all its health (it comes back next to player 1)
    bool knocked_out{};         // lying there now
};

// What the puppet's controller should read this frame.
struct PuppetInput {
    float stick_x{}, stick_y{};  // -1..1, y = forward
    std::uint32_t held{};        // PSP button mask
};
// Player 2's right stick (PSP style, 128 = centre), for their own camera.
void puppet_camera_stick(std::uint8_t &rx, std::uint8_t &ry);
[[nodiscard]] PuppetInput puppet_input();

// Once per VBlank wait. `want_puppet`: spawn one at the next level load.
// `caller` is the waiting guest thread's context (host calls run on its stack).
void puppet_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, bool want_puppet, const PuppetTarget &target);

[[nodiscard]] const PuppetStatus &puppet_status();

// Move a CSpongeBobEnt: writes every copy of its position the engine keeps.
void set_entity_position(psprecomp::GuestMemory &mem, std::uint32_t entity, const float xyz[3]);

}  // namespace spongebob
