#include "spongebob_gamepad.hpp"
#include "spongebob_adhoc.hpp"
#include "spongebob_photo.hpp"
#include "spongebob_keymap.hpp"
#include "display_window.hpp"

#include "ge_gpu_backend.hpp"
#include "spongebob_controls.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_mouse.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_menu.hpp"
#include "spongebob_texture_inspector.hpp"

#include <SDL.h>
#include <SDL_vulkan.h>

#include <algorithm>
#include <filesystem>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace spongebob {
namespace {

SDL_Window *g_window{};
SDL_Renderer *g_renderer{};
SDL_Texture *g_texture{};
// Gamepads in the order they were plugged in ("Controller 1" to "Controller 4" in
// F1 > Settings > Controls > Devices); a pad unplugged leaves its place empty.
SDL_GameController *g_pads[ControlsConfiguration::kMaxControllers]{};
HostInputState g_keyboard_player2{};  // the keyboard, when player 2 has it
std::thread::id g_window_thread{};
bool g_closed{};
bool g_focused{true};
std::uint32_t g_texture_width{};
std::uint32_t g_texture_height{};
std::vector<std::uint8_t> g_pending_frame{};
std::uint32_t g_pending_width{};
std::uint32_t g_pending_height{};
std::atomic<int> g_wheel{0};
std::atomic<std::int32_t> g_mouse_dx{0};
std::atomic<std::int32_t> g_mouse_dy{0};
std::mutex g_sdl_mutex;
// Vulkan window: the GE backend presents to it (blit + menu on the GPU), so no
// frame is read back and uploaded again. g_vulkan_window = made for that;
// g_vulkan_present = the backend took it (otherwise SDL renders as before).
bool g_vulkan_window{};
bool g_vulkan_present{};
bool g_gpu_present_pending{};

constexpr std::uint32_t kPspSelect = 0x000001u;
constexpr std::uint32_t kPspStart = 0x000008u;
constexpr std::uint32_t kPspUp = 0x000010u;
constexpr std::uint32_t kPspRight = 0x000020u;
constexpr std::uint32_t kPspDown = 0x000040u;
constexpr std::uint32_t kPspLeft = 0x000080u;
constexpr std::uint32_t kPspLTrigger = 0x000100u;
constexpr std::uint32_t kPspRTrigger = 0x000200u;
constexpr std::uint32_t kPspTriangle = 0x001000u;
constexpr std::uint32_t kPspCircle = 0x002000u;
constexpr std::uint32_t kPspCross = 0x004000u;
constexpr std::uint32_t kPspSquare = 0x008000u;

bool key_down(SDL_Scancode scancode) noexcept {
    const std::uint8_t *keys = SDL_GetKeyboardState(nullptr);
    return keys != nullptr && keys[scancode] != 0;
}

std::uint8_t stick_to_psp(std::int16_t value, bool invert) noexcept {
    constexpr int kDeadZone = 7849;
    int magnitude = std::abs(static_cast<int>(value));
    if (magnitude <= kDeadZone) return 128u;
    magnitude = (magnitude - kDeadZone) * 32767 / (32767 - kDeadZone);
    int signed_value = value < 0 ? -magnitude : magnitude;
    if (invert) signed_value = -signed_value;
    return static_cast<std::uint8_t>(std::clamp(128 + signed_value * 127 / 32767, 0, 255));
}

void close_pads() noexcept {
    for (SDL_GameController *&pad : g_pads) {
        if (pad != nullptr) SDL_GameControllerClose(pad);
        pad = nullptr;
    }
}

void close_pad(SDL_JoystickID id) noexcept {
    for (SDL_GameController *&pad : g_pads) {
        if (pad == nullptr || SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) != id) continue;
        SDL_GameControllerClose(pad);
        pad = nullptr;
    }
}

void open_pad(int device_index) noexcept {
    if (!SDL_IsGameController(device_index)) return;
    // Headless tests must not react to a controller plugged into this computer.
    const char *const video = SDL_GetCurrentVideoDriver();
    if (video != nullptr && std::string_view(video) == "offscreen") return;
    const SDL_JoystickID id = SDL_JoystickGetDeviceInstanceID(device_index);
    for (SDL_GameController *pad : g_pads)  // SDL also announces pads already open at startup
        if (pad != nullptr && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pad)) == id) return;
    for (SDL_GameController *&pad : g_pads) {
        if (pad != nullptr) continue;
        pad = SDL_GameControllerOpen(device_index);
        if (pad != nullptr && SDL_GameControllerHasSensor(pad, SDL_SENSOR_GYRO) == SDL_TRUE)
            SDL_GameControllerSetSensorEnabled(pad, SDL_SENSOR_GYRO, SDL_TRUE);
        return;
    }
}

