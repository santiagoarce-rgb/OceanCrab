#pragma once
// Fly / no-clip (F1 > Developer, F6): move player 1 and the camera freely,
// through walls, to look around the levels.
//
// While it is on the player's own movement and collision step is skipped
// (spongebob_shared_world.cpp) and the camera's orbit logic is replaced.

#include "psprecomp/runtime.hpp"

#include <cstdint>

namespace spongebob {

// Once per frame: move the player. Stick = fly where the camera looks, Cross /
// Square = up / down, D-pad, R + stick, right stick or mouse = look, Circle = fast.
void fly_tick(psprecomp::GuestMemory &mem, std::uint32_t buttons, std::uint8_t stick_x, std::uint8_t stick_y,
              float dt);

[[nodiscard]] bool fly_active();

// Where the last flight took off (null if there was none).
[[nodiscard]] const float *fly_start();

// Place the gameplay camera behind the player. False if not flying.
[[nodiscard]] bool fly_camera(psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t player);

}  // namespace spongebob
