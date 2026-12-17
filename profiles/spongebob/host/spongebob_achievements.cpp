#include "spongebob_achievements.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_level.hpp"
#include "spongebob_photo.hpp"
#include "spongebob_puppet.hpp"
#include "spongebob_world.hpp"

#include "psprecomp/guest_memory.hpp"

#include <imgui.h>

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <deque>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <unordered_map>

namespace spongebob {
namespace fs = std::filesystem;
namespace g = game;
namespace {

using Clock = std::chrono::steady_clock;

struct Achievement {
    const char *id;  // stable key in achievements.txt
    const char *name;
    const char *how;
    std::uint32_t goal;  // for a progress bar; 0 = none
};

// Ocean Crab's own goals (names and wording are the port's).
constexpr Achievement kAll[] = {
    {"first_level", "Clocking in", "Start your first level.", 0},
    {"level_4", "Getting the hang of it", "Reach level 4.", 0},
    {"level_8", "Deep end", "Reach level 8.", 0},
    {"level_12", "Last stretch", "Reach level 12.", 0},
    {"every_level", "Grand tour", "Visit all 12 story levels.", 12},
    {"ending", "Roll credits", "See the ending.", 0},
    {"score_10k", "Pocket change", "Have 10,000 points.", 10000},
    {"score_100k", "Big spender", "Have 100,000 points.", 100000},
    {"score_500k", "High roller", "Have 500,000 points.", 500000},
    {"lives_20", "Spare lives", "Have 20 lives at once.", 20},
    {"enemies_50", "Pest control", "Defeat 50 enemies.", 50},
    {"enemies_500", "Exterminator", "Defeat 500 enemies.", 500},
    {"cut_level", "Off the map", "Visit a level that was cut from the game.", 0},
    {"photo", "Say cheese", "Save a photo in photo mode (F2).", 0},
    {"coop", "Better together", "Play a level with a second player.", 0},
    {"speedrun", "Against the clock", "Reach the ending with the speedrun timer running from a level's start.", 0},
};

std::mutex g_mutex;
bool g_loaded = false;
std::map<std::string, std::string> g_unlocked;  // id -> date
std::map<std::string, std::uint32_t> g_counters;  // persistent progress: "enemies", "levels" (bit mask)
std::deque<std::pair<std::string, Clock::time_point>> g_banners;  // names to show, oldest first

std::unordered_map<std::uint32_t, std::uint32_t> g_enemy_health;  // control -> last health
std::uint32_t g_photos_at_start = 0u;

fs::path file_path() {
    const auto has_text = [](const char *text) { return text != nullptr && *text != '\0'; };
    if (const char *path = std::getenv("PSPRECOMP_ACHIEVEMENTS"); has_text(path)) return path;
#ifdef _WIN32
    if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) return fs::path(data) / "OceanCrab" / "achievements.txt";
#endif
    if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) return fs::path(data) / "oceancrab" / "achievements.txt";
    if (const char *home = std::getenv("HOME"); has_text(home))
        return fs::path(home) / ".local" / "share" / "oceancrab" / "achievements.txt";
    return "achievements.txt";
}

// achievements.txt: "id<tab>date" per unlocked one, "#count <name> <value>" for progress.
void load() {
    if (g_loaded) return;
    g_loaded = true;
    g_photos_at_start = photo_saved_count();
    std::ifstream in(file_path());
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("#count ", 0u) == 0u) {
            const auto space = line.find(' ', 7u);
            if (space != std::string::npos)
                g_counters[line.substr(7u, space - 7u)] = static_cast<std::uint32_t>(std::strtoul(line.c_str() + space + 1u, nullptr, 10));
            continue;
        }
        if (line.empty() || line[0] == '#') continue;
        const auto tab = line.find('\t');
        g_unlocked[line.substr(0u, tab)] = tab == std::string::npos ? "" : line.substr(tab + 1u);
    }
}