// The device a player picked in F1 > Settings > Controls > Devices. Player 2's
// counts only in local co-op.
int chosen_device(int player) noexcept {
    if (player == 2 && coop_status().role != CoopRole::Local) return ControlsConfiguration::kDeviceAuto;
    return spongebob_render_configuration().controls.player_device[player == 1 ? 0 : 1];
}

// Whether player 2 plays with the keyboard (then player 1 has only a gamepad).
bool keyboard_is_player2() noexcept {
    return adhoc_seat() == 0 && chosen_device(2) == ControlsConfiguration::kDeviceKeyboard;
}

// Who plays with what. Alone, player 1 has the first gamepad (and always the
// keyboard). In local co-op player 2 gets the second gamepad or, when there is
// only one, that one, leaving the keyboard to player 1. SwapPads exchanges two.
// A device picked in Devices wins over that; "Auto" players share out the rest.
SDL_GameController *pad_for_player(int player) noexcept {
    const int own = adhoc_seat() == 0 ? chosen_device(player) : ControlsConfiguration::kDeviceAuto;
    if (own == ControlsConfiguration::kDeviceKeyboard) return nullptr;
    if (own > 0) return g_pads[own - 1];
    // The pads left for "Auto": all but the one the other player picked.
    const int other = adhoc_seat() == 0 ? chosen_device(player == 1 ? 2 : 1) : ControlsConfiguration::kDeviceAuto;
    SDL_GameController *free_pads[ControlsConfiguration::kMaxControllers]{};
    int free_count = 0;
    for (int i = 0; i < ControlsConfiguration::kMaxControllers; ++i)
        if (g_pads[i] != nullptr && i + 1 != other) free_pads[free_count++] = g_pads[i];
    SDL_GameController *first = free_pads[0];
    SDL_GameController *second = free_pads[1];
    if (other > 0 || other == ControlsConfiguration::kDeviceKeyboard)
        return first;  // the other player's device is settled: this one takes the first pad left
    if (const int seat = adhoc_seat(); seat != 0) {  // local mini games: a window per player
        if (player != 1) return nullptr;
        if (second == nullptr) return seat == 2 ? first : nullptr;  // one controller: player 1 has the keyboard
        const bool swap = spongebob_render_configuration().coop.swap_pads;
        return (seat == 1) != swap ? first : second;
    }
    if (coop_status().role != CoopRole::Local) return player == 1 ? first : nullptr;
    if (second == nullptr) return player == 2 ? first : nullptr;
    const bool swap = spongebob_render_configuration().coop.swap_pads;
    return (player == 1) != swap ? first : second;
}

// [Gamepad] remapping (spongebob_gamepad.hpp): each PSP button's gamepad button.
std::uint32_t pad_buttons(SDL_GameController *pad) noexcept {
    const GamepadConfiguration &mapping = spongebob_render_configuration().gamepad;
    std::uint32_t buttons = 0u;
    for (std::size_t i = 0; i < kGamepadButtonCount; ++i) {
        const std::int32_t source = mapping.buttons[i];
        bool held = false;
        if (source == -2) held = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 8192;
        else if (source == -3) held = SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 8192;
        else if (source >= 0) held = SDL_GameControllerGetButton(pad, static_cast<SDL_GameControllerButton>(source)) != 0;
        if (held) buttons |= gamepad_psp_button_mask(i);
    }
    return buttons;
}

// Gyro aiming: the controller's turn rate (rad/s) as camera stick axes. At 100 %
// the camera turns as much as the controller (127 = one turn a second).
void add_gyro_camera(SDL_GameController *pad, HostInputState &input) noexcept {
    const GamepadConfiguration &settings = spongebob_render_configuration().gamepad;
    if (!settings.gyro || SDL_GameControllerIsSensorEnabled(pad, SDL_SENSOR_GYRO) == SDL_FALSE) return;
    float rate[3]{};
    if (SDL_GameControllerGetSensorData(pad, SDL_SENSOR_GYRO, rate, 3) != 0) return;
    const float scale = 127.0f / 6.2831853f * static_cast<float>(settings.gyro_speed) / 100.0f;
    const auto dead = [](float v) { return std::abs(v) < 0.03f ? 0.0f : v; };  // sensor noise at rest
    const int x = static_cast<int>(-dead(rate[1]) * scale);  // turning the controller left turns the camera left
    int y = static_cast<int>(dead(rate[0]) * scale);
    if (settings.gyro_invert_y) y = -y;
    input.camera_x = std::clamp(input.camera_x + x, -127, 127);
    input.camera_y = std::clamp(input.camera_y + y, -127, 127);
}

void toggle_fullscreen() noexcept {
    if (g_window == nullptr) return;
    const bool fullscreen = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    SDL_SetWindowFullscreen(g_window, fullscreen ? 0u : SDL_WINDOW_FULLSCREEN_DESKTOP);
}

