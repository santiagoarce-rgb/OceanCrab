#include "spongebob_savedata.hpp"
#include "spongebob_menu.hpp"
#include "spongebob_accessibility.hpp"
#include "spongebob_subtitles.hpp"
#include "spongebob_cut_levels.hpp"
#include "spongebob_level.hpp"
#include "spongebob_photo.hpp"
#include "spongebob_world.hpp"
#include "spongebob_post_process.hpp"
#include "spongebob_user_shader.hpp"

#include "spongebob_render_config.hpp"
#include "ge_gpu_backend.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_difficulty.hpp"
#include "spongebob_speedrun.hpp"
#include "spongebob_achievements.hpp"
#include "spongebob_gamepad.hpp"
#include "spongebob_texture_pack.hpp"
#include "spongebob_audio_output.hpp"
#include "spongebob_keymap.hpp"
#include "spongebob_game_control.hpp"
#include "spongebob_menu_tools.hpp"
#include "display_window.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_adhoc.hpp"
#include "spongebob_music.hpp"
#include "spongebob_rooms.hpp"
#include "spongebob_shared_world.hpp"
#include "spongebob_discord.hpp"

#include <SDL.h>
#include <imgui.h>
#include <imgui_impl_sdl2.h>
#include <imgui_impl_sdlrenderer2.h>
#include <imgui_impl_vulkan.h>

#include "ge_vulkan_ui.hpp"
#include <unordered_map>

#include <algorithm>
#include <cctype>
#include <array>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>

