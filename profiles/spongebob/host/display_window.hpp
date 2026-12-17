#pragma once
// The game's window (SDL2): opening it, reading the keyboard, mouse and gamepads
// into a PSP pad sample each frame (HostInputState), presenting frames and the
// small services other modules need from the window (rumble, fullscreen,
// screenshots). The code is in display_window_sdl.cpp.
#include "psprecomp/runtime.hpp"

#include <cstddef>
#include <cstdint>
#include <span>
#include <string>

namespace spongebob {

void display_window_init();
void display_window_attach_gpu_backend();
[[nodiscard]] bool display_window_profile_key_pressed();
[[nodiscard]] bool display_window_closed();
[[nodiscard]] bool display_window_focused();
// Local mini games: this window takes the left (1) or right (2) half of the screen.
void display_window_seat_layout(int seat);
void display_window_pump();
// Re-show the last game image with the menu on top and handle events (used
// while the game is paused and no new frames arrive).
void display_window_redraw();
void display_window_present(psprecomp::Runtime &runtime, std::uint32_t frame_buffer,
                            std::uint32_t buffer_width, std::uint32_t pixel_format,
                            std::uint32_t width, std::uint32_t height);
// The GE backend presents this frame itself (ge_gpu_backend_presents_directly()).
void display_window_present_gpu();
void display_window_present_rgba(std::span<const std::byte> rgba, std::uint32_t width,
                                 std::uint32_t height);
void display_window_shutdown();

struct HostInputState {
    std::uint32_t buttons{};
    std::uint8_t analog_x{128u};
    std::uint8_t analog_y{128u};
    int camera_x{};
    int camera_y{};
    bool accelerate{};
    bool brake{};
};
[[nodiscard]] HostInputState display_window_input();
// Local co-op: player 2's gamepad (neutral without one, or while F1 is open).
[[nodiscard]] HostInputState display_window_input_player2();
[[nodiscard]] int display_window_gamepad_count();  // game thread only
// Rumble on that player's gamepad (strengths 0-65535); no-op without one or rumble.
void display_window_rumble(int player, std::uint16_t low, std::uint16_t high, std::uint32_t milliseconds);
// The first gamepad button held on any pad (SDL_GameControllerButton, -2/-3 for the
// left/right trigger), or -1. For remapping in the F1 menu (no lock: menu thread).
[[nodiscard]] int display_window_held_pad_button();
// The name of "Controller <index + 1>" (F1 > Settings > Controls > Devices), or ""
// when nothing is plugged in there. Menu thread, no lock.
[[nodiscard]] std::string display_window_controller_name(int index);
// Whether player 1's gamepad has a gyroscope.
[[nodiscard]] bool display_window_pad_has_gyro();

}
