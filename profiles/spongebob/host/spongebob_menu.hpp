#pragma once
// F1 enhancements menu (Dear ImGui), in the style of the Harbour Masters ports:
// a menu bar over the game image. Settings apply live when possible and are
// saved to the .ini; the rest are marked "restart".

union SDL_Event;
struct SDL_Window;
struct SDL_Renderer;
struct SDL_Texture;

#include <cstdint>

namespace spongebob {

// The menu drawn by SDL_Renderer (menu_render), or with Vulkan in the GE
// backend's swapchain pass when it presents to the window (menu_draw_vulkan).
void menu_init(SDL_Window *window, SDL_Renderer *renderer);
[[nodiscard]] bool menu_init_vulkan(SDL_Window *window);
void menu_shutdown();

// Feed every SDL event. F1 toggles the menu.
void menu_handle_event(const SDL_Event &event);

// Draw the menu (if open) after the game image, before SDL_RenderPresent.
void menu_render();
// Vulkan: build this frame's menu (false: nothing to draw), then record it
// with menu_draw_vulkan(VkCommandBuffer) inside the swapchain pass.
[[nodiscard]] bool menu_build();
void menu_draw_vulkan(void *command_buffer);

// True while the menu is open: the game must not receive keyboard/mouse input.
[[nodiscard]] bool menu_open();

// Set when the user picks Quit in the menu.
[[nodiscard]] bool menu_quit_requested();

// The game texture, so live display options (filter) can be applied to it.
void menu_set_game_texture(SDL_Texture *texture);

// Images for tool windows (ImTextureID values): RGBA8, shown with nearest
// filtering. 0 when it cannot be made.
[[nodiscard]] std::uint64_t menu_texture_create(const std::uint8_t *rgba, std::uint32_t width,
                                                std::uint32_t height);
void menu_texture_destroy(std::uint64_t texture);

}  // namespace spongebob