namespace spongebob {
namespace {

SDL_Window *g_window{};
SDL_Renderer *g_renderer{};
SDL_Texture *g_game_texture{};
bool g_vulkan{};  // ImGui draws with Vulkan in the GE backend's swapchain pass
std::unordered_map<std::uint64_t, GeVulkanUiTexture> g_ui_textures;
bool g_ready{};
bool g_open{};
bool g_quit{};
bool g_ask_restart{};  // open the "Restart the game?" question on the next frame
// Settings > Controls: the slot waiting for a key press (-1 = none).
int g_capture_action = -1;
std::size_t g_capture_slot = 0u;
bool g_controls_drawn = false;  // the panel was visible this frame

// PSPRECOMP_MENU_OPEN=<panel>: that panel is also shown as a window (headless screenshots).
std::string g_debug_panel;


void apply_texture_filter() {
    if (g_game_texture == nullptr) return;
    const bool nearest = spongebob_render_configuration().display.upscale_filter == DisplayUpscaleFilter::Nearest;
    SDL_SetTextureScaleMode(g_game_texture, nearest ? SDL_ScaleModeNearest : SDL_ScaleModeLinear);
}

// A combo over discrete values; returns true when the selection changed.
template <std::size_t N>
bool value_combo(const char *label, std::uint32_t &value, const std::array<std::uint32_t, N> &values,
                 const std::array<const char *, N> &names) {
    std::size_t current = 0u;
    for (std::size_t i = 0u; i < N; ++i)
        if (values[i] == value) current = i;
    bool changed = false;
    if (ImGui::BeginCombo(label, names[current])) {
        for (std::size_t i = 0u; i < N; ++i) {
            if (ImGui::Selectable(names[i], i == current)) {
                changed = values[i] != value;
                value = values[i];
            }
        }
        ImGui::EndCombo();
    }
    return changed;
}

// The game as a PSP showed it: 480x272, sharp pixels with the screen's grid, the engine's own frame rate and
// draw distance, and no effects. Every option stays where the player can change it again.
void apply_original_experience(SpongebobConfiguration &config) {
    RenderingConfiguration &rendering = config.rendering;
    rendering.internal_resolution_mode = InternalResolutionMode::PspNative;
    rendering.internal_scale = 1u;
    rendering.msaa = 1u;
    rendering.anisotropic_filtering = 1u;
    rendering.draw_distance_scale = 1u;
    rendering.object_distance_scale = 0u;
    save_spongebob_setting("Rendering", "InternalResolutionMode", "PSP");
    save_spongebob_setting("Rendering", "InternalScale", "1");
    save_spongebob_setting("Rendering", "MSAA", "1");
    save_spongebob_setting("Rendering", "AnisotropicFiltering", "1");
    save_spongebob_setting("Rendering", "DrawDistance", "1");
    save_spongebob_setting("Rendering", "ObjectDistance", "0");

    DisplayConfiguration &display = config.display;
    display.upscale_filter = DisplayUpscaleFilter::Nearest;
    display.aspect_mode = DisplayAspectMode::Preserve;
    display.integer_scale = true;
    display.lcd_grid = 50u;
    apply_texture_filter();
    save_spongebob_setting("Display", "UpscaleFilter", "Nearest");
    save_spongebob_setting("Display", "AspectRatio", "Preserve");
    save_spongebob_setting("Display", "IntegerScale", "true");
    save_spongebob_setting("Display", "LcdGrid", "50");

    config.post = PostProcessConfiguration{};  // no effects, no custom shader
    post_process_save(config.post);

    config.timing.frame_rate = 30u;  // the engine's own cap, 38.5 fps
    save_spongebob_setting("Timing", "FrameRate", "30");
}

void graphics_menu() {
    SpongebobConfiguration &config = spongebob_render_configuration_mutable();
    DisplayConfiguration &display = config.display;
    RenderingConfiguration &rendering = config.rendering;

    ImGui::SeparatorText("Original experience");
    ImGui::TextWrapped("Play it as the PSP showed it: 480x272 with sharp pixels and the screen's grid, the original "
                       "38.5 fps and draw distance, no effects.");
    if (ImGui::Button("Use the original experience")) apply_original_experience(config);

    ImGui::SeparatorText("Rendering");
    if (!ge_gpu_backend_device_name().empty()) ImGui::TextDisabled("GPU: %s", ge_gpu_backend_device_name().c_str());
    // Internal resolution: PSP native or an integer multiple of 480x272.
    std::uint32_t scale = rendering.internal_resolution_mode == InternalResolutionMode::Scale
                              ? rendering.internal_scale : 1u;
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Internal resolution", scale, std::array<std::uint32_t, 6>{1u, 2u, 3u, 4u, 5u, 6u},
                    std::array<const char *, 6>{"1x  PSP (480x272)", "2x  (960x544)", "3x  (1440x816)",
                                                "4x  (1920x1088)", "5x  (2400x1360)", "6x  (2880x1632)"})) {
        rendering.internal_resolution_mode = scale == 1u ? InternalResolutionMode::PspNative
                                                         : InternalResolutionMode::Scale;
        rendering.internal_scale = scale;
        save_spongebob_setting("Rendering", "InternalResolutionMode", scale == 1u ? "PSP" : "Scale");
        save_spongebob_setting("Rendering", "InternalScale", std::to_string(scale));
    }
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Anti-aliasing (MSAA)", rendering.msaa, std::array<std::uint32_t, 4>{1u, 2u, 4u, 8u},
                    std::array<const char *, 4>{"Off", "2x", "4x", "8x"}))
        save_spongebob_setting("Rendering", "MSAA", std::to_string(rendering.msaa));
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Anisotropic filtering", rendering.anisotropic_filtering,
                    std::array<std::uint32_t, 5>{1u, 2u, 4u, 8u, 16u},
                    std::array<const char *, 5>{"Off", "2x", "4x", "8x", "16x"}))
        save_spongebob_setting("Rendering", "AnisotropicFiltering",
                               std::to_string(rendering.anisotropic_filtering));

    ImGui::SeparatorText("Draw distance");
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Scenery", rendering.draw_distance_scale,
                    std::array<std::uint32_t, 7>{1u, 2u, 4u, 8u, 16u, 32u, 64u},
                    std::array<const char *, 7>{"1x  (original)", "2x", "4x", "8x", "16x", "32x", "64x  (whole level)"}))
        save_spongebob_setting("Rendering", "DrawDistance", std::to_string(rendering.draw_distance_scale));
    ImGui::SameLine();
    ImGui::TextDisabled("(live)");
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetTooltip("How far the level itself is drawn. Online, the host's settings apply.");
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Objects", rendering.object_distance_scale,
                    std::array<std::uint32_t, 8>{0u, 1u, 2u, 4u, 8u, 16u, 32u, 64u},
                    std::array<const char *, 8>{"Same as scenery", "1x  (original)", "2x", "4x", "8x", "16x", "32x", "64x"}))
        save_spongebob_setting("Rendering", "ObjectDistance", std::to_string(rendering.object_distance_scale));
    ImGui::SameLine();
    ImGui::TextDisabled("(live)");
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetTooltip("How far objects, pickups and enemies are drawn.");
    ImGui::SetNextItemWidth(200.0f);
    if (value_combo("Distant detail", rendering.distant_detail, std::array<std::uint32_t, 3>{0u, 1u, 2u},
                    std::array<const char *, 3>{"Full", "Balanced", "Low"}))
        save_spongebob_setting("Rendering", "DistantDetail",
                               rendering.distant_detail == 0u ? "full" : rendering.distant_detail == 1u ? "balanced" : "low");
    ImGui::SameLine();
    ImGui::TextDisabled("(live)");
    if (ImGui::IsItemHovered() || ImGui::IsItemActive())
        ImGui::SetTooltip("Past the original distance, leave out the smallest far pieces.\n"
                          "Lower it on a slower graphics card or processor.");

    ImGui::SeparatorText("Screen");
    {
        // Widescreen shape ([Widescreen]): the original 16:9, or an ultrawide monitor's.
        WidescreenConfiguration &wide = config.widescreen;
        // 32:9 is left out: the game drops scenery past about 1.4x its 16:9 view, so the
        // sides would be empty (spongebob_profile.cpp, widen_for_ultrawide). The .ini takes any shape.
        static constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 3> kShapes{
            {{16u, 9u}, {64u, 27u}, {43u, 18u}}};
        static constexpr std::array<const char *, 4> kNames{"16:9  (original)", "21:9  (2560x1080)",
                                                            "21:9  (3440x1440)", "Custom"};
        int shape = 3;
        if (!wide.enabled) shape = 0;
        for (std::size_t i = 1; i < kShapes.size(); ++i)
            if (wide.enabled && wide.aspect_x == kShapes[i].first && wide.aspect_y == kShapes[i].second)
                shape = static_cast<int>(i);
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::BeginCombo("Screen shape", kNames[static_cast<std::size_t>(shape)])) {
            for (int i = 0; i < static_cast<int>(kShapes.size()); ++i) {
                if (ImGui::Selectable(kNames[static_cast<std::size_t>(i)], i == shape)) {
                    wide.enabled = i != 0;
                    wide.aspect_x = i == 0 ? 0u : kShapes[static_cast<std::size_t>(i)].first;
                    wide.aspect_y = i == 0 ? 0u : kShapes[static_cast<std::size_t>(i)].second;
                    save_spongebob_setting("Widescreen", "Enabled", wide.enabled ? "true" : "false");
                    save_spongebob_setting("Widescreen", "AspectRatio",
                                           i == 0 ? "auto" : std::to_string(wide.aspect_x) + ":" +
                                                                 std::to_string(wide.aspect_y));
                }
            }
            ImGui::EndCombo();
        }
        ImGui::SetItemTooltip("For ultrawide monitors: the game shows more to the sides instead of\n"
                              "black bars (more pixels, not a stretch), and the HUD keeps its shape.\n"
                              "The game leaves out scenery past 21:9, so wider screens are not offered.");
    }
    bool smooth = display.upscale_filter == DisplayUpscaleFilter::Bilinear;
    if (ImGui::Checkbox("Smooth scaling (bilinear)", &smooth)) {
        display.upscale_filter = smooth ? DisplayUpscaleFilter::Bilinear : DisplayUpscaleFilter::Nearest;
        apply_texture_filter();
        save_spongebob_setting("Display", "UpscaleFilter", smooth ? "Bilinear" : "Nearest");
    }
    bool keep_aspect = display.aspect_mode == DisplayAspectMode::Preserve;
    if (ImGui::Checkbox("Keep aspect ratio", &keep_aspect)) {
        display.aspect_mode = keep_aspect ? DisplayAspectMode::Preserve : DisplayAspectMode::Stretch;
        save_spongebob_setting("Display", "AspectRatio", keep_aspect ? "Preserve" : "Stretch");
    }
    ImGui::BeginDisabled(!keep_aspect);
    if (ImGui::Checkbox("Integer scaling", &display.integer_scale))
        save_spongebob_setting("Display", "IntegerScale", display.integer_scale ? "true" : "false");
    ImGui::EndDisabled();
    int lcd = static_cast<int>(display.lcd_grid);
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("PSP screen grid", &lcd, 0, 100, lcd == 0 ? "Off" : "%d%%"))
        display.lcd_grid = static_cast<std::uint32_t>(lcd);
    if (ImGui::IsItemDeactivatedAfterEdit()) save_spongebob_setting("Display", "LcdGrid", std::to_string(display.lcd_grid));
    ImGui::SetItemTooltip("The pixels of the PSP's screen, each with its dark rim and color stripes.\n"
                          "Shows when the window is at least twice the PSP's size (best with integer scaling).");
    if (!ge_gpu_backend_presents_directly() && display.lcd_grid != 0u) {
        ImGui::SameLine();
        ImGui::TextDisabled("(Vulkan window only)");
    }
    bool fullscreen = (SDL_GetWindowFlags(g_window) & SDL_WINDOW_FULLSCREEN_DESKTOP) != 0;
    if (ImGui::Checkbox("Fullscreen (F11)", &fullscreen)) {
        SDL_SetWindowFullscreen(g_window, fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0u);
        display.fullscreen = fullscreen;
        save_spongebob_setting("Display", "Fullscreen", fullscreen ? "true" : "false");
    }

    texture_pack_menu();
    ImGui::SeparatorText("Post-processing");
    if (!ge_gpu_backend_presents_directly())
        ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Needs the Vulkan window (not PSPRECOMP_PRESENT=sdl).");
    post_process_editor(config.post, true);
    ImGui::Spacing();
    user_shader_editor();

}

// A percent slider saved to the .ini on release.
bool percent_slider(const char *label, std::uint32_t &value, std::uint32_t max, const char *section,
                    const char *key) {
    int v = static_cast<int>(value);
    ImGui::SetNextItemWidth(200.0f);
    const bool changed = ImGui::SliderInt(label, &v, 0, static_cast<int>(max), "%d%%");
    if (changed) value = static_cast<std::uint32_t>(v);
    if (ImGui::IsItemDeactivatedAfterEdit()) save_spongebob_setting(section, key, std::to_string(value));
    return changed;
}