void save() {
    const fs::path path = file_path();
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary);
    out << "# Ocean Crab achievements: id<tab>date unlocked\n";
    for (const auto &[id, date] : g_unlocked) out << id << '\t' << date << '\n';
    for (const auto &[name, value] : g_counters) out << "#count " << name << ' ' << value << '\n';
}

void unlock(const char *id) {
    if (g_unlocked.count(id) != 0u) return;
    const std::time_t now = std::time(nullptr);
    char date[32];
    std::strftime(date, sizeof date, "%Y-%m-%d", std::localtime(&now));
    g_unlocked[id] = date;
    for (const Achievement &a : kAll)
        if (std::string(a.id) == id) {
            g_banners.emplace_back(a.name, Clock::time_point{});
            std::cerr << "[achievements] unlocked: " << a.name << "\n";
        }
    save();
}

std::uint32_t progress_of(const Achievement &a, std::uint32_t score, std::uint32_t lives) {
    const std::string id = a.id;
    if (id == "every_level") {
        std::uint32_t bits = g_counters["levels"], count = 0u;
        for (; bits != 0u; bits &= bits - 1u) ++count;
        return count;
    }
    if (id.rfind("score_", 0u) == 0u) return score;
    if (id == "lives_20") return lives;
    if (id.rfind("enemies_", 0u) == 0u) return g_counters["enemies"];
    return 0u;
}

std::uint32_t g_last_score = 0u, g_last_lives = 0u;
bool g_speedrun_from_start = false;

}  // namespace

void achievements_tick(psprecomp::GuestMemory &mem, const std::array<std::uint32_t, 2> &entity,
                       std::uint32_t progress) {
    const std::lock_guard lock(g_mutex);
    load();
    const bool in_level = level_main_game(mem) != 0u && entity[0] != 0u;
    const std::string level = world_level_name();
    if (in_level && !level.empty()) {
        if (const LevelInfo *info = level_info(level); info != nullptr) {
            if (info->number > 0) {
                unlock("first_level");
                if (info->number >= 4) unlock("level_4");
                if (info->number >= 8) unlock("level_8");
                if (info->number >= 12) unlock("level_12");
                std::uint32_t &levels = g_counters["levels"];
                const std::uint32_t bit = 1u << static_cast<unsigned>(info->number - 1);
                if ((levels & bit) == 0u) {
                    levels |= bit;
                    save();
                }
                if (levels == (1u << kStoryLevelCount) - 1u) unlock("every_level");
            } else if (info->number == kUnusedLevel || info->number == kBetaScenery) {
                unlock("cut_level");
            }
        }
        if (entity[1] != 0u || coop_online()) unlock("coop");
    }
    if (progress != 0u) {
        const std::uint32_t score = mem.load32(progress + g::kProgressScore);
        const std::uint32_t lives = mem.load32(progress + g::kProgressLives);
        if (score <= 999999u) {
            g_last_score = score;
            if (score >= 10000u) unlock("score_10k");
            if (score >= 100000u) unlock("score_100k");
            if (score >= 500000u) unlock("score_500k");
        }
        if (lives <= 99u) {
            g_last_lives = lives;
            if (lives >= 20u) unlock("lives_20");
        }
    }
    // Enemies: a real enemy whose health goes from above 0 to 0.
    std::unordered_map<std::uint32_t, std::uint32_t> health_now;
    for (const EnemyRef &enemy : world_enemies()) {
        if (enemy.npc) continue;
        const std::uint32_t health = mem.load32(enemy.control + g::enemy::control::kHealth);
        if (health >= 100u) continue;
        const auto before = g_enemy_health.find(enemy.control);
        static const bool log = std::getenv("PSPRECOMP_ACHIEVEMENTS_LOG") != nullptr;
        if (log && (before == g_enemy_health.end() || before->second != health))
            std::cerr << "[achievements] enemy " << std::hex << enemy.control << std::dec << " health " << health << "\n";
        if (before != g_enemy_health.end() && before->second > 0u && health == 0u) {
            const std::uint32_t defeated = ++g_counters["enemies"];
            if (defeated >= 50u) unlock("enemies_50");
            if (defeated >= 500u) unlock("enemies_500");
            if (defeated % 10u == 0u) save();
        }
        health_now.emplace(enemy.control, health);
    }
    // One hurt earlier that left the list in the same level was defeated too
    // (the object can go before its health is seen at 0).
    static std::string enemies_level;
    if (level == enemies_level) {
        for (const auto &[control, health] : g_enemy_health) {
            if (health_now.count(control) != 0u || health == 0u || health >= 2u) continue;
            if (std::getenv("PSPRECOMP_ACHIEVEMENTS_LOG") != nullptr)
                std::cerr << "[achievements] enemy " << std::hex << control << std::dec << " gone after a hit\n";
            const std::uint32_t defeated = ++g_counters["enemies"];
            if (defeated >= 50u) unlock("enemies_50");
            if (defeated >= 500u) unlock("enemies_500");
            if (defeated % 10u == 0u) save();
        }
    }
    enemies_level = level;
    g_enemy_health = std::move(health_now);
    if (photo_saved_count() > g_photos_at_start) unlock("photo");
    // The ending: the session's last movie.
    const std::uint32_t session = mem.load32(g::kGameSessionPtr);
    if (session != 0u) {
        char movie[10] = {};
        for (int i = 0; i < 9; ++i) movie[i] = static_cast<char>(mem.load8(session + g::kSessionMovie + static_cast<std::uint32_t>(i)));
        if (std::string(movie) == "gameoutro") {
            unlock("ending");
            if (g_speedrun_from_start) unlock("speedrun");
        }
    }
}