// Local mini games: the two windows side by side, each half the screen wide.
std::atomic<int> g_seat_layout{0};

void apply_seat_layout(int seat) noexcept {
    if (g_window == nullptr || seat == 0) return;
    if ((SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) SDL_SetWindowFullscreen(g_window, 0);
    SDL_Rect bounds{};
    const int display = std::max(0, SDL_GetWindowDisplayIndex(g_window));
    if (SDL_GetDisplayUsableBounds(display, &bounds) != 0) return;
    const int width = bounds.w / 2;
    const int height = std::min(bounds.h - 40, width * 272 / 480);
    SDL_SetWindowSize(g_window, width, height);
    SDL_SetWindowPosition(g_window, bounds.x + (seat == 2 ? width : 0), bounds.y + std::max(0, (bounds.h - height) / 2));
    SDL_SetWindowTitle(g_window, seat == 2 ? "Ocean Crab - Player 2 (mini games)" : "Ocean Crab - Player 1 (mini games)");
}

void pump_events() noexcept {
    if (const int seat = g_seat_layout.exchange(0); seat != 0) apply_seat_layout(seat);
    SDL_Event event;
    while (SDL_PollEvent(&event) == 1) {
        menu_handle_event(event);
        if (event.type == SDL_QUIT) g_closed = true;
        else if (event.type == SDL_KEYDOWN && event.key.keysym.scancode == SDL_SCANCODE_F11 &&
                 event.key.repeat == 0)
            toggle_fullscreen();
        else if (event.type == SDL_MOUSEWHEEL)
            g_wheel.fetch_add(event.wheel.y, std::memory_order_relaxed);
        else if (event.type == SDL_MOUSEMOTION) {
            g_mouse_dx.fetch_add(event.motion.xrel, std::memory_order_relaxed);
            g_mouse_dy.fetch_add(event.motion.yrel, std::memory_order_relaxed);
        } else if (event.type == SDL_CONTROLLERDEVICEADDED)
            open_pad(event.cdevice.which);
        else if (event.type == SDL_CONTROLLERDEVICEREMOVED)
            close_pad(event.cdevice.which);
        else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_GAINED)
            g_focused = true;
        else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_FOCUS_LOST)
            g_focused = false;
        else if (event.type == SDL_WINDOWEVENT && event.window.event == SDL_WINDOWEVENT_CLOSE)
            g_closed = true;
    }
}

std::uint32_t unpack_pixel(const std::uint8_t *src, std::uint32_t format) {
    std::uint32_t r = 0u;
    std::uint32_t g = 0u;
    std::uint32_t b = 0u;
    switch (format) {
    case 0u: {
        const std::uint16_t value = static_cast<std::uint16_t>(src[0] | (src[1] << 8));
        r = (value & 0x1Fu) * 255u / 31u;
        g = ((value >> 5u) & 0x3Fu) * 255u / 63u;
        b = ((value >> 11u) & 0x1Fu) * 255u / 31u;
        break;
    }
    case 1u: {
        const std::uint16_t value = static_cast<std::uint16_t>(src[0] | (src[1] << 8));
        r = (value & 0x1Fu) * 255u / 31u;
        g = ((value >> 5u) & 0x1Fu) * 255u / 31u;
        b = ((value >> 10u) & 0x1Fu) * 255u / 31u;
        break;
    }
    case 2u: {
        const std::uint16_t value = static_cast<std::uint16_t>(src[0] | (src[1] << 8));
        r = (value & 0xFu) * 17u;
        g = ((value >> 4u) & 0xFu) * 17u;
        b = ((value >> 8u) & 0xFu) * 17u;
        break;
    }
    default:
        r = src[0];
        g = src[1];
        b = src[2];
        break;
    }
    return r | (g << 8u) | (b << 16u) | 0xFF000000u;
}

std::uint32_t bytes_per_pixel(std::uint32_t format) { return format == 3u ? 4u : 2u; }

void compose_and_present();

// PSPRECOMP_WINDOW_SHOT=<file.bmp>: save the composed window (game + menu)
// once, at the 600th presented window frame (PSPRECOMP_WINDOW_SHOT_AT=<n>
// changes it). Lets headless runs check the F1 menu.
const char *window_shot_now() {
    static int presented = 0;
    static const int shot_at = [] {
        const char *at = std::getenv("PSPRECOMP_WINDOW_SHOT_AT");
        return at != nullptr ? std::atoi(at) : 600;
    }();
    const char *shot = std::getenv("PSPRECOMP_WINDOW_SHOT");
    return shot != nullptr && ++presented == shot_at ? shot : nullptr;
}

