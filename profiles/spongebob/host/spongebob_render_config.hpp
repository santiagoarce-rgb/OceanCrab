#pragma once
// Settings: every [Section] of SpongebobNative.ini as a struct, read once at
// start (load_spongebob_render_configuration) and changed live by the F1 menu,
// which writes single keys back with save_spongebob_setting(). Each feature's
// own keys are parsed in its module (apply_*_key) and called from the .cpp.

#include "spongebob_appearance.hpp"

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace spongebob {

enum class DisplayResolutionMode : std::uint8_t {
    PspNative,
    Custom,
    Desktop,
};

enum class DisplayAspectMode : std::uint8_t {
    Preserve,
    Stretch,
};

enum class DisplayUpscaleFilter : std::uint8_t {
    Nearest,
    Bilinear,
};

enum class InternalResolutionMode : std::uint8_t {
    PspNative,
    Scale,
    Custom,
    Desktop,
};

enum class RenderingBackend : std::uint8_t {
    Software,
    DirectX12,
    Vulkan,
};

struct DisplayConfiguration {
    bool enabled{true};
    DisplayResolutionMode resolution_mode{DisplayResolutionMode::PspNative};
    std::uint32_t custom_width{480u};
    std::uint32_t custom_height{272u};
    bool fullscreen{false};
    DisplayAspectMode aspect_mode{DisplayAspectMode::Preserve};
    DisplayUpscaleFilter upscale_filter{DisplayUpscaleFilter::Nearest};
    bool integer_scale{false};
    bool vsync{false};
    float hud_scale{1.0f};
    // 0-100: the PSP screen's pixel grid (480x272 cells) over the picture, when each cell is big enough
    // to show it. Drawn by the Vulkan window (ge_gpu_backend_vulkan.cpp, LcdGrid).
    std::uint32_t lcd_grid{0u};
};

struct PresentationRectangle {
    std::int32_t x{};
    std::int32_t y{};
    std::int32_t width{};
    std::int32_t height{};
};

struct DisplaySurfaceDimensions {
    std::uint32_t width{480u};
    std::uint32_t height{272u};
};

[[nodiscard]] DisplaySurfaceDimensions resolve_display_surface_dimensions(
    const DisplayConfiguration &configuration) noexcept;

[[nodiscard]] PresentationRectangle calculate_presentation_rectangle(
    std::uint32_t client_width, std::uint32_t client_height,
    std::uint32_t source_width, std::uint32_t source_height,
    DisplayAspectMode aspect_mode, bool integer_scale) noexcept;

struct InternalResolutionDimensions {
    std::uint32_t width{480u};
    std::uint32_t height{272u};
};

struct RenderingConfiguration {
    RenderingBackend backend{RenderingBackend::DirectX12};
    InternalResolutionMode internal_resolution_mode{InternalResolutionMode::PspNative};
    std::uint32_t internal_scale{2u};
    std::uint32_t internal_width{960u};
    std::uint32_t internal_height{544u};
    std::uint32_t anisotropic_filtering{1u};
    std::uint32_t draw_distance_scale{1u};  // scenery: the engine's view distance, the far plane and the fog
    std::uint32_t object_distance_scale{0u};  // objects and enemies; 0 = same as the scenery
    std::uint32_t distant_detail{0u};  // 0 full, 1 balanced, 2 low: small far meshes are skipped (draw distance > 1)
    std::uint32_t msaa{1u};  // off by default: it costs a slow GPU a lot at high resolution
    std::uint32_t depth_precision{24u};
    std::uint32_t texture_cache_entries{8192u};
    std::uint32_t texture_cache_mb{256u};
    bool hardware_transform{true};
    bool dx12_ge_color{true};
    bool smaa{false};
    bool experimental_gpu_color_preview{false};
    bool gpu_geometry_debug_colors{false};
    std::uint64_t dump_gpu_frame_vblank{0u};
};

struct SpongebobConfiguration;

// The internal resolution with the widescreen shape: with [Widescreen] on and a fixed
// AspectRatio wider than 16:9 (ultrawide 21:9, 32:9), the PSP and 2x-8x sizes keep
// their height and grow wider, so the extra width is real pixels, not a stretch.
[[nodiscard]] InternalResolutionDimensions resolve_internal_resolution(const SpongebobConfiguration &configuration) noexcept;

[[nodiscard]] InternalResolutionDimensions resolve_internal_resolution(
    const RenderingConfiguration &configuration) noexcept;

struct AudioConfiguration {
    bool enabled{true};
    std::uint32_t volume{100u};        // master, percent (0-400)
    std::uint32_t game_volume{100u};   // game channels (sound effects, music), percent
    std::uint32_t video_volume{100u};  // Bink cutscenes (sceAudioOutput2), percent
    bool mute_when_unfocused{false};
    std::string level_music;  // spongebob_music.hpp: "" each level's own, "shuffle", or a file
    bool diagnostics{true};
    std::uint32_t prebuffer_blocks{6u};
    std::uint32_t recovery_prebuffer_blocks{12u};
};

struct TimingConfiguration {
    std::uint32_t frame_rate{60u};  // >= 60: 60 fps; 30: the engine's own 38.5 fps cap
    bool pause_when_menu_open{false};
    bool realtime_speed_diagnostics{false};
    std::uint64_t realtime_speed_interval_vblanks{120u};
};

struct DiagnosticsConfiguration {
    bool log_to_file{false};
    std::string log_file{"SpongebobNative.log"};
    bool flush_every_line{true};
    bool capture_game_log{false};  // hook the engine's debug printf for the F1 log console (restart)
};

struct WidescreenConfiguration {
    bool enabled{false};
    std::uint32_t aspect_x{0u};
    std::uint32_t aspect_y{0u};
};

inline constexpr float kGameNativeAspectRatio = 16.0f / 9.0f;

// [Gamepad] (spongebob_gamepad.hpp). Buttons hold SDL_GameControllerButton values
// (-1 = none, -2 left trigger, -3 right trigger), in kGamepadButtonCount order:
// cross, circle, square, triangle, L, R, start, select, up, down, left, right.
struct GamepadConfiguration {
    std::array<std::int32_t, 12> buttons{0, 1, 2, 3, 9, 10, 6, 4, 11, 12, 13, 14};
    std::int32_t rumble{60};      // 0-100
    bool gyro{false};
    std::int32_t gyro_speed{100}; // 10-300
    bool gyro_invert_y{false};
};

struct ControlsConfiguration {
    bool camera_stick{true};
    std::uint32_t camera_stick_speed{50u};  // % of the fastest turn (one turn a second)
    std::uint32_t mouse_sensitivity{12u};
    std::uint32_t camera_smoothing{50u};
    bool invert_camera_y{false};
    std::uint32_t ped_camera_up_limit_degrees{45u};
    bool modern_control_scheme{false};
    // [Controls] Player1Device / Player2Device (F1 > Settings > Controls > Devices):
    // kDeviceAuto, kDeviceKeyboard, or a controller (1-4, in the order they were plugged in).
    static constexpr int kDeviceAuto = -1;
    static constexpr int kDeviceKeyboard = 0;
    static constexpr int kMaxControllers = 4;
    int player_device[2]{kDeviceAuto, kDeviceAuto};
    // [Keyboard] action = key[, key]: raw entries, resolved to SDL scancodes by
    // spongebob_keymap.cpp (keys are lowercase action ids).
    std::vector<std::pair<std::string, std::string>> keyboard{};
};

struct CoopConfiguration {
    std::string name{"Player"};
    std::string address{"127.0.0.1"};
    std::uint32_t port{27450u};
    bool local{};      // local co-op: two players on this computer
    bool swap_pads{};  // local co-op: player 1 gets the second gamepad
    // Local co-op: each player gets half the screen and a camera of their own
    // (spongebob_split_screen.hpp); false = one camera framing both.
    bool split_screen{true};
    std::string room_server;  // "" = the one built in, "off" = none (spongebob_rooms.hpp)
};

// [PostProcess]: effects on the finished frame (Vulkan window only;
// ge_gpu_backend_vulkan.cpp, host/vulkan/post.frag). Percent values.
struct PostProcessConfiguration {
    bool enabled{false};
    bool fxaa{false};
    std::int32_t motion_blur{0};       // 0-90
    std::int32_t bloom{0};             // 0-200
    std::int32_t bloom_threshold{60};  // 0-100
    std::int32_t vignette{0};          // 0-100
    std::int32_t saturation{100};      // 0-200
    std::int32_t contrast{100};        // 50-150
    std::int32_t brightness{0};        // -50-50
    std::int32_t gamma{100};           // 50-200
    std::int32_t sharpen{0};           // 0-100
    std::int32_t grain{0};             // 0-100
    std::int32_t scanlines{0};         // 0-100
    std::int32_t chromatic{0};         // 0-100
    std::int32_t warmth{0};            // -100-100
    std::int32_t tint{0};              // 0-100: how much of tint_color
    std::uint32_t tint_color{0x8A0000u};  // RRGGBB
    std::int32_t warp{0};              // 0-100: the picture wobbles
    std::int32_t pulse{0};             // 0-100: the corners darken with a heartbeat
    std::int32_t ambient_occlusion{0}; // 0-100: corners and contacts darken (from the depth buffer)
    std::int32_t light_rays{0};        // 0-100: shafts of light from the surface, blocked by the scenery
    std::string shader;                // a file in the shader folder (spongebob_user_shader.hpp), "" = none
    std::array<std::int32_t, 4> shader_params{50, 50, 50, 50};  // 0-100, oc.params in the shader
};

// [Accessibility] (F1 > Settings > Accessibility, spongebob_accessibility.hpp).
struct AccessibilityConfiguration {
    std::int32_t color_filter{0};            // 0 off, 1 protanopia, 2 deuteranopia, 3 tritanopia
    std::int32_t color_filter_strength{100}; // 0-100
    std::int32_t high_contrast{0};           // 0-100: stronger colors and dark outlines
    bool subtitles{true};                    // spongebob_subtitles.hpp (the player's own files)
    std::int32_t subtitle_size{100};         // 50-250
};

// [Difficulty] (F1 > Game > Difficulty, spongebob_difficulty.hpp).
struct DifficultyConfiguration {
    std::int32_t damage{1};   // 0 easy, 1 normal, 2 hard, 3 very hard
    std::int32_t enemies{0};  // 0 normal, 1 tough, 2 very tough
    bool keep_lives{false};
};

// [Speedrun] (F1 > Game > Speedrun, spongebob_speedrun.hpp).
struct SpeedrunConfiguration {
    bool timer{false};
    bool splits{true};
    std::string livesplit;  // LiveSplit Server "host:port", "" = off
};

// [Mods] (spongebob_texture_pack.hpp).
struct ModsConfiguration {
    bool texture_pack{true};    // use <data>/mods/textures when it has pictures
    bool dump_textures{false};  // write each texture to <data>/mods/dump
};

struct DiscordConfiguration {
    bool rich_presence{true};  // spongebob_discord.hpp
};

struct SpongebobConfiguration {
    ControlsConfiguration controls{};
    DisplayConfiguration display{};
    RenderingConfiguration rendering{};
    AudioConfiguration audio{};
    TimingConfiguration timing{};
    AppearanceConfiguration appearance{};
    DiagnosticsConfiguration diagnostics{};
    WidescreenConfiguration widescreen{};
    CoopConfiguration coop{};
    DiscordConfiguration discord{};
    PostProcessConfiguration post{};
    AccessibilityConfiguration accessibility{};
    DifficultyConfiguration difficulty{};
    SpeedrunConfiguration speedrun{};
    GamepadConfiguration gamepad{};
    ModsConfiguration mods{};
    std::filesystem::path source_path{};
    std::filesystem::path executable_directory{};
    bool initialized{true};
    bool loaded_from_file{false};
    std::vector<std::string> warnings{};
};

[[nodiscard]] SpongebobConfiguration load_spongebob_render_configuration(const std::filesystem::path &path);

void initialize_spongebob_render_configuration(const std::filesystem::path &executable_directory);

[[nodiscard]] const SpongebobConfiguration &spongebob_render_configuration();

// Live settings changes (F1 menu). Mutate the in-memory configuration, then
// persist one key with save_spongebob_setting(), which rewrites only that line
// of the .ini (creating the file, section or key as needed; comments are kept).
[[nodiscard]] SpongebobConfiguration &spongebob_render_configuration_mutable();
// Change one setting in memory as if it were read from the .ini (not saved).
void apply_spongebob_setting(const std::string &section, const std::string &key, const std::string &value);
bool save_spongebob_setting(const std::string &section, const std::string &key,
                            const std::string &value);
[[nodiscard]] const char *display_resolution_mode_name(DisplayResolutionMode mode) noexcept;
[[nodiscard]] const char *display_aspect_mode_name(DisplayAspectMode mode) noexcept;
[[nodiscard]] const char *display_upscale_filter_name(DisplayUpscaleFilter filter) noexcept;
[[nodiscard]] const char *internal_resolution_mode_name(InternalResolutionMode mode) noexcept;
[[nodiscard]] const char *rendering_backend_name(RenderingBackend backend) noexcept;

[[nodiscard]] float resolve_widescreen_aspect_ratio(
    const SpongebobConfiguration &configuration,
    std::uint32_t surface_width, std::uint32_t surface_height) noexcept;

[[nodiscard]] float widescreen_render_stretch() noexcept;

[[nodiscard]] float widescreen_stretch_factor(
    const SpongebobConfiguration &configuration,
    std::uint32_t surface_width, std::uint32_t surface_height) noexcept;

}