void audio_menu() {
    AudioConfiguration &audio = spongebob_render_configuration_mutable().audio;
    if (!audio_output_enabled()) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "Audio output is off (PSPRECOMP_AUDIO=0).");
    percent_slider("Master volume", audio.volume, 200u, "Audio", "Volume");
    percent_slider("Game (music, effects)", audio.game_volume, 200u, "Audio", "GameVolume");
    percent_slider("Cutscenes (videos)", audio.video_volume, 200u, "Audio", "VideoVolume");
    if (ImGui::Checkbox("Mute when the window is in the background", &audio.mute_when_unfocused))
        save_spongebob_setting("Audio", "MuteWhenUnfocused", audio.mute_when_unfocused ? "true" : "false");
    ImGui::TextDisabled("Changes are heard after a short delay (queued audio).");

    ImGui::SeparatorText("Level music");
    static const std::vector<std::string> no_tracks;
    psprecomp::Runtime *const music_rt = world_runtime();
    const auto &tracks = music_rt != nullptr ? level_music_tracks(*music_rt) : no_tracks;
    const auto label = [](const std::string &choice) {
        if (choice.empty()) return std::string("Each level's own");
        if (choice == "shuffle") return std::string("Shuffle (another at each level)");
        return level_music_title(choice);
    };
    ImGui::BeginDisabled(coop_online());
    ImGui::SetNextItemWidth(320.0f);
    if (ImGui::BeginCombo("Music in the levels", label(audio.level_music).c_str())) {
        std::vector<std::string> choices{"", "shuffle"};
        choices.insert(choices.end(), tracks.begin(), tracks.end());
        for (const std::string &choice : choices)
            if (ImGui::Selectable(label(choice).c_str(), choice == audio.level_music)) {
                audio.level_music = choice;
                save_spongebob_setting("Audio", "LevelMusic", choice);
            }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    if (coop_online()) ImGui::TextDisabled("Online co-op plays each level's own music (both games must match).");
    else ImGui::TextDisabled("Starts with the next level or checkpoint (F3).");
    if (const std::string playing = level_music_playing(); !playing.empty())
        ImGui::TextDisabled("Playing: %s", level_music_title(playing).c_str());
}

// Settings > Controls > Devices: what each player plays with ([Controls] Player1Device,
// Player2Device). Controllers are numbered in the order they were plugged in.
void devices_section(ControlsConfiguration &controls) {
    ImGui::SeparatorText("Devices");
    const auto device_label = [](int device) -> std::string {
        if (device == ControlsConfiguration::kDeviceAuto) return "Automatic";
        if (device == ControlsConfiguration::kDeviceKeyboard) return "Keyboard and mouse";
        const std::string name = display_window_controller_name(device - 1);
        return "Controller " + std::to_string(device) + (name.empty() ? "  (not connected)" : "  (" + name + ")");
    };
    const auto device_key = [](int device) -> std::string {
        if (device == ControlsConfiguration::kDeviceAuto) return "auto";
        if (device == ControlsConfiguration::kDeviceKeyboard) return "keyboard";
        return "controller" + std::to_string(device);
    };
    for (int player = 0; player < 2; ++player) {
        int &device = controls.player_device[player];
        const char *label = player == 0 ? "Player 1" : "Player 2 (local co-op)";
        ImGui::SetNextItemWidth(320.0f);
        if (ImGui::BeginCombo(label, device_label(device).c_str())) {
            for (int option = ControlsConfiguration::kDeviceAuto; option <= ControlsConfiguration::kMaxControllers; ++option) {
                // Player 1 always has the keyboard unless player 2 takes it.
                if (player == 0 && option == ControlsConfiguration::kDeviceKeyboard) {
                    if (ImGui::Selectable("Keyboard and mouse only", device == option)) {
                        device = option;
                        save_spongebob_setting("Controls", "Player1Device", "keyboard");
                    }
                    continue;
                }
                if (ImGui::Selectable(device_label(option).c_str(), device == option)) {
                    device = option;
                    save_spongebob_setting("Controls", player == 0 ? "Player1Device" : "Player2Device",
                                           device_key(option));
                }
            }
            ImGui::EndCombo();
        }
    }
    if (controls.player_device[0] > 0 && controls.player_device[0] == controls.player_device[1])
        ImGui::TextColored(ImVec4(1.f, 0.7f, 0.3f, 1.f), "Both players have the same controller.");
    if (controls.player_device[1] == ControlsConfiguration::kDeviceKeyboard &&
        controls.player_device[0] == ControlsConfiguration::kDeviceKeyboard)
        ImGui::TextColored(ImVec4(1.f, 0.7f, 0.3f, 1.f), "Player 2 has the keyboard: pick a controller for player 1.");
    ImGui::TextDisabled("Automatic: player 1 has the keyboard and the first controller; in co-op player 2\n"
                        "has the second one. With player 2 on the keyboard, player 1 plays with a controller.");
}

