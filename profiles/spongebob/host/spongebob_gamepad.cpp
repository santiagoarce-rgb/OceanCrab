#include "spongebob_gamepad.hpp"

#include "display_window.hpp"
#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_world.hpp"

#include "psprecomp/guest_memory.hpp"

#include <SDL.h>
#include <imgui.h>

#include <algorithm>
#include <cstdlib>
#include <unordered_map>

namespace spongebob {
namespace g = game;
namespace {

// PSP button bits (sceCtrl), as the rest of the host uses them.
constexpr std::uint32_t kSelect = 0x0001u, kStart = 0x0008u, kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u,
                        kLeft = 0x0080u, kL = 0x0100u, kR = 0x0200u, kTriangle = 0x1000u, kCircle = 0x2000u,
                        kCross = 0x4000u, kSquare = 0x8000u;

struct PspButton {
    const char *key;
    const char *label;
    std::uint32_t mask;
};
constexpr PspButton kButtons[kGamepadButtonCount] = {
    {"cross", "Cross (jump)", kCross},   {"circle", "Circle", kCircle},      {"square", "Square (attack)", kSquare},
    {"triangle", "Triangle", kTriangle}, {"l", "L", kL},                     {"r", "R", kR},
    {"start", "Start", kStart},          {"select", "Select", kSelect},      {"up", "D-pad up", kUp},
    {"down", "D-pad down", kDown},       {"left", "D-pad left", kLeft},      {"right", "D-pad right", kRight},
};

std::string source_name(std::int32_t source) {
    if (source == -1) return "none";
    if (source == -2) return "lefttrigger";
    if (source == -3) return "righttrigger";
    const char *name = SDL_GameControllerGetStringForButton(static_cast<SDL_GameControllerButton>(source));
    return name != nullptr ? name : "none";
}

// What a player sees: the Xbox-style names SDL uses.
std::string source_label(std::int32_t source) {
    static const std::unordered_map<std::string, std::string> kLabels = {
        {"a", "A / Cross"},          {"b", "B / Circle"},           {"x", "X / Square"},
        {"y", "Y / Triangle"},       {"back", "Back / Select"},     {"start", "Start"},
        {"leftshoulder", "LB / L1"}, {"rightshoulder", "RB / R1"},  {"lefttrigger", "LT / L2"},
        {"righttrigger", "RT / R2"}, {"leftstick", "Left stick press"}, {"rightstick", "Right stick press"},
        {"dpup", "D-pad up"},        {"dpdown", "D-pad down"},      {"dpleft", "D-pad left"},
        {"dpright", "D-pad right"},  {"guide", "Guide"},            {"none", "(none)"},
    };
    const std::string name = source_name(source);
    const auto found = kLabels.find(name);
    return found != kLabels.end() ? found->second : name;
}

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

bool parse_range(const std::string &value, std::int32_t low, std::int32_t high, std::int32_t &out) {
    char *end = nullptr;
    const long number = std::strtol(value.c_str(), &end, 10);
    if (end == value.c_str() || *end != '\0' || number < low || number > high) return false;
    out = static_cast<std::int32_t>(number);
    return true;
}

bool parse_flag(const std::string &value, bool &out) {
    const std::string v = lower(value);
    if (v == "1" || v == "true" || v == "on" || v == "yes") out = true;
    else if (v == "0" || v == "false" || v == "off" || v == "no") out = false;
    else return false;
    return true;
}

// Rumble state.
struct Track {
    std::uint32_t entity{};
    std::uint32_t health{};
};
std::array<Track, 2> g_tracks{};
std::uint32_t g_lives = 0u, g_lives_progress = 0u;
std::unordered_map<std::uint32_t, std::uint32_t> g_enemy_health;

int g_capturing = -1;    // PSP button waiting for a gamepad button, or -1
bool g_wait_release = false;

}  // namespace

const char *gamepad_psp_button_key(std::size_t index) noexcept { return kButtons[index].key; }
const char *gamepad_psp_button_label(std::size_t index) noexcept { return kButtons[index].label; }
std::uint32_t gamepad_psp_button_mask(std::size_t index) noexcept { return kButtons[index].mask; }

bool apply_gamepad_key(GamepadConfiguration &settings, const std::string &key, const std::string &value) {
    if (key == "rumble") return parse_range(value, 0, 100, settings.rumble);
    if (key == "gyro") return parse_flag(value, settings.gyro);
    if (key == "gyrospeed") return parse_range(value, 10, 300, settings.gyro_speed);
    if (key == "gyroinverty") return parse_flag(value, settings.gyro_invert_y);
    for (std::size_t i = 0; i < kGamepadButtonCount; ++i) {
        if (key != kButtons[i].key) continue;
        const std::string v = lower(value);
        if (v == "none" || v.empty()) settings.buttons[i] = -1;
        else if (v == "lefttrigger") settings.buttons[i] = -2;
        else if (v == "righttrigger") settings.buttons[i] = -3;
        else {
            const SDL_GameControllerButton button = SDL_GameControllerGetButtonFromString(v.c_str());
            if (button == SDL_CONTROLLER_BUTTON_INVALID) return false;
            settings.buttons[i] = static_cast<std::int32_t>(button);
        }
        return true;
    }
    return false;
}

void gamepad_tick(psprecomp::GuestMemory &mem, const std::array<std::uint32_t, 2> &entity) {
    const GamepadConfiguration &settings = spongebob_render_configuration().gamepad;
    const auto rumble = [&](int player, float low, float high, std::uint32_t ms) {
        if (settings.rumble <= 0) return;
        const float k = static_cast<float>(settings.rumble) / 100.0f * 65535.0f;
        display_window_rumble(player, static_cast<std::uint16_t>(std::min(low * k, 65535.0f)),
                              static_cast<std::uint16_t>(std::min(high * k, 65535.0f)), ms);
    };
    for (std::size_t who = 0; who < 2; ++who) {
        Track &track = g_tracks[who];
        const std::uint32_t e = entity[who];
        if (e == 0u) {
            track.entity = 0u;
            continue;
        }
        const std::uint32_t health = mem.load32(e + g::player::kController + g::controller::kHealth);
        if (health > 4u) continue;
        if (track.entity == e && health < track.health) {
            if (health == 0u) rumble(static_cast<int>(who) + 1, 1.0f, 1.0f, 600u);  // knocked out
            else rumble(static_cast<int>(who) + 1, 0.8f, 0.5f, 250u);                // hurt
        }
        track.entity = e;
        track.health = health;
    }
    // A life lost: a long one for player 1.
    const std::uint32_t progress = mem.load32(g::kPlayerProgressPtr);
    if (progress != 0u) {
        const std::uint32_t lives = mem.load32(progress + g::kProgressLives);
        if (progress == g_lives_progress && lives < g_lives && lives < 100u) rumble(1, 1.0f, 0.8f, 800u);
        g_lives = lives;
        g_lives_progress = progress;
    }
    // An enemy hit: a short tap (both players' pads cannot be told apart here: player 1's).
    std::unordered_map<std::uint32_t, std::uint32_t> now;
    for (const EnemyRef &enemy : world_enemies()) {
        if (enemy.npc) continue;
        const std::uint32_t health = mem.load32(enemy.control + g::enemy::control::kHealth);
        if (health >= 100u) continue;
        const auto before = g_enemy_health.find(enemy.control);
        if (before != g_enemy_health.end() && health < before->second) rumble(1, 0.0f, 0.45f, 90u);
        now.emplace(enemy.control, health);
    }
    g_enemy_health = std::move(now);
}

void gamepad_menu() {
    GamepadConfiguration &settings = spongebob_render_configuration_mutable().gamepad;
    ImGui::SeparatorText("Gamepad");
    if (display_window_gamepad_count() == 0) ImGui::TextDisabled("No gamepad connected.");
    int rumble = settings.rumble;
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Rumble", &rumble, 0, 100, rumble == 0 ? "Off" : "%d%%")) settings.rumble = rumble;
    if (ImGui::IsItemDeactivatedAfterEdit()) {
        save_spongebob_setting("Gamepad", "Rumble", std::to_string(settings.rumble));
        display_window_rumble(1, 40000, 30000, 200u);  // a sample
    }
    ImGui::SetItemTooltip("When SpongeBob is hurt or loses a life, and a tap when he hits an enemy.");
    ImGui::BeginDisabled(!display_window_pad_has_gyro() && !settings.gyro);
    if (ImGui::Checkbox("Gyro camera", &settings.gyro))
        save_spongebob_setting("Gamepad", "Gyro", settings.gyro ? "true" : "false");
    ImGui::SetItemTooltip("Turn the controller to turn the camera (controllers with a gyroscope:\n"
                          "DualShock 4, DualSense, Switch Pro...). Adds to the right stick.");
    ImGui::BeginDisabled(!settings.gyro);
    int speed = settings.gyro_speed;
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::SliderInt("Gyro speed", &speed, 10, 300, "%d%%")) settings.gyro_speed = speed;
    if (ImGui::IsItemDeactivatedAfterEdit()) save_spongebob_setting("Gamepad", "GyroSpeed", std::to_string(settings.gyro_speed));
    if (ImGui::Checkbox("Invert gyro up/down", &settings.gyro_invert_y))
        save_spongebob_setting("Gamepad", "GyroInvertY", settings.gyro_invert_y ? "true" : "false");
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!display_window_pad_has_gyro()) {
        ImGui::SameLine();
        ImGui::TextDisabled("(no gyroscope on this controller)");
    }

    // Remapping: click a row, then press the gamepad button for it.
    if (g_capturing >= 0) {
        const int held = display_window_held_pad_button();
        if (g_wait_release) {
            if (held == -1) g_wait_release = false;
        } else if (held != -1) {
            settings.buttons[static_cast<std::size_t>(g_capturing)] = held;
            save_spongebob_setting("Gamepad", kButtons[g_capturing].key, source_name(held));
            g_capturing = -1;
        }
    }
    if (ImGui::BeginTable("gamepad_map", 2, ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        for (std::size_t i = 0; i < kGamepadButtonCount; ++i) {
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kButtons[i].label);
            ImGui::TableNextColumn();
            const bool waiting = g_capturing == static_cast<int>(i);
            const std::string text = waiting ? "Press a button..." : source_label(settings.buttons[i]);
            if (ImGui::Button(text.c_str(), ImVec2(170.0f, 0.0f))) {
                g_capturing = waiting ? -1 : static_cast<int>(i);
                g_wait_release = true;  // the click may come from the gamepad's own A
            }
            ImGui::SameLine();
            if (ImGui::SmallButton("Clear")) {
                settings.buttons[i] = -1;
                save_spongebob_setting("Gamepad", kButtons[i].key, "none");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Default gamepad layout")) {
        settings.buttons = GamepadConfiguration{}.buttons;
        for (std::size_t i = 0; i < kGamepadButtonCount; ++i)
            save_spongebob_setting("Gamepad", kButtons[i].key, source_name(settings.buttons[i]));
        g_capturing = -1;
    }
}

}  // namespace spongebob
