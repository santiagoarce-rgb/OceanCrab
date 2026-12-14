#pragma once
// Making a one-player engine cope with two players (co-op).
//
// Game code finds "the player" through the session (session+0x124). Two hooks,
// installed by pointing vtable slots at host trampolines while a second player
// (the puppet, spongebob_puppet.hpp) exists:
//  * Per-entity updates (slot 7 and the physics action) of enemies, pickups,
//    traps, and the gadgets (trampolines, geysers, vents, wheels, platforms,
//    bungees, bombs, lasers, electric arcs): while it runs, the session's
//    player is whichever of the two is nearest, so enemies chase and hit
//    either one and both bounce. Lasers and arcs take turns when both are near. While the puppet
//    reads its controls, the game's input state (CInputMgr) is also swapped for puppet_input().
//    Triggers are left alone on purpose: checkpoints, pits and scripted events
//    still belong to player 1.
//  * CCameraStory's update: while it runs, the player's position is shifted so
//    the camera frames the midpoint, and it sits further back the more they
//    are apart. Or, with a split screen, it takes turns following each player.
//
// The trampolines do not nest a host call: they tail-call the original with
// $ra pointing to a second trampoline that undoes the change, so the game may
// still switch threads inside.

#include "psprecomp/runtime.hpp"

#include <cstdint>

namespace spongebob {

// At startup: registers the host trampolines.
void shared_world_install(psprecomp::Runtime &rt);

// Once per VBlank wait. `puppet` = the second player's entity, 0 = none.
// `split_screen`: each player has a camera (local co-op): CCameraStory's
// updates take turns, one frame player 1's view, the next player 2's, each
// kept in its own saved camera state; the window shows each on its half
// (shared_world_split_view). Otherwise one camera frames both (above).
void shared_world_tick(psprecomp::Runtime &rt, std::uint32_t puppet, bool split_screen, std::uint32_t own_view = 0u);
// The view of the frame being presented: 0 a whole frame, 1 player 1's (left
// half), 2 player 2's (right half).
[[nodiscard]] std::uint32_t shared_world_split_view();
// Put the camera(s) back behind their players at the next update: for when a
// level event leaves the story camera stuck (any thread; local co-op only).
void shared_world_reset_camera();

struct SharedWorldStatus {
    std::uint64_t swapped_updates{};  // entity updates run for player 2
    std::uint64_t camera_updates{};   // camera updates shifted to the midpoint
};
[[nodiscard]] const SharedWorldStatus &shared_world_status();

}  // namespace spongebob