void present_vulkan() {
    // Photo mode: this frame goes to a PNG, without the panel.
    const std::string photo = photo_begin_shot();
    const bool menu = menu_build();
    ge_gpu_backend_present_window(menu ? menu_draw_vulkan : nullptr, photo.empty() ? window_shot_now() : photo.c_str());
    if (!photo.empty()) photo_end_shot(std::filesystem::exists(photo));
}

void blit_rgba(const void *pixels, std::uint32_t width, std::uint32_t height, int pitch) {
    if (g_vulkan_present && pixels != nullptr && width != 0u && height != 0u) {
        ge_gpu_backend_window_cpu_frame(static_cast<const std::uint8_t *>(pixels), width, height,
                                        static_cast<std::uint32_t>(pitch));
        texinspect::end_frame();
        present_vulkan();
        return;
    }
    if (g_renderer == nullptr || width == 0u || height == 0u || pixels == nullptr) return;
    if (g_texture == nullptr || g_texture_width != width || g_texture_height != height) {
        if (g_texture != nullptr) SDL_DestroyTexture(g_texture);
        g_texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STREAMING,
                                      static_cast<int>(width), static_cast<int>(height));
        g_texture_width = width;
        g_texture_height = height;
        if (g_texture != nullptr) SDL_SetTextureBlendMode(g_texture, SDL_BLENDMODE_NONE);
        menu_set_game_texture(g_texture);  // applies the live upscale filter
    }
    if (g_texture == nullptr) return;
    SDL_UpdateTexture(g_texture, nullptr, pixels, pitch);
    texinspect::end_frame();
    compose_and_present();
}

// Draw the current game texture (letterboxed) and the menu, then present.
void compose_and_present() {
    if (g_vulkan_present) {
        present_vulkan();
        return;
    }
    if (g_renderer == nullptr) return;
    SDL_RenderClear(g_renderer);
    // Honour Display.AspectRatio / IntegerScale (the image used to be stretched).
    int output_width = 0, output_height = 0;
    SDL_GetRendererOutputSize(g_renderer, &output_width, &output_height);
    const DisplayConfiguration &display = spongebob_render_configuration().display;
    const PresentationRectangle rect = calculate_presentation_rectangle(
        static_cast<std::uint32_t>(std::max(output_width, 0)), static_cast<std::uint32_t>(std::max(output_height, 0)),
        g_texture_width, g_texture_height,
        display.aspect_mode, display.integer_scale);
    const SDL_Rect destination{rect.x, rect.y, rect.width, rect.height};
    if (g_texture != nullptr) SDL_RenderCopy(g_renderer, g_texture, nullptr, rect.width > 0 ? &destination : nullptr);
    menu_render();
    if (const char *shot = window_shot_now()) {
        if (SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, output_width, output_height, 32,
                                                                  SDL_PIXELFORMAT_ARGB8888)) {
            if (SDL_RenderReadPixels(g_renderer, nullptr, SDL_PIXELFORMAT_ARGB8888, surface->pixels,
                                     surface->pitch) == 0)
                SDL_SaveBMP(surface, shot);
            SDL_FreeSurface(surface);
        }
    }
    SDL_RenderPresent(g_renderer);
}

void present_rgba_bytes(const std::uint8_t *pixels, std::uint32_t width, std::uint32_t height) {
    if (pixels == nullptr || width == 0u || height == 0u) return;
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4u;
    // Wayland only shows a window whose buffers are committed on the thread that created it.
    // GE completion runs on a worker thread, so hand the pixels to the window thread.
    if (std::this_thread::get_id() != g_window_thread) {
        g_pending_frame.assign(pixels, pixels + bytes);
        g_pending_width = width;
        g_pending_height = height;
        return;
    }
    blit_rgba(pixels, width, height, static_cast<int>(width * 4u));
}

void present_pending_frame() {
    if (g_pending_frame.empty() || g_pending_width == 0u || g_pending_height == 0u) return;
    blit_rgba(g_pending_frame.data(), g_pending_width, g_pending_height,
              static_cast<int>(g_pending_width * 4u));
    g_pending_frame.clear();
}

}  // namespace

