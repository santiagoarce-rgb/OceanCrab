#pragma once
// Right-stick camera: the PSP has one stick, so the game turns its camera only
// with R + stick (and stops Bob meanwhile). The right stick (or the mouse) goes
// into the pad sample's rx/ry bytes, which the game never reads, and travels
// with the left stick through PSPRECOMP_INPUT_RECORD/REPLAY and the online
// co-op inputs. Sensitivity and inversion are applied when the pad is sampled,
// so nothing set on one computer changes the game's memory.
//
// Each CCameraStory update (spongebob_shared_world.cpp's camera hook) then,
// before the game's own update runs: x orbits the eye about the target (the
// heading is the eye position itself, so a turn stays), and y changes the
// camera's elevation angle (+0x1C0), which the game eases back to its default
// on its own, as after R + stick.

#include "psprecomp/guest_memory.hpp"

#include <cstdint>

namespace spongebob {

// Player 1's camera stick from the last pad read (PSP style: 128 = centre, y down).
void camera_stick_set(std::uint8_t rx, std::uint8_t ry);
// Once the stick has moved: the camera hook is installed only from then on, so a
// run that never touches it (old recordings) keeps its timing to the frame.
bool camera_stick_used();
// Turns the camera at `camera` by the stick for `dt` seconds. True if it moved.
bool camera_stick_turn(psprecomp::GuestMemory &mem, std::uint32_t camera, float dt);
// The same with another stick (PSP style), for player 2's camera in split screen.
bool camera_stick_turn(psprecomp::GuestMemory &mem, std::uint32_t camera, float dt, std::uint8_t rx, std::uint8_t ry);

}  // namespace spongebob