void controls_menu() {
    g_controls_drawn = true;
    ControlsConfiguration &controls = spongebob_render_configuration_mutable().controls;
    const auto save_bool = [](const char *key, bool value) {
        save_spongebob_setting("Controls", key, value ? "true" : "false");
    };
    devices_section(controls);
    ImGui::SeparatorText("Camera");
    if (ImGui::Checkbox("Right stick / mouse turns the camera", &controls.camera_stick)) save_bool("CameraStick", controls.camera_stick);
    ImGui::BeginDisabled(!controls.camera_stick);
    int stick_speed = static_cast<int>(controls.camera_stick_speed);
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Right stick speed", &stick_speed, 10, 100, "%d%%"))
        controls.camera_stick_speed = static_cast<std::uint32_t>(stick_speed);
    if (ImGui::IsItemDeactivatedAfterEdit())
        save_spongebob_setting("Controls", "CameraStickSpeed", std::to_string(controls.camera_stick_speed));
    int sensitivity = static_cast<int>(controls.mouse_sensitivity);
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Mouse sensitivity", &sensitivity, 1, 100)) controls.mouse_sensitivity = static_cast<std::uint32_t>(sensitivity);
    if (ImGui::IsItemDeactivatedAfterEdit()) save_spongebob_setting("Controls", "MouseSensitivity", std::to_string(controls.mouse_sensitivity));
    percent_slider("Camera smoothing", controls.camera_smoothing, 100u, "Controls", "CameraSmoothing");
    ImGui::SameLine();
    ImGui::TextDisabled("(100%% = off)");
    if (ImGui::Checkbox("Invert camera Y", &controls.invert_camera_y)) save_bool("InvertCameraY", controls.invert_camera_y);
    ImGui::EndDisabled();

    gamepad_menu();
    ImGui::SeparatorText("Keyboard");
    ImGui::TextDisabled("Click a key to rebind it; Esc cancels, Backspace clears.");
    ImGui::TextDisabled("Mouse: left = Circle, right = R, middle = L, wheel = D-pad left/right.");
    if (ImGui::BeginTable("keys", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        for (std::size_t i = 0u; i < kKeyActionCount; ++i) {
            const auto action = static_cast<KeyAction>(i);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(key_action_info(action).label);
            for (std::size_t slot = 0u; slot < kKeysPerAction; ++slot) {
                ImGui::TableNextColumn();
                const SDL_Scancode code = key_binding(action)[slot];
                const bool waiting = g_capture_action == static_cast<int>(i) && g_capture_slot == slot;
                std::string text = waiting ? "Press a key..." : (code == SDL_SCANCODE_UNKNOWN ? "-" : SDL_GetScancodeName(code));
                text += "##" + std::to_string(i) + "_" + std::to_string(slot);
                if (ImGui::Button(text.c_str(), ImVec2(130.0f, 0.0f))) {
                    g_capture_action = static_cast<int>(i);
                    g_capture_slot = slot;
                }
                if (!waiting && key_reserved_by_host(code)) {
                    ImGui::SameLine();
                    ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.3f, 1.0f), "!");
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Also used by the host (F1/F5/F6/F7/F11/J/Tab)");
                }
            }
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset keyboard to defaults")) reset_key_bindings();
    ImGui::TextDisabled("Gamepads use the standard layout (A = Cross, B = Circle, ...).");
}

// After an action that changes the game: get out of the way, unless paused with the menu.
void close_menu_after_action() { g_open = false; }

// Level select and back to the last checkpoint (spongebob_level.hpp). They go
// through cheat events so that online both computers do it at the same tick.
void levels_section() {
    ImGui::SeparatorText("Levels");
    psprecomp::Runtime *rt = world_runtime();
    const bool ready = rt != nullptr && level_can_change(rt->memory());
    const std::string code = world_level_name();
    const LevelInfo *here = level_info(code);
    if (code.empty() || !ready) ImGui::TextDisabled("Available in a level, while SpongeBob is playing.");
    else ImGui::Text("Now: %s", here != nullptr ? here->title : code.c_str());
    ImGui::BeginDisabled(!ready);
    if (ImGui::Button("Back to the last checkpoint (F3)")) cheats().reset_checkpoint_request = true;
    ImGui::SetItemTooltip("For when SpongeBob gets stuck. No life is lost.%s",
                          coop_status().phase == CoopPhase::Playing ? " Both players go back." : "");
    if (ImGui::TreeNode("Level select")) {
        ImGui::TextDisabled("Starts the level from its beginning. Progress is kept as the game saves it.");
        if (ImGui::BeginTable("levels", 3, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
            const auto levels = level_list();
            for (std::size_t i = 0u; i < levels.size(); ++i) {
                if (levels[i].number == kUnusedLevel && (i == 0u || levels[i - 1u].number != kUnusedLevel)) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TableNextColumn();
                    ImGui::SeparatorText("Unused levels (cut content)");
                    ImGui::SetItemTooltip("Left on the disc but never loaded by the game: no script, enemies or\n"
                                          "goals, and they may not load at all.");
                }
                const bool mini_games = levels[i].number == kMiniGames;
                if (levels[i].number == kBetaScenery && (i == 0u || levels[i - 1u].number != kBetaScenery)) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TableNextColumn();
                    ImGui::SeparatorText("Beta scenery");
                    ImGui::SetItemTooltip("A story level with an older build of its scenery, left on the disc:\n"
                                          "the final level's enemies and goals in the old world.");
                }
                if (mini_games) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TableNextColumn();
                    ImGui::SeparatorText("Mini games");
                }
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                if (levels[i].number > 0) ImGui::Text("%d", levels[i].number);
                else if (levels[i].number == kUnusedLevel) ImGui::TextDisabled("cut");
                else if (mini_games) ImGui::TextDisabled("mini");
                else if (levels[i].number == kBetaScenery) ImGui::TextDisabled("beta");
                else ImGui::TextDisabled("hub");
                ImGui::TableNextColumn();
                ImGui::TextUnformatted(levels[i].title);
                ImGui::TableNextColumn();
                ImGui::PushID(static_cast<int>(i));
                // Co-op makes player 2 in the main game: the mini games have their own players.
                const bool coop = coop_status().phase == CoopPhase::Playing;
                ImGui::BeginDisabled(mini_games && coop);
                if (ImGui::SmallButton(here == &levels[i] ? "Restart" : "Go")) {
                    cheats().load_level_request = static_cast<std::int64_t>(i);
                    close_menu_after_action();
                }
                ImGui::EndDisabled();
                if (mini_games)
                    ImGui::SetItemTooltip(coop ? "Not during co-op." : "Check Please!, Collide & Conch-er and Incoming!!, as from the\n"
                                                                     "main menu. Back there with Circle; Story Mode returns to the game.");
                ImGui::PopID();
                if (mini_games) {
                    ImGui::TableNextRow();
                    ImGui::TableNextColumn();
                    ImGui::TextDisabled("cut");
                    ImGui::TableNextColumn();
                    bool prototype = incoming_prototype_terrain();
                    ImGui::BeginDisabled(coop);
                    if (ImGui::Checkbox("Incoming!!: prototype terrain", &prototype)) set_incoming_prototype_terrain(prototype);
                    ImGui::EndDisabled();
                    ImGui::SetItemTooltip("The grey rock of Incoming!!'s unused test scene (test_terrain), on every\n"
                                          "map. Takes effect the next time Incoming!! loads.");
                }
            }
            ImGui::EndTable();
        }
        ImGui::TreePop();
    }
    ImGui::EndDisabled();
}

void restart_button(bool menu_item);  // below, next to the menu bar