namespace {

// The SDL renderer path: SDL scales the frame and draws the menu.
bool create_sdl_renderer() {
    // An accelerated renderer scales the game's image and draws the menu on the
    // GPU; the software one does both on the CPU, which costs a slow laptop more
    // than the whole game (about 6 ms a frame for a 1080p window on a Ryzen 4800H).
    // On KDE Wayland an accelerated renderer once never showed the window, so
    // there it stays software. PSPRECOMP_SDL_RENDERER=software|accelerated decides.
    const char *forced = std::getenv("PSPRECOMP_SDL_RENDERER");
    const char *desktop = std::getenv("XDG_CURRENT_DESKTOP");
    const bool kde_wayland = desktop != nullptr && std::strstr(desktop, "KDE") != nullptr &&
                             std::getenv("WAYLAND_DISPLAY") != nullptr;
    const bool software = forced != nullptr ? std::strcmp(forced, "software") == 0 : kde_wayland;
    if (!software) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_ACCELERATED);
    if (g_renderer == nullptr) g_renderer = SDL_CreateRenderer(g_window, -1, SDL_RENDERER_SOFTWARE);
    if (g_renderer == nullptr) {
        std::cerr << "[window] SDL_CreateRenderer failed: " << SDL_GetError() << "\n";
        return false;
    }
    SDL_SetRenderDrawColor(g_renderer, 0, 0, 0, 255);
    menu_init(g_window, g_renderer);
    SDL_RenderClear(g_renderer);
    SDL_RenderPresent(g_renderer);
    return true;
}

// Present with Vulkan straight to the window, unless the run is headless
// (offscreen: no surface), dumps frames (they need the readback), or
// PSPRECOMP_PRESENT=sdl asks for the SDL renderer.
bool want_vulkan_window() {
    const char *present = std::getenv("PSPRECOMP_PRESENT");
    if (present != nullptr && std::strcmp(present, "sdl") == 0) return false;
    if (std::getenv("PSPRECOMP_DUMP_FRAME") != nullptr) return false;
    const char *driver = SDL_GetCurrentVideoDriver();
    if (driver == nullptr || std::strcmp(driver, "offscreen") == 0 || std::strcmp(driver, "dummy") == 0) return false;
    return SDL_Vulkan_LoadLibrary(nullptr) == 0;
}

}  // namespace

void display_window_init() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (g_window != nullptr) return;
    g_window_thread = std::this_thread::get_id();
    SDL_SetMainReady();
    // Local mini games: each window reads its own controller, whichever has the focus.
    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        std::cerr << "[window] SDL_Init failed: " << SDL_GetError() << "\n";
        return;
    }
    int scale = 2;
    if (const char *text = std::getenv("SPONGEBOB_WINDOW_SCALE")) {
        const int parsed = std::atoi(text);
        if (parsed >= 1 && parsed <= 8) scale = parsed;
    }
    const bool nearest = spongebob_render_configuration().display.upscale_filter == DisplayUpscaleFilter::Nearest;
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, nearest ? "0" : "1");
    g_vulkan_window = want_vulkan_window();
    g_window = SDL_CreateWindow("Ocean Crab - SpongeBob's Truth or Square (F1: menu)",
                                SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                                480 * scale, 272 * scale,
                                SDL_WINDOW_RESIZABLE | SDL_WINDOW_SHOWN | (g_vulkan_window ? SDL_WINDOW_VULKAN : 0u));
    if (g_window == nullptr) {
        std::cerr << "[window] SDL_CreateWindow failed: " << SDL_GetError() << "\n";
        return;
    }
    if (!g_vulkan_window && !create_sdl_renderer()) return;
    SDL_ShowWindow(g_window);
    if (adhoc_seat() == 2) g_seat_layout = 2;
    else SDL_RaiseWindow(g_window);
    pump_events();
    if (spongebob_render_configuration().display.fullscreen && adhoc_seat() != 2) toggle_fullscreen();
    for (int index = 0; index < SDL_NumJoysticks(); ++index) {
        open_pad(index);
    }
    SDL_RendererInfo info{};
    const char *renderer_name = g_renderer == nullptr ? "vulkan"
                              : SDL_GetRendererInfo(g_renderer, &info) == 0 ? info.name : "unknown";
    std::cerr << "[window] shown " << (480 * scale) << "x" << (272 * scale)
              << " renderer=" << renderer_name << "\n";
    ge_gpu_backend_set_native_window(g_window);
}

void display_window_attach_gpu_backend() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (g_window == nullptr) return;
    ge_gpu_backend_set_native_window(g_window);
    if (!g_vulkan_window || g_vulkan_present || g_renderer != nullptr) return;
    if (ge_gpu_backend_presents_directly() && menu_init_vulkan(g_window)) {
        g_vulkan_present = true;
        std::cerr << "[window] presenting with Vulkan\n";
        return;
    }
    // No swapchain (or no menu on it): SDL renders, as without a Vulkan window.
    ge_gpu_backend_stop_presenting();
    std::cerr << "[window] presenting through SDL\n";
    create_sdl_renderer();
}

void display_window_present_gpu() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (!g_vulkan_present || g_closed) return;
    // Like CPU frames: Wayland wants the window's thread.
    if (std::this_thread::get_id() != g_window_thread) {
        g_gpu_present_pending = true;
        return;
    }
    texinspect::end_frame();
    present_vulkan();
}