void achievements_note_speedrun(bool running_from_level_start) {
    const std::lock_guard lock(g_mutex);
    g_speedrun_from_start = running_from_level_start;
}

bool achievements_banner_visible() {
    const std::lock_guard lock(g_mutex);
    return !g_banners.empty();
}

void achievements_overlay() {
    std::string name;
    float alpha = 1.0f;
    {
        const std::lock_guard lock(g_mutex);
        if (g_banners.empty()) return;
        auto &[text, since] = g_banners.front();
        const Clock::time_point now = Clock::now();
        if (since == Clock::time_point{}) since = now;
        const float age = std::chrono::duration<float>(now - since).count();
        if (age > 5.0f) {
            g_banners.pop_front();
            return;
        }
        alpha = age < 0.3f ? age / 0.3f : age > 4.4f ? (5.0f - age) / 0.6f : 1.0f;
        name = text;
    }
    const ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.06f), ImGuiCond_Always, ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.8f * alpha);
    ImGui::PushStyleVar(ImGuiStyleVar_Alpha, alpha);
    ImGui::Begin("##achievement", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "Achievement unlocked");
    ImGui::SetWindowFontScale(1.4f);
    ImGui::TextUnformatted(name.c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::End();
    ImGui::PopStyleVar();
}

void achievements_menu() {
    const std::lock_guard lock(g_mutex);
    load();
    std::size_t done = 0u;
    for (const Achievement &a : kAll) done += g_unlocked.count(a.id);
    ImGui::SeparatorText("Achievements");
    ImGui::Text("%zu of %zu", done, std::size(kAll));
    if (ImGui::BeginTable("achievements", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
        for (const Achievement &a : kAll) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const auto found = g_unlocked.find(a.id);
            const bool got = found != g_unlocked.end();
            if (got) ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.25f, 1.0f), "%s", a.name);
            else ImGui::TextDisabled("%s", a.name);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(a.how);
            ImGui::TableNextColumn();
            if (got) ImGui::TextDisabled("%s", found->second.c_str());
            else if (a.goal != 0u) {
                const std::uint32_t now = std::min(progress_of(a, g_last_score, g_last_lives), a.goal);
                char label[32];
                std::snprintf(label, sizeof label, "%u / %u", now, a.goal);
                ImGui::ProgressBar(static_cast<float>(now) / static_cast<float>(a.goal), ImVec2(120.0f, 0.0f), label);
            }
        }
        ImGui::EndTable();
    }
}

}  // namespace spongebob