void game_menu() {
    GameControl &g = game_control();
    const auto toggle = [](const char *label, std::atomic<bool> &flag) {
        bool value = flag.load();
        const bool changed = ImGui::Checkbox(label, &value);
        if (changed) flag.store(value);
        return changed;
    };
    levels_section();
    difficulty_menu();
    speedrun_menu();
    achievements_menu();
    ImGui::SeparatorText("Photo mode");
    if (ImGui::Button(photo_mode_active() ? "Leave photo mode (F2)" : "Photo mode (F2)")) {
        photo_mode_toggle();
        if (photo_mode_active()) close_menu_after_action();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Photos go to %s", photo_folder().string().c_str());
    ImGui::SeparatorText("Saved games");
    if (memory_stick_root().empty())
        ImGui::TextDisabled("No Memory Stick: this run does not save.");
    else
        ImGui::TextUnformatted((memory_stick_root() / "PSP" / "SAVEDATA").string().c_str());
    ImGui::SeparatorText("Restart");
    restart_button(false);
    ImGui::SeparatorText("Pause");
    toggle("Paused", g.paused);
    ImGui::SameLine();
    ImGui::BeginDisabled(!g.paused.load() && !(g.pause_with_menu.load() && g_open));
    if (ImGui::Button("Advance 1 frame")) g.advance_frames += 1u;
    ImGui::SameLine();
    if (ImGui::Button("+10")) g.advance_frames += 10u;
    ImGui::EndDisabled();
    if (toggle("Pause while this menu is open", g.pause_with_menu))
        save_spongebob_setting("Timing", "PauseWhenMenuOpen", g.pause_with_menu ? "true" : "false");

    ImGui::SeparatorText("Frame rate");
    TimingConfiguration &timing = spongebob_render_configuration_mutable().timing;
    bool sixty = timing.frame_rate >= 60u;
    if (ImGui::Checkbox("60 fps", &sixty)) {
        timing.frame_rate = sixty ? 60u : 30u;
        save_spongebob_setting("Timing", "FrameRate", sixty ? "60" : "30");
    }
    if (!sixty) ImGui::TextDisabled("Original engine cap (38 fps, uneven frames).");

    ImGui::SeparatorText("Speed");
    int speed = static_cast<int>(g.speed_percent.load());
    ImGui::SetNextItemWidth(200.0f);
    ImGui::BeginDisabled(g.unlimited.load());
    if (ImGui::SliderInt("Game speed", &speed, 25, 300, "%d%%")) g.speed_percent = static_cast<std::uint32_t>(speed);
    ImGui::SameLine();
    if (ImGui::SmallButton("1x")) g.speed_percent = 100u;
    ImGui::EndDisabled();
    toggle("Unlimited (no frame pacing)", g.unlimited);
    ImGui::TextDisabled("Speeds other than 100%% are for testing: audio may crackle.");
    ImGui::TextDisabled("Hold Tab for a quick turbo (Cheats).");
}

// The main menu's Mini Games > Host a Game / Join a Game: with a second window
// on this computer, or with someone else through a room code.
void minigames_menu() {
    ImGui::SeparatorText("Mini games (Host a Game / Join a Game)");
    const AdhocStatus s = adhoc_status();
    const ImVec4 red(1.0f, 0.45f, 0.4f, 1.0f);
    if (adhoc_seat() == 2) {
        ImGui::TextUnformatted("This is player 2's window: choose Mini Games > Join a Game.");
        return;
    }
    if (s.mode != AdhocMode::Off) {
        if (adhoc_seat() == 1) ImGui::TextUnformatted("Local: player 2 has the window on the right.");
        else if (s.mode == AdhocMode::Host) ImGui::TextUnformatted(s.online ? "Hosting online." : "Hosting on this network.");
        else ImGui::Text("Joining %s.", s.target.c_str());
        if (s.online && s.mode == AdhocMode::Host) {
            if (!s.code.empty()) {
                ImGui::Text("Room code: %s", s.code.c_str());
                ImGui::SameLine();
                if (ImGui::SmallButton("Copy##minicode")) ImGui::SetClipboardText(s.code.c_str());
            } else if (s.waiting_for_code) {
                ImGui::TextDisabled("Getting a room code...");
            }
        }
        if (s.mode == AdhocMode::Join && !s.host_found && s.error.empty()) ImGui::TextDisabled("Looking for the host...");
        if (!s.error.empty()) ImGui::TextColored(red, "%s", s.error.c_str());
        if (s.players.empty()) ImGui::TextDisabled("Nobody else is here yet.");
        else {
            std::string names;
            for (const std::string &name : s.players) names += (names.empty() ? "" : ", ") + name;
            ImGui::Text("Here: %s", names.c_str());
        }
        ImGui::TextDisabled(s.mode == AdhocMode::Host ? "In the game: Mini Games > Host a Game."
                                                      : "In the game: Mini Games > Join a Game.");
        if (ImGui::Button("Stop##mini")) {
            adhoc_stop_local();
            adhoc_set(AdhocMode::Off, "", false);
        }
        return;
    }
    static std::string error;
    static char code[64] = "";
    ImGui::BeginDisabled(coop_online());  // online co-op plays the main game
    if (ImGui::Button("Two players here")) error = adhoc_start_local();
    ImGui::SameLine();
    ImGui::TextDisabled("Opens player 2's window (second controller).");
    if (ImGui::Button("Host online")) {
        error.clear();
        adhoc_set(AdhocMode::Host, "", true);
    }
    ImGui::SameLine();
    ImGui::TextDisabled("Gives a room code to pass on (up to 4 players).");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::InputText("##minijoin", code, sizeof code);
    ImGui::SameLine();
    ImGui::BeginDisabled(code[0] == '\0');
    if (ImGui::Button("Join with code or address")) {
        error.clear();
        std::string target = code;
        if (looks_like_room_code(target))
            for (char &c : target) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        adhoc_set(AdhocMode::Join, target, false);
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!error.empty()) ImGui::TextColored(red, "%s", error.c_str());
    ImGui::TextDisabled("No restart needed. Each player sees their own screen, as on two PSPs.");
}

void coop_menu() {
    CoopConfiguration &cfg = spongebob_render_configuration_mutable().coop;
    const CoopStatus &s = coop_status();
    static char name[16] = "", address[128] = "";
    static int port = 0;
    static bool loaded = false;
    if (!loaded) {
        std::snprintf(name, sizeof name, "%s", cfg.name.c_str());
        std::snprintf(address, sizeof address, "%s", cfg.address.c_str());
        port = static_cast<int>(cfg.port);
        loaded = true;
    }
    const auto save = [&] {
        cfg.name = name;
        cfg.address = address;
        cfg.port = static_cast<std::uint32_t>(std::clamp(port, 1, 65535));
        save_spongebob_setting("Coop", "Name", cfg.name);
        save_spongebob_setting("Coop", "Address", cfg.address);
        save_spongebob_setting("Coop", "Port", std::to_string(cfg.port));
    };
    // [Coop] Camera: a camera per player or one for both. Online the host's counts.
    const auto camera_choice = [&cfg](const char *own_text) {
        int camera = cfg.split_screen ? 0 : 1;
        ImGui::TextUnformatted("Camera:");
        ImGui::SameLine();
        bool changed = ImGui::RadioButton("Split screen", &camera, 0);
        ImGui::SameLine();
        changed |= ImGui::RadioButton("Shared", &camera, 1);
        if (changed) {
            cfg.split_screen = camera == 0;
            save_spongebob_setting("Coop", "Camera", cfg.split_screen ? "split" : "shared");
        }
        ImGui::TextDisabled("%s", cfg.split_screen ? own_text : "One camera frames both players.");
        if (std::getenv("PSPRECOMP_COOP_CAMERA") != nullptr) ImGui::TextDisabled("PSPRECOMP_COOP_CAMERA overrides this.");
    };
    ImGui::SeparatorText("Story co-op: same screen (2 players)");
    bool local = s.role == CoopRole::Local;
    ImGui::BeginDisabled(coop_online());
    if (ImGui::Checkbox("Local co-op", &local)) {
        cfg.local = local;
        save_spongebob_setting("Coop", "Local", local ? "true" : "false");
        if (local) coop_start_local();
        else coop_stop();
    }
    ImGui::EndDisabled();
    if (local) {
        const int pads = display_window_gamepad_count();
        if (pads >= 2) {
            if (ImGui::Checkbox("Swap controllers", &cfg.swap_pads))
                save_spongebob_setting("Coop", "SwapPads", cfg.swap_pads ? "true" : "false");
        } else {
            ImGui::TextDisabled(pads == 1 ? "Player 1: keyboard. Player 2: the controller."
                                          : "Connect a controller for player 2.");
        }
        camera_choice("Each player has half the screen and a camera (right stick).");
        if (ImGui::Button("Reset camera (F10)")) cheats().reset_camera_request = true;
        ImGui::SameLine();
        ImGui::TextDisabled("When a level event leaves it stuck.");
        if (puppet_status().entity == 0u) ImGui::TextDisabled("Player 2 joins at the next level load.");
        return;
    }
    ImGui::SeparatorText("Story co-op: online (2 players)");
    const bool in_session = s.phase == CoopPhase::Playing || s.phase == CoopPhase::Connecting;
    if (in_session) {
        ImGui::Text("%s: %s", s.role == CoopRole::Host ? "You are the host, player 1" : "You are the guest, player 2",
                    s.phase == CoopPhase::Playing ? "playing" : "connecting");
        if (!s.peer_name.empty()) ImGui::Text("With %s (%s)", s.peer_name.c_str(), s.peer_address.c_str());
        if (s.phase == CoopPhase::Connecting && !s.room_code.empty()) {
            ImGui::Text("Room code: %s", s.room_code.c_str());
            ImGui::SameLine();
            if (ImGui::SmallButton("Copy")) ImGui::SetClipboardText(s.room_code.c_str());
        }
        if (s.phase == CoopPhase::Playing)
            ImGui::Text("Ping %.0f ms, controls delayed %u frames", s.ping_ms, s.delay);
        if (s.phase == CoopPhase::Playing)
            ImGui::TextUnformatted(coop_split_screen() ? "Camera: each player sees their own (the host chose)."
                                                       : "Camera: shared, the host's (the host chose).");
        if (s.phase == CoopPhase::Playing && ImGui::Button("Reset camera (F10)")) cheats().reset_camera_request = true;
        if (s.desynced) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "The two games no longer match: connect again.");
        if (ImGui::Button("Disconnect")) coop_stop();
        return;
    }
    if (!s.error.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", s.error.c_str());
    camera_choice("Each player sees their own camera, on the whole screen (the host's choice counts).");
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("Your name", name, sizeof name);
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputInt("Port", &port);
    if (ImGui::Button("Host a game")) {
        save();
        coop_request_session(CoopRole::Host, {}, static_cast<std::uint16_t>(cfg.port));
    }
    ImGui::SetNextItemWidth(200.0f);
    ImGui::InputText("Room code or address", address, sizeof address);
    ImGui::SameLine();
    ImGui::BeginDisabled(address[0] == '\0');
    if (ImGui::Button("Join")) {
        save();
        coop_request_session(CoopRole::Join, cfg.address, static_cast<std::uint16_t>(cfg.port));
    }
    ImGui::EndDisabled();
    ImGui::TextDisabled("Both buttons restart the game: save first.");
    ImGui::TextDisabled("Hosting gives a room code to pass on. Both play the host's saved game.");
    ImGui::TextDisabled("If the code cannot connect, use Tailscale and the host's address.");
}

// Online co-op messages, over the game.
void coop_overlay() {
    const std::string message = coop_message();
    if (message.empty()) return;
    const ImGuiIO &io = ImGui::GetIO();
    const bool connecting = coop_status().phase == CoopPhase::Connecting;
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * (connecting ? 0.5f : 0.9f)),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (ImGui::Begin("##coop", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                            ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings)) {
        ImGui::TextUnformatted(message.c_str());
        if (const std::string &code = coop_status().room_code; connecting && !code.empty()) {
            if (ImGui::Button("Copy code")) ImGui::SetClipboardText(code.c_str());
            ImGui::SameLine();
        }
        if (connecting && ImGui::Button("Cancel and play alone")) coop_stop();
    }
    ImGui::End();
}