bool display_window_profile_key_pressed() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    pump_events();
    static bool was_down = false;
    const bool down = g_window != nullptr && g_focused && key_down(SDL_SCANCODE_P);
    const bool pressed = down && !was_down;
    was_down = down;
    return pressed;
}

bool display_window_closed() { return g_closed || menu_quit_requested(); }

bool display_window_focused() { return g_window == nullptr || g_focused; }
void display_window_seat_layout(int seat) { g_seat_layout = seat; }

void display_window_redraw() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (std::this_thread::get_id() != g_window_thread || g_closed) return;
    present_pending_frame();
    compose_and_present();
    pump_events();
}

void display_window_pump() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    present_pending_frame();
    if (g_gpu_present_pending && std::this_thread::get_id() == g_window_thread) {
        g_gpu_present_pending = false;
        texinspect::end_frame();
        present_vulkan();
    }
    pump_events();
}

void display_window_present(psprecomp::Runtime &runtime, std::uint32_t frame_buffer,
                            std::uint32_t buffer_width, std::uint32_t pixel_format,
                            std::uint32_t width, std::uint32_t height) {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (g_closed || g_window == nullptr) return;
    static auto last_present = std::chrono::steady_clock::time_point{};
    const auto now = std::chrono::steady_clock::now();
    if (now - last_present < std::chrono::milliseconds(33)) return;
    last_present = now;
    if (frame_buffer == 0u || width == 0u || height == 0u || buffer_width == 0u) return;
    const std::uint32_t stride_bytes = buffer_width * bytes_per_pixel(pixel_format);
    const std::size_t total_bytes = static_cast<std::size_t>(stride_bytes) * height;
    const std::uint8_t *source = runtime.memory().raw_pointer(frame_buffer, total_bytes);
    if (source == nullptr) return;
    std::vector<std::uint32_t> pixels(static_cast<std::size_t>(width) * height);
    const std::uint32_t bpp = bytes_per_pixel(pixel_format);
    for (std::uint32_t y = 0; y < height; ++y) {
        const std::uint8_t *row = source + static_cast<std::size_t>(y) * stride_bytes;
        for (std::uint32_t x = 0; x < width; ++x)
            pixels[static_cast<std::size_t>(y) * width + x] =
                unpack_pixel(row + static_cast<std::size_t>(x) * bpp, pixel_format);
    }
    present_rgba_bytes(reinterpret_cast<const std::uint8_t *>(pixels.data()), width, height);
}

void display_window_present_rgba(std::span<const std::byte> rgba, std::uint32_t width,
                                 std::uint32_t height) {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    if (g_window == nullptr || width == 0u || height == 0u) return;
    const std::size_t pixel_count = static_cast<std::size_t>(width) * height;
    if (rgba.size() < pixel_count * 4u) return;
    present_rgba_bytes(reinterpret_cast<const std::uint8_t *>(rgba.data()), width, height);
}

void display_window_shutdown() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    close_pads();
    menu_shutdown();
    ge_gpu_backend_stop_presenting();  // the surface goes before its window
    g_vulkan_present = false;
    if (g_texture != nullptr) {
        SDL_DestroyTexture(g_texture);
        g_texture = nullptr;
    }
    if (g_renderer != nullptr) {
        SDL_DestroyRenderer(g_renderer);
        g_renderer = nullptr;
    }
    if (g_window != nullptr) {
        SDL_DestroyWindow(g_window);
        g_window = nullptr;
    }
    SDL_Quit();
}

