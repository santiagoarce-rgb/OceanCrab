#include "spongebob_difficulty.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_world.hpp"

#include "psprecomp/guest_memory.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdlib>
#include <iostream>
#include <unordered_map>

namespace spongebob {
namespace g = game;
namespace {

constexpr const char *kDamageKeys[] = {"easy", "normal", "hard", "veryhard"};
constexpr const char *kDamageNames[] = {"Easy  (every other hit is free)", "Normal", "Hard  (2 health at most)",
                                        "Very hard  (one hit knocks you out)"};
constexpr const char *kEnemyKeys[] = {"normal", "tough", "verytough"};
constexpr const char *kEnemyNames[] = {"Normal", "Tough  (twice the health)", "Very tough  (three times)"};

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

template <std::size_t N>
bool pick(const char *const (&keys)[N], const std::string &value, std::int32_t &out) {
    const std::string v = lower(value);
    for (std::size_t i = 0; i < N; ++i)
        if (v == keys[i]) {
            out = static_cast<std::int32_t>(i);
            return true;
        }
    return false;
}

struct PlayerTrack {
    std::uint32_t entity{};
    std::uint32_t health{};
    bool forgive_next{true};  // easy: the next hit is free
};
std::array<PlayerTrack, 2> g_players{};
std::uint32_t g_lives = 0u;
std::uint32_t g_lives_progress = 0u;
std::unordered_map<std::uint32_t, std::uint32_t> g_boosted;  // enemy control -> health it was given

}  // namespace

bool apply_difficulty_key(DifficultyConfiguration &settings, const std::string &key, const std::string &value) {
    if (key == "damage") return pick(kDamageKeys, value, settings.damage);
    if (key == "enemies") return pick(kEnemyKeys, value, settings.enemies);
    if (key == "keeplives") {
        const std::string v = lower(value);
        if (v == "1" || v == "true" || v == "on" || v == "yes") settings.keep_lives = true;
        else if (v == "0" || v == "false" || v == "off" || v == "no") settings.keep_lives = false;
        else return false;
        return true;
    }
    return false;
}

void difficulty_tick(psprecomp::GuestMemory &mem, const std::array<std::uint32_t, 2> &entity, std::uint32_t progress,
                     bool online) {
    const DifficultyConfiguration &settings = spongebob_render_configuration().difficulty;
    static const bool log = std::getenv("PSPRECOMP_DIFFICULTY_LOG") != nullptr;
    if (online) return;

    // Damage: each player's health (4 = full), read every tick.
    for (std::size_t who = 0; who < 2; ++who) {
        PlayerTrack &track = g_players[who];
        const std::uint32_t e = entity[who];
        if (e == 0u) {
            track.entity = 0u;
            continue;
        }
        const std::uint32_t at = e + g::player::kController + g::controller::kHealth;
        std::uint32_t health = mem.load32(at);
        if (health > 4u) continue;  // not a player's health (between levels)
        if (track.entity == e && health < track.health && health > 0u) {
            if (log) std::cerr << "[difficulty] player " << who + 1u << " hit: " << track.health << " -> " << health << "\n";
            if (settings.damage == 0) {
                if (track.forgive_next) {
                    health = track.health;
                    mem.store32(at, health);
                    if (log) std::cerr << "[difficulty]   forgiven\n";
                }
                track.forgive_next = !track.forgive_next;
            }
        }
        const std::uint32_t cap = settings.damage == 2 ? 2u : settings.damage == 3 ? 1u : 4u;
        if (health > cap) {
            health = cap;
            mem.store32(at, health);
        }
        track.entity = e;
        track.health = health;
    }

    // Lives: a lost one comes back.
    if (progress != 0u) {
        const std::uint32_t lives = mem.load32(progress + g::kProgressLives);
        if (settings.keep_lives && g_lives_progress == progress && lives < g_lives && lives < 100u) {
            if (log) std::cerr << "[difficulty] life lost: " << g_lives << " -> " << lives << ", given back\n";
            mem.store32(progress + g::kProgressLives, g_lives);
        } else {
            g_lives = lives;
        }
        g_lives_progress = progress;
    }

    // Enemies: more health the first time each one is seen (full = 2).
    const std::vector<EnemyRef> &enemies = world_enemies();
    if (settings.enemies == 0) {
        g_boosted.clear();
        return;
    }
    std::unordered_map<std::uint32_t, std::uint32_t> seen;
    for (const EnemyRef &enemy : enemies) {
        if (enemy.npc) continue;
        const std::uint32_t at = enemy.control + g::enemy::control::kHealth;
        const std::uint32_t health = mem.load32(at);
        const auto found = g_boosted.find(enemy.control);
        if (found != g_boosted.end()) {
            // Defeated and back to full (respawned): boost again.
            if (health == 2u && found->second > 2u) {
                mem.store32(at, found->second);
            }
            seen.emplace(enemy.control, found->second);
            continue;
        }
        if (health != 2u) continue;  // only from full health
        const std::uint32_t boosted = health * static_cast<std::uint32_t>(settings.enemies + 1);
        mem.store32(at, boosted);
        seen.emplace(enemy.control, boosted);
        if (log) std::cerr << "[difficulty] enemy " << std::hex << enemy.control << std::dec << " health 2 -> " << boosted << "\n";
    }
    g_boosted = std::move(seen);
}

void difficulty_menu() {
    DifficultyConfiguration &settings = spongebob_render_configuration_mutable().difficulty;
    ImGui::SeparatorText("Difficulty");
    int damage = settings.damage;
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::Combo("Damage", &damage, kDamageNames, 4)) {
        settings.damage = damage;
        save_spongebob_setting("Difficulty", "Damage", kDamageKeys[damage]);
    }
    ImGui::SetItemTooltip("How much a hit costs. Hard and very hard also limit what health pickups give.");
    int enemies = settings.enemies;
    ImGui::SetNextItemWidth(260.0f);
    if (ImGui::Combo("Enemies", &enemies, kEnemyNames, 3)) {
        settings.enemies = enemies;
        save_spongebob_setting("Difficulty", "Enemies", kEnemyKeys[enemies]);
    }
    ImGui::SetItemTooltip("Enemies take more hits to defeat (bosses are not changed).");
    if (ImGui::Checkbox("Keep lives (a lost life comes back)", &settings.keep_lives))
        save_spongebob_setting("Difficulty", "KeepLives", settings.keep_lives ? "true" : "false");
    ImGui::TextDisabled("Off in online co-op: they change the game's memory.");
}

}  // namespace spongebob