// Colors of each player's SpongeBob, applied live (spongebob_appearance.hpp).
bool g_colors_unsaved = false;

void save_colors() {
    static constexpr std::array<const char *, kBodyPartCount> kKeys = {"Skin", "Spots", "Pants", "Tie", "Eyes"};
    const auto &players = spongebob_render_configuration().appearance.players;
    for (std::size_t player = 0u; player < 2u; ++player)
        for (std::size_t part = 0u; part < kBodyPartCount; ++part) {
            char text[8];
            std::snprintf(text, sizeof text, "%06X", players[player][part]);
            save_spongebob_setting("Appearance", "Player" + std::to_string(player + 1u) + kKeys[part], text);
        }
    g_colors_unsaved = false;
}

void character_menu() {
    struct Preset { const char *name; PlayerColors colors; };
    static constexpr std::array kPresets = {
        Preset{"Original", kOriginalColors},
        Preset{"Blueberry", {0x5AA9FFu, 0x1F5FC4u, 0x23306Bu, 0xFFC83Du, 0x9B6BFFu}},
        Preset{"Bubblegum", {0xFF9AD5u, 0xE0559Fu, 0x7A3FA8u, 0x40D9E0u, 0x59C36Au}},
        Preset{"Lime", {0x8DF06Au, 0x2FA84Fu, 0x3A4A5Cu, 0xFF8A1Fu, 0xB5541Cu}},
        Preset{"Lava", {0xFF5A3Cu, 0xA81818u, 0x2B2B2Bu, 0xFFD21Fu, 0xFFB000u}},
        Preset{"Grape", {0xB58CFFu, 0x6A3FC0u, 0x2F6B4Fu, 0xF2F24Au, 0xFF5FA8u}},
        Preset{"Ghost", {0xEEF4FFu, 0xB4C4DDu, 0x8A93A6u, 0x6FD3FFu, 0xFF4A4Au}},
        Preset{"Midnight", {0x3A3F5Cu, 0x1D2036u, 0x6B1F3Au, 0xE8E8E8u, 0xFFE23Du}}};
    static constexpr std::array<const char *, kBodyPartCount> kLabels = {"Skin", "Spots", "Pants", "Tie", "Eyes"};
    auto &players = spongebob_render_configuration_mutable().appearance.players;
    for (std::size_t player = 0u; player < 2u; ++player) {
        PlayerColors &colors = players[player];
        ImGui::PushID(static_cast<int>(player));
        ImGui::SeparatorText(player == 0u ? "Player 1" : "Player 2 (co-op)");
        const Preset *current = nullptr;
        for (const Preset &preset : kPresets)
            if (preset.colors == colors) current = &preset;
        ImGui::SetNextItemWidth(160.0f);
        if (ImGui::BeginCombo("##preset", current != nullptr ? current->name : "Custom")) {
            for (const Preset &preset : kPresets)
                if (ImGui::Selectable(preset.name, &preset == current)) {
                    colors = preset.colors;
                    g_colors_unsaved = true;
                }
            ImGui::EndCombo();
        }
        ImGui::SameLine();
        if (ImGui::Button("Random")) {
            static std::mt19937 rng{std::random_device{}()};
            for (std::uint32_t &color : colors) color = rng() & 0xFFFFFFu;
            g_colors_unsaved = true;
        }
        for (std::size_t part = 0u; part < kBodyPartCount; ++part) {
            float rgb[3];
            for (int i = 0; i < 3; ++i) rgb[i] = static_cast<float>((colors[part] >> (16 - i * 8)) & 0xFFu) / 255.0f;
            if (ImGui::ColorEdit3(kLabels[part], rgb, ImGuiColorEditFlags_NoInputs)) {
                colors[part] = 0u;
                for (int i = 0; i < 3; ++i)
                    colors[part] |= static_cast<std::uint32_t>(std::clamp(rgb[i], 0.0f, 1.0f) * 255.0f + 0.5f) << (16 - i * 8);
                g_colors_unsaved = true;
            }
            if (part + 1u < kBodyPartCount) ImGui::SameLine();
        }
        ImGui::PopID();
    }
}

void cheats_menu() {
    CheatState &c = cheats();
    const auto toggle = [](const char *label, std::atomic<bool> &flag) {
        bool value = flag.load();
        if (ImGui::Checkbox(label, &value)) flag.store(value);
    };
    if (coop_online())
        ImGui::TextDisabled("Online: your cheats change your own SpongeBob (lives and enemies: everyone's).");
    ImGui::SeparatorText("Player");
    toggle("Infinite health", c.infinite_health);
    toggle("Infinite lives", c.infinite_lives);
    toggle("Moon jump: jump again in mid-air (J)", c.moon_jump_enabled);
    int move_speed = static_cast<int>(c.move_speed_percent.load());
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Movement speed", &move_speed, 50, 300, "%d%%"))
        c.move_speed_percent = static_cast<std::uint32_t>(move_speed);
    ImGui::SameLine();
    if (ImGui::SmallButton("1x##move")) c.move_speed_percent = 100u;

    ImGui::SeparatorText("Co-op");
    ImGui::BeginDisabled(puppet_status().entity == 0u);
    if (ImGui::Button("Player 2 to player 1 (F8)")) c.player2_to_player1_request = true;
    ImGui::SameLine();
    if (ImGui::Button("Player 1 to player 2 (F9)")) c.player1_to_player2_request = true;
    ImGui::EndDisabled();
    if (puppet_status().entity == 0u) ImGui::TextDisabled("With a player 2 in the level (F1 > Co-op).");

    ImGui::SeparatorText("Enemies");
    toggle("One hit defeats enemies", c.one_hit_kills);

    ImGui::SeparatorText("Progress");
    static int lives = 5, score = 0;
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("##lives", &lives);
    lives = std::clamp(lives, 0, 99);
    ImGui::SameLine();
    if (ImGui::Button("Set lives")) c.set_lives_request = lives;
    ImGui::SetNextItemWidth(120.0f);
    ImGui::InputInt("##score", &score, 100, 1000);
    score = std::clamp(score, 0, 999999);
    ImGui::SameLine();
    if (ImGui::Button("Set score")) c.set_score_request = score;
    ImGui::TextDisabled("Applied on the next frame while a level is loaded.");

    ImGui::SeparatorText("Testing");
    toggle("Turbo (hold Tab)", c.turbo_enabled);
    if (ImGui::Button("Save position (F5)")) c.save_position_request = true;
    ImGui::SameLine();
    ImGui::BeginDisabled(!c.position_saved.load());
    if (ImGui::Button("Load position (F7)")) c.load_position_request = true;
    ImGui::EndDisabled();
}

// F1 > Game > Restart and Ocean Crab > Restart game: asks first (unsaved progress is
// lost). Not in online co-op: both computers must run the same game from the start.
void restart_button(bool menu_item) {
    const bool online = coop_online();
    ImGui::BeginDisabled(online);
    const bool pressed = menu_item ? ImGui::MenuItem("Restart game") : ImGui::Button("Restart the game");
    ImGui::EndDisabled();
    if (online) ImGui::SetItemTooltip("Not in online co-op: leave the session first.");
    if (pressed) g_ask_restart = true;
}