HostInputState display_window_input() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    static HostInputState cached{};
    static std::chrono::steady_clock::time_point cached_at{};
    const auto poll_time = std::chrono::steady_clock::now();
    if (cached_at.time_since_epoch().count() != 0 &&
        poll_time - cached_at < std::chrono::milliseconds(4))
        return cached;
    cached_at = poll_time;
    pump_events();

    HostInputState input{};
    const auto publish = [&]() -> HostInputState {
        // Photo mode: the controls drive its camera, and the game gets none.
        if (photo_mode_active()) {
            photo_feed_input(input);
            input = HostInputState{};
        }
        // Off in F1 > Controls: the game sees the right stick at rest.
        if (!spongebob_render_configuration().controls.camera_stick) input.camera_x = input.camera_y = 0;
        spongebob_camera_set_axes(input.camera_x, input.camera_y);
        spongebob_set_host_drive_inputs(input.accelerate, input.brake);
        cached = input;
        return cached;
    };
    const int wheel = g_wheel.exchange(0, std::memory_order_relaxed);
    const std::int32_t mouse_dx = g_mouse_dx.exchange(0, std::memory_order_relaxed);
    const std::int32_t mouse_dy = g_mouse_dy.exchange(0, std::memory_order_relaxed);
    const bool focused = g_window != nullptr && g_focused;
    const bool in_game = spongebob_camera_in_use();
    const bool minimized = g_window != nullptr &&
                           (SDL_GetWindowFlags(g_window) & SDL_WINDOW_MINIMIZED) != 0;
    // While the F1 menu is open the game gets no input and the mouse is free.
    if (menu_open()) {
        if (SDL_GetRelativeMouseMode() == SDL_TRUE) SDL_SetRelativeMouseMode(SDL_FALSE);
        return publish();
    }
    const bool capture = focused && in_game && !minimized && spongebob_camera_hook_enabled();
    if ((SDL_GetRelativeMouseMode() == SDL_TRUE) != capture)
        SDL_SetRelativeMouseMode(capture ? SDL_TRUE : SDL_FALSE);
    const bool driving = spongebob_player_in_vehicle();
    const ControlsConfiguration &controls = spongebob_render_configuration().controls;
    // The keyboard and mouse go to player 1, or to player 2 when Devices says so.
    const bool to_player2 = keyboard_is_player2();
    HostInputState keyboard_player2{};
    HostInputState &keys = to_player2 ? keyboard_player2 : input;
    if (focused) {
        // Keyboard bindings (Settings > Controls, [Keyboard] in the .ini).
        for (std::size_t i = 0u; i < kKeyActionCount; ++i) {
            const auto action = static_cast<KeyAction>(i);
            if (key_action_info(action).psp_button != 0u && key_action_down(action))
                keys.buttons |= key_action_info(action).psp_button;
        }
        const std::uint32_t mouse = SDL_GetMouseState(nullptr, nullptr);
        if ((mouse & SDL_BUTTON_LMASK) != 0) keys.buttons |= kPspCircle;
        if ((mouse & SDL_BUTTON_RMASK) != 0) keys.buttons |= kPspRTrigger;
        if ((mouse & SDL_BUTTON_MMASK) != 0) keys.buttons |= kPspLTrigger;
        if (driving) {
            keys.buttons &= ~(kPspCross | kPspRTrigger);
            if (key_action_down(KeyAction::Cross)) keys.buttons |= kPspRTrigger;
        }
        int move_x = 0;
        int move_y = 0;
        if (key_action_down(KeyAction::MoveLeft)) move_x -= 1;
        if (key_action_down(KeyAction::MoveRight)) move_x += 1;
        if (!driving) {
            if (key_action_down(KeyAction::MoveUp)) move_y -= 1;
            if (key_action_down(KeyAction::MoveDown)) move_y += 1;
        } else {
            if (key_action_down(KeyAction::DpadUp)) move_y -= 1;
            if (key_action_down(KeyAction::DpadDown)) move_y += 1;
        }
        keys.accelerate = key_action_down(KeyAction::MoveUp);
        keys.brake = key_action_down(KeyAction::MoveDown);
        const int reach = key_action_down(KeyAction::Walk) ? 60 : 127;
        keys.analog_x = static_cast<std::uint8_t>(std::clamp(128 + move_x * reach, 0, 255));
        keys.analog_y = static_cast<std::uint8_t>(std::clamp(128 + move_y * reach, 0, 255));
        const int sensitivity = static_cast<int>(controls.mouse_sensitivity);
        const auto camera_response = [sensitivity](std::int32_t delta) {
            const double scaled = std::abs(delta) * (sensitivity / 12.0);
            const double magnitude = 127.0 * scaled / (scaled + 12.0);
            return static_cast<int>(std::lround(delta < 0 ? -magnitude : magnitude));
        };
        keys.camera_x = camera_response(mouse_dx);
        keys.camera_y = camera_response(-mouse_dy);
        if (capture && !to_player2) spongebob_add_mouse_camera_delta(mouse_dx, mouse_dy);
        if (controls.invert_camera_y) keys.camera_y = -keys.camera_y;
    }

    g_keyboard_player2 = keyboard_player2;
    static int wheel_hold = 0;
    static std::uint32_t wheel_button = 0u;
    if (focused && wheel != 0) {
        wheel_button = wheel > 0 ? kPspLeft : kPspRight;
        wheel_hold = 4;
    }
    if (wheel_hold > 0) {
        --wheel_hold;
        input.buttons |= wheel_button;
    }
    SDL_GameController *const pad = pad_for_player(1);
    if ((!focused && adhoc_seat() == 0) || pad == nullptr) return publish();
    input.buttons |= pad_buttons(pad);

    const auto axis = [&](SDL_GameControllerAxis id) {
        return SDL_GameControllerGetAxis(pad, id);
    };
    const std::int16_t left_trigger = axis(SDL_CONTROLLER_AXIS_TRIGGERLEFT);
    const std::int16_t right_trigger = axis(SDL_CONTROLLER_AXIS_TRIGGERRIGHT);
    // The triggers also press L and R, unless a remapped button uses them.
    const auto &mapped = spongebob_render_configuration().gamepad.buttons;
    const bool triggers_free = std::find(mapped.begin(), mapped.end(), -2) == mapped.end() &&
                               std::find(mapped.begin(), mapped.end(), -3) == mapped.end();
    if (!driving && triggers_free) {
        if (left_trigger > 8192) input.buttons |= kPspLTrigger;
        if (right_trigger > 8192) input.buttons |= kPspRTrigger;
    }
    if (right_trigger > 8192) input.accelerate = true;
    if (left_trigger > 8192) input.brake = true;
    const std::uint8_t pad_x = stick_to_psp(axis(SDL_CONTROLLER_AXIS_LEFTX), false);
    const std::uint8_t pad_y = stick_to_psp(axis(SDL_CONTROLLER_AXIS_LEFTY), false);
    if (pad_x != 128u || pad_y != 128u) {
        input.analog_x = pad_x;
        input.analog_y = pad_y;
    }
    // Camera speed is applied here, before the stick enters recordings and online inputs.
    const int speed = static_cast<int>(spongebob_render_configuration().controls.camera_stick_speed);
    const int camera_x = (stick_to_psp(axis(SDL_CONTROLLER_AXIS_RIGHTX), false) - 128) * speed / 100;
    int camera_y = (stick_to_psp(axis(SDL_CONTROLLER_AXIS_RIGHTY), true) - 128) * speed / 100;
    if (controls.invert_camera_y) camera_y = -camera_y;
    if (camera_x != 0 || camera_y != 0) {
        input.camera_x = std::clamp(camera_x, -127, 127);
        input.camera_y = std::clamp(camera_y, -127, 127);
    }
    add_gyro_camera(pad, input);
    return publish();
}

