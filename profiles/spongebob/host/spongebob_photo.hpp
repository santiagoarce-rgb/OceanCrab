#pragma once
// Photo mode (F2, F1 > Game): a free camera, the HUD hidden, the world frozen,
// filters, and photos saved as PNG.
//
// The camera moves in the renderer, not in the game: ge_renderer.cpp passes
// the GE's view and projection matrices through photo_adjust_view() and
// photo_adjust_projection() as the display lists load them, so guest memory is
// untouched (online co-op stays in lockstep, and the game's own camera is where
// it was when photo mode ends). The movement is relative to the game's camera.
//
// The world freezes with the engine's frame time: CApplication::vfunc_04 asks
// app+0x38C (a timer) for the seconds since the last frame through its vfunc_02,
// stores them at session+0x00 and passes them to every update. While frozen, a
// trampoline in that vtable slot returns 0: everything stands still and the game
// keeps drawing. Online that changes the game, so the freeze travels with each
// player's controls (kCheatFreeze, spongebob_cheats.hpp) and both computers
// apply it at the same tick (photo_set_world_frozen, from cheats_tick).
//
// While photo mode is on the game gets no input from this computer: the sticks
// and buttons drive the camera (photo_feed_input, from the window).

#include "display_window.hpp"
#include "psprecomp/runtime.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>

namespace spongebob {

[[nodiscard]] bool photo_mode_active() noexcept;
// Photos saved since the game started.
[[nodiscard]] std::uint32_t photo_saved_count() noexcept;
void photo_mode_toggle();
// Whether this computer asks to freeze the world (photo mode on, with Freeze).
[[nodiscard]] bool photo_wants_freeze() noexcept;

// The window's input while photo mode is on (the game then gets none).
void photo_feed_input(const HostInputState &input);
// Once per frame: move the camera with the last input (wall-clock time).
void photo_tick();

// Renderer hooks (any thread that parses display lists).
[[nodiscard]] bool photo_hides_hud() noexcept;
// view: the GE's 4x3 view matrix (column-major), just loaded. Moves it to the photo camera.
void photo_adjust_view(std::array<float, 12> &view) noexcept;
// projection: the GE's 4x4 projection (column-major), just loaded. Zooms perspective ones.
void photo_adjust_projection(std::array<float, 16> &projection) noexcept;

// The world freeze (both players' requests, from cheats_tick). `application` is
// the CApplication; the trampoline goes into its timer's vtable the first time.
void photo_set_world_frozen(psprecomp::Runtime &rt, bool frozen, std::uint32_t application);
void photo_install(psprecomp::Runtime &rt);

// The on-screen panel (drawn by the menu while photo mode is on).
void photo_overlay();
// Presentation: the path of a photo to save from this frame ("" for none). While
// a photo is being taken the panel is hidden.
[[nodiscard]] std::string photo_begin_shot();
void photo_end_shot(bool saved);

// Where photos go: PSPRECOMP_PHOTOS, or <data folder>/photos.
[[nodiscard]] std::filesystem::path photo_folder();

// A PNG of 8-bit pixels; bgra = blue first; alpha = keep the fourth byte (RGBA PNG).
// False if the file cannot be written.
bool write_png(const std::filesystem::path &path, const std::uint8_t *pixels, std::uint32_t width,
               std::uint32_t height, std::uint32_t pitch, bool bgra, bool alpha = false);

}  // namespace spongebob