void restart_question() {
    if (g_ask_restart) {
        ImGui::OpenPopup("Restart the game?");
        g_ask_restart = false;
    }
    if (!ImGui::BeginPopupModal("Restart the game?", nullptr, ImGuiWindowFlags_AlwaysAutoResize)) return;
    ImGui::TextUnformatted("The game starts again from the beginning.\nAnything since your last save is lost.");
    ImGui::Spacing();
    if (ImGui::Button("Restart")) {
        game_control().restart = true;
        ImGui::CloseCurrentPopup();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel")) ImGui::CloseCurrentPopup();
    ImGui::EndPopup();
}

void draw_menu_bar() {
    if (!ImGui::BeginMainMenuBar()) return;
    if (ImGui::BeginMenu("Ocean Crab")) {
        ImGui::TextDisabled("Ocean Crab " OCEANCRAB_VERSION);
        ImGui::TextDisabled("SpongeBob's Truth or Square, native PC recomp");
        // Set by the launcher when it found a newer release (launcher/update.hpp).
        if (const char *update = std::getenv("OCEANCRAB_UPDATE_AVAILABLE"); update != nullptr && *update != '\0')
            ImGui::TextColored(ImVec4(1.f, 0.85f, 0.4f, 1.f), "Ocean Crab %s is available: quit, and update it from the launcher.",
                               update);
        ImGui::Separator();
        bool discord = spongebob_render_configuration().discord.rich_presence;
        if (ImGui::Checkbox("Show what I'm playing on Discord", &discord)) {
            spongebob_render_configuration_mutable().discord.rich_presence = discord;
            save_spongebob_setting("Discord", "RichPresence", discord ? "true" : "false");
            discord_set_enabled(discord);
        }
        ImGui::TextDisabled("  %s", discord_status().c_str());
        ImGui::Separator();
        if (ImGui::MenuItem("Close menu", "F1")) g_open = false;
        restart_button(true);
        if (ImGui::MenuItem("Quit")) g_quit = true;
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Settings")) {
        if (ImGui::BeginMenu("Audio")) {
            audio_menu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Controls")) {
            controls_menu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Graphics")) {
            graphics_menu();
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("Accessibility")) {
            accessibility_menu();
            ImGui::EndMenu();
        }
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Game")) {
        game_menu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Cheats")) {
        cheats_menu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Character")) {
        character_menu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Co-op")) {
        minigames_menu();
        coop_menu();
        ImGui::EndMenu();
    }
    if (ImGui::BeginMenu("Developer")) {
        tools_menu();
        ImGui::EndMenu();
    }
    ImGui::EndMainMenuBar();
}

}  // namespace

void menu_start(SDL_Window *window);

void menu_init(SDL_Window *window, SDL_Renderer *renderer) {
    if (g_ready || window == nullptr || renderer == nullptr) return;
    g_renderer = renderer;
    ImGui::CreateContext();
    ImGui_ImplSDL2_InitForSDLRenderer(window, renderer);
    ImGui_ImplSDLRenderer2_Init(renderer);
    menu_start(window);
}

bool menu_init_vulkan(SDL_Window *window) {
    GeVulkanUi ui{};
    if (g_ready || window == nullptr || !ge_gpu_backend_vulkan_ui(ui)) return false;
    ImGui::CreateContext();
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_0;
    info.Instance = ui.instance;
    info.PhysicalDevice = ui.physical_device;
    info.Device = ui.device;
    info.QueueFamily = ui.queue_family;
    info.Queue = ui.queue;
    info.RenderPass = ui.render_pass;
    info.MinImageCount = 2u;
    info.ImageCount = ui.image_count;  // >= frames in flight + 1: vertex buffers are reused
    info.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
    info.DescriptorPoolSize = 64u;
    ImGui_ImplSDL2_InitForVulkan(window);
    if (!ImGui_ImplVulkan_Init(&info)) {
        ImGui_ImplSDL2_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    g_vulkan = true;
    menu_start(window);
    return true;
}

// Shared by both backends, once the ImGui context and backends exist.
void menu_start(SDL_Window *window) {
    g_window = window;
    IMGUI_CHECKVERSION();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;  // our settings live in SpongebobNative.ini
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard | ImGuiConfigFlags_NavEnableGamepad;
    ImGui::StyleColorsDark();
    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = 6.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 6.0f;
    subtitles_load_font();
    game_control().pause_with_menu = spongebob_render_configuration().timing.pause_when_menu_open;
    if (const char *speed = std::getenv("PSPRECOMP_GAME_SPEED"))  // percent, e.g. 50
        game_control().speed_percent = static_cast<std::uint32_t>(std::max(10, std::atoi(speed)));
    g_ready = true;
    // PSPRECOMP_MENU_OPEN=1 starts with the menu open; =<panel> (graphics, audio,
    // controls, game, cheats, ...) also shows that panel as a window, for headless screenshots.
    if (const char *open = std::getenv("PSPRECOMP_MENU_OPEN")) {
        g_open = true;
        // Comma-separated: settings panels become a window, tool windows open.
        std::string list = open;
        for (std::size_t start = 0u; start <= list.size();) {
            std::size_t comma = list.find(',', start);
            if (comma == std::string::npos) comma = list.size();
            const std::string name = list.substr(start, comma - start);
            if (name == "stats" || name == "player" || name == "entities" || name == "log" || name == "memory" ||
                name == "textures")
                tools_show(name);
            else if (name != "1" && !name.empty())
                g_debug_panel = name;
            start = comma + 1u;
        }
    }
}

void menu_shutdown() {
    if (!g_ready) return;
    if (g_vulkan) {
        ge_gpu_backend_wait_idle();
        ImGui_ImplVulkan_Shutdown();
    } else {
        ImGui_ImplSDLRenderer2_Shutdown();
    }
    ImGui_ImplSDL2_Shutdown();
    ImGui::DestroyContext();
    g_ready = false;
}

GameControl &game_control() {
    static GameControl state;
    return state;
}

bool game_should_pause() {
    GameControl &g = game_control();
    if (!g.paused && !(g.pause_with_menu && menu_open())) return false;
    // One VBlank per advance step.
    std::uint32_t steps = g.advance_frames.load();
    while (steps > 0u && !g.advance_frames.compare_exchange_weak(steps, steps - 1u)) {}
    return steps == 0u;
}

CheatState &cheats() {
    static CheatState state;
    return state;
}

// Takes this computer's cheats: the toggles, and at most one one-shot request.
PlayerCheats take_local_cheats() {
    CheatState &c = cheats();
    PlayerCheats mine;
    if (c.infinite_health) mine.flags |= kCheatInfiniteHealth;
    if (c.infinite_lives) mine.flags |= kCheatInfiniteLives;
    if (c.moon_jump_enabled) mine.flags |= kCheatMoonJump;
    if (c.one_hit_kills) mine.flags |= kCheatOneHitKills;
    if (photo_wants_freeze()) mine.flags |= kCheatFreeze;
    mine.speed_percent = static_cast<std::uint16_t>(std::clamp<std::uint32_t>(c.move_speed_percent.load(), 5u, 1000u));
    if (c.save_position_request.exchange(false)) mine.event = CheatEvent::SavePosition;
    else if (c.load_position_request.exchange(false)) mine.event = CheatEvent::LoadPosition;
    else if (c.player2_to_player1_request.exchange(false)) mine.event = CheatEvent::Player2ToPlayer1;
    else if (c.player1_to_player2_request.exchange(false)) mine.event = CheatEvent::Player1ToPlayer2;
    else if (c.reset_camera_request.exchange(false)) mine.event = CheatEvent::ResetCamera;
    else if (c.reset_checkpoint_request.exchange(false)) mine.event = CheatEvent::ResetCheckpoint;
    else if (const std::int64_t level = c.load_level_request.exchange(-1); level >= 0) {
        mine.event = CheatEvent::LoadLevel;
        mine.value = static_cast<std::uint32_t>(level);
    }
    else if (const std::int64_t lives = c.set_lives_request.exchange(-1); lives >= 0) {
        mine.event = CheatEvent::SetLives;
        mine.value = static_cast<std::uint32_t>(std::min<std::int64_t>(lives, 99));
    } else if (const std::int64_t score = c.set_score_request.exchange(-1); score >= 0) {
        mine.event = CheatEvent::SetScore;
        mine.value = static_cast<std::uint32_t>(std::min<std::int64_t>(score, 999999));
    }
    return mine;
}

void menu_handle_event(const SDL_Event &event) {
    if (!g_ready) return;
    // Settings > Controls is waiting for a key: take this press.
    if (g_open && g_capture_action >= 0 && event.type == SDL_KEYDOWN && event.key.repeat == 0) {
        const SDL_Scancode code = event.key.keysym.scancode;
        const auto action = static_cast<KeyAction>(g_capture_action);
        if (code == SDL_SCANCODE_BACKSPACE || code == SDL_SCANCODE_DELETE)
            set_key_binding(action, g_capture_slot, SDL_SCANCODE_UNKNOWN);
        else if (code != SDL_SCANCODE_ESCAPE)
            set_key_binding(action, g_capture_slot, code);
        g_capture_action = -1;
        return;
    }
    // Cheat hotkeys (keys the game does not use).
    if ((event.type == SDL_KEYDOWN || event.type == SDL_KEYUP) && !ImGui::GetIO().WantCaptureKeyboard) {
        const bool down = event.type == SDL_KEYDOWN;
        switch (event.key.keysym.scancode) {
        case SDL_SCANCODE_J: if (down && event.key.repeat == 0) cheats().moon_jump_enabled = !cheats().moon_jump_enabled; break;
        case SDL_SCANCODE_F8: if (down && event.key.repeat == 0) cheats().player2_to_player1_request = true; break;
        case SDL_SCANCODE_F9: if (down && event.key.repeat == 0) cheats().player1_to_player2_request = true; break;
        case SDL_SCANCODE_F10: if (down && event.key.repeat == 0) cheats().reset_camera_request = true; break;
        case SDL_SCANCODE_F3: if (down && event.key.repeat == 0) cheats().reset_checkpoint_request = true; break;
        case SDL_SCANCODE_F2: if (down && event.key.repeat == 0) photo_mode_toggle(); break;
        case SDL_SCANCODE_TAB: cheats().turbo_held = down; break;
        case SDL_SCANCODE_F5: if (down && event.key.repeat == 0) cheats().save_position_request = true; break;
        case SDL_SCANCODE_F6: if (down && event.key.repeat == 0) cheats().fly = !cheats().fly; break;
        case SDL_SCANCODE_F7: if (down && event.key.repeat == 0) cheats().load_position_request = true; break;
        default: break;
        }
    }
    if (event.type == SDL_KEYDOWN && event.key.keysym.scancode == SDL_SCANCODE_F1 && event.key.repeat == 0) {
        g_open = !g_open;
        g_capture_action = -1;
        return;
    }
    ImGui_ImplSDL2_ProcessEvent(&event);
}

void menu_render() {
    if (!g_vulkan && menu_build()) ImGui_ImplSDLRenderer2_RenderDrawData(ImGui::GetDrawData(), g_renderer);
}

void menu_draw_vulkan(void *command_buffer) {
    if (g_vulkan) ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), static_cast<VkCommandBuffer>(command_buffer));
}