HostInputState display_window_input_player2() {
    std::lock_guard<std::mutex> guard(g_sdl_mutex);
    HostInputState input{};
    if (menu_open() || photo_mode_active() || g_window == nullptr || !g_focused) return input;
    if (keyboard_is_player2()) return g_keyboard_player2;  // filled by display_window_input()
    SDL_GameController *const pad = pad_for_player(2);
    if (pad == nullptr) return input;
    input.buttons = pad_buttons(pad);
    input.analog_x = stick_to_psp(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTX), false);
    input.analog_y = stick_to_psp(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_LEFTY), false);
    // The right stick turns player 2's own camera (split screen).
    const ControlsConfiguration &controls = spongebob_render_configuration().controls;
    if (controls.camera_stick) {
        const int speed = static_cast<int>(controls.camera_stick_speed);
        input.camera_x = std::clamp(
            (stick_to_psp(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTX), false) - 128) * speed / 100, -127, 127);
        int camera_y = (stick_to_psp(SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_RIGHTY), true) - 128) * speed / 100;
        if (controls.invert_camera_y) camera_y = -camera_y;
        input.camera_y = std::clamp(camera_y, -127, 127);
    }
    add_gyro_camera(pad, input);
    return input;
}

void display_window_rumble(int player, std::uint16_t low, std::uint16_t high, std::uint32_t milliseconds) {
    const std::unique_lock<std::mutex> guard(g_sdl_mutex, std::try_to_lock);
    if (!guard.owns_lock()) return;  // the window is busy: skip this one
    if (SDL_GameController *pad = pad_for_player(player); pad != nullptr)
        SDL_GameControllerRumble(pad, low, high, milliseconds);
}

int display_window_held_pad_button() {
    for (SDL_GameController *pad : g_pads) {
        if (pad == nullptr) continue;
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; ++b)
            if (SDL_GameControllerGetButton(pad, static_cast<SDL_GameControllerButton>(b)) != 0) return b;
        if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 16384) return -2;
        if (SDL_GameControllerGetAxis(pad, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 16384) return -3;
    }
    return -1;
}

bool display_window_pad_has_gyro() {
    SDL_GameController *pad = pad_for_player(1);
    return pad != nullptr && SDL_GameControllerHasSensor(pad, SDL_SENSOR_GYRO) == SDL_TRUE;
}

int display_window_gamepad_count() {
    // No lock: the F1 menu asks while it is being drawn, with g_sdl_mutex held.
    return static_cast<int>(std::count_if(std::begin(g_pads), std::end(g_pads),
                                          [](const SDL_GameController *pad) { return pad != nullptr; }));
}

std::string display_window_controller_name(int index) {
    // No lock, like display_window_gamepad_count: asked while the menu is drawn.
    if (index < 0 || index >= ControlsConfiguration::kMaxControllers || g_pads[index] == nullptr) return {};
    const char *name = SDL_GameControllerName(g_pads[index]);
    return name != nullptr && *name != '\0' ? name : "Gamepad";
}

}  // namespace spongebob
