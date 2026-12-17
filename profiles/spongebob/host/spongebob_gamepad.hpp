#pragma once
// Gamepad options ([Gamepad], F1 > Settings > Controls > Gamepad):
//   - remapping: which gamepad button presses each PSP button
//     ([Gamepad] cross = a, circle = b, ...; SDL's names: a b x y back start
//     leftshoulder rightshoulder lefttrigger righttrigger leftstick rightstick
//     dpup dpdown dpleft dpright misc1 paddle1-4 touchpad, or "none");
//   - rumble when SpongeBob is hurt or loses a life, and a light one when he
//     hits an enemy (Rumble = 0-100);
//   - gyro aiming of the camera on controllers with a gyroscope (DualShock 4,
//     DualSense, Switch Pro...): Gyro = true, GyroSpeed = 10-300.
// Rumble only reads the game's memory, so it works online too.

#include "spongebob_render_config.hpp"

#include <array>
#include <cstdint>
#include <string>

namespace psprecomp {
class GuestMemory;
}

namespace spongebob {

// The PSP buttons that can be remapped, in GamepadConfiguration::buttons order.
inline constexpr std::size_t kGamepadButtonCount = 12u;
[[nodiscard]] const char *gamepad_psp_button_key(std::size_t index) noexcept;   // "cross"
[[nodiscard]] const char *gamepad_psp_button_label(std::size_t index) noexcept; // "Cross"
[[nodiscard]] std::uint32_t gamepad_psp_button_mask(std::size_t index) noexcept;

// One [Gamepad] key (lowercase). False if unknown or out of range.
bool apply_gamepad_key(GamepadConfiguration &settings, const std::string &key, const std::string &value);

// Every game tick (cheats_tick): rumble from the players' health and enemy hits.
void gamepad_tick(psprecomp::GuestMemory &memory, const std::array<std::uint32_t, 2> &entity);

// F1 > Settings > Controls: the gamepad section.
void gamepad_menu();

}  // namespace spongebob