bool menu_build() {
    if (!g_ready || (!g_open && !tools_overlay_visible() && coop_message().empty() && !photo_mode_active() &&
                     !subtitles_showing() && !speedrun_overlay_visible() &&
                     !achievements_banner_visible()))
        return false;
    if (g_vulkan)
        ImGui_ImplVulkan_NewFrame();
    else
        ImGui_ImplSDLRenderer2_NewFrame();
    ImGui_ImplSDL2_NewFrame();
    ImGui::NewFrame();
    if (g_open) draw_menu_bar();
    if (g_open) restart_question();
    tools_render(g_open);
    coop_overlay();
    photo_overlay();
    subtitles_overlay();
    speedrun_overlay();
    achievements_overlay();
    if (g_open && !g_debug_panel.empty()) {
        ImGui::SetNextWindowPos(ImVec2(40.0f, 40.0f), ImGuiCond_Once);
        bool keep = true;
        if (ImGui::Begin(g_debug_panel.c_str(), &keep, ImGuiWindowFlags_AlwaysAutoResize)) {
            if (g_debug_panel == "graphics") graphics_menu();
            else if (g_debug_panel == "audio") audio_menu();
            else if (g_debug_panel == "controls") controls_menu();
            else if (g_debug_panel == "accessibility") accessibility_menu();
            else if (g_debug_panel == "game") game_menu();
            else if (g_debug_panel == "coop") {
                minigames_menu();
                coop_menu();
            }
            else if (g_debug_panel == "cheats") cheats_menu();
            else if (g_debug_panel == "character") character_menu();
            else if (g_debug_panel == "developer") tools_menu();
        }
        ImGui::End();
        if (!keep) g_debug_panel.clear();
    }
    if (!g_controls_drawn) g_capture_action = -1;  // the panel closed while waiting for a key
    g_controls_drawn = false;
    if (g_colors_unsaved && !ImGui::IsMouseDown(ImGuiMouseButton_Left)) save_colors();
    ImGui::Render();
    return true;
}

bool menu_open() { return g_ready && g_open; }

bool menu_quit_requested() { return g_quit; }

std::uint64_t menu_texture_create(const std::uint8_t *rgba, std::uint32_t width, std::uint32_t height) {
    if (!g_ready || rgba == nullptr || width == 0u || height == 0u) return 0u;
    if (g_vulkan) {
        GeVulkanUiTexture texture{};
        if (!ge_gpu_backend_create_ui_texture(rgba, width, height, texture)) return 0u;
        const VkDescriptorSet set =
            ImGui_ImplVulkan_AddTexture(texture.sampler, texture.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        const auto id = static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(set));
        g_ui_textures[id] = texture;
        return id;
    }
    // ABGR8888 on little endian = bytes R, G, B, A.
    SDL_Texture *texture = SDL_CreateTexture(g_renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                             static_cast<int>(width), static_cast<int>(height));
    if (texture == nullptr) return 0u;
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(texture, SDL_ScaleModeNearest);
    SDL_UpdateTexture(texture, nullptr, rgba, static_cast<int>(width * 4u));
    return static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(texture));
}

void menu_texture_destroy(std::uint64_t texture) {
    if (texture == 0u) return;
    if (g_vulkan) {
        const auto found = g_ui_textures.find(texture);
        if (found == g_ui_textures.end()) return;
        ge_gpu_backend_wait_idle();
        ImGui_ImplVulkan_RemoveTexture(reinterpret_cast<VkDescriptorSet>(static_cast<std::uintptr_t>(texture)));
        ge_gpu_backend_destroy_ui_texture(found->second);
        g_ui_textures.erase(found);
        return;
    }
    SDL_DestroyTexture(reinterpret_cast<SDL_Texture *>(static_cast<std::uintptr_t>(texture)));
}

void menu_set_game_texture(SDL_Texture *texture) {
    g_game_texture = texture;
    apply_texture_filter();
}

}  // namespace spongebob
