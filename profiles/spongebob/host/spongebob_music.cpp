#include "spongebob_music.hpp"

#include "spongebob_coop.hpp"
#include "spongebob_level.hpp"
#include "spongebob_render_config.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/runtime.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <random>

namespace spongebob {
namespace {

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::filesystem::path music_folder(const psprecomp::Runtime &rt) {
    return rt.translate_path("disc0:/PSP_GAME/USRDIR/sound/music");
}

std::mutex g_mutex;
std::string g_playing;
std::string g_last_request;  // shuffle: one pick per start of a level's music
std::string g_last_pick;
std::chrono::steady_clock::time_point g_last_at;
constexpr std::size_t kVagHeader = 0x30u;
std::filesystem::path g_original;
std::string g_original_head;  // its first ADPCM bytes, to know it in memory
std::size_t g_original_size{};
std::string g_replacement;
std::shared_ptr<const std::string> g_replacement_data;  // ADPCM, without the header

}  // namespace

const std::vector<std::string> &level_music_tracks(const psprecomp::Runtime &rt) {
    static const std::vector<std::string> tracks = [&] {
        std::vector<std::string> found;
        std::error_code error;
        for (const auto &entry : std::filesystem::directory_iterator(music_folder(rt), error)) {
            const std::string name = entry.path().filename().string();
            if (entry.is_regular_file(error) && lower(name).ends_with(".wav")) found.push_back(name);
        }
        std::sort(found.begin(), found.end(), [](const std::string &a, const std::string &b) { return lower(a) < lower(b); });
        return found;
    }();
    return tracks;
}

std::string level_music_title(const std::string &file) {
    static const std::pair<const char *, const char *> known[] = {
        {"hub_bgm2", "SpongeBob's house"},
        {"memobj_music", "Memory objects"},
        {"sl01_bgm", "Level 1, Jellyfish Fields (first version)"},
        {"sl01_bgm2", "Level 1, Jellyfish Fields"},
        {"sl02_bgm2", "Level 2, Sandy's treedome"},
        {"sl03_bgm2", "Level 3, Bikini Bottom"},
        {"sbb1_bgm_16b", "Level 4, Pretending to be tuff (boss)"},
        {"sl04_bgm2", "Level 5, Becoming a fry cook"},
        {"sl05_bgm2", "Level 6, Santa! Santa!! SANTA!!!"},
        {"sl06_bgm2", "Level 7, Mermaidman and Barnacleboy"},
        {"sbb2_bgm2", "Level 8, Squidward's patty (boss)"},
        {"sl07_bgm2", "Level 9, Rock Bottom"},
        {"sl08_bgm2", "Level 10, Kara-TAY with Sandy"},
        {"sl09_bgm2", "Level 11, Krusty Krab"},
        {"sbb3_bgm2", "Level 12, Plankton (final boss)"},
    };
    const std::string stem = lower(std::filesystem::path(file).stem().string());
    for (const auto &[code, title] : known)
        if (stem == code) return title;
    return std::filesystem::path(file).stem().string();
}

std::filesystem::path level_music_file(const psprecomp::Runtime &rt, const std::string &guest_path) {
    const std::string path = lower(guest_path);
    const auto slash = path.find_last_of("/:");
    const std::string name = path.substr(slash == std::string::npos ? 0u : slash + 1u);
    if (path.find("sound/music/") == std::string::npos || !name.ends_with(".wav")) return {};
    const std::lock_guard lock(g_mutex);
    const std::string &choice = spongebob_render_configuration().audio.level_music;
    const auto &tracks = level_music_tracks(rt);
    const bool in_level = level_main_game(const_cast<psprecomp::Runtime &>(rt).memory()) != 0u;
    std::string pick;
    if (!coop_online() && in_level && !choice.empty() && !tracks.empty()) {
        if (lower(choice) == "shuffle") {
            // The game asks for the size, then opens it: the same pick for both.
            const auto now = std::chrono::steady_clock::now();
            if (name != g_last_request || now - g_last_at > std::chrono::seconds(5)) {
                static std::mt19937 random{std::random_device{}()};
                std::vector<std::string> others;
                for (const std::string &track : tracks)
                    if (lower(track) != g_last_pick && lower(track) != name) others.push_back(track);
                g_last_pick = others.empty() ? lower(tracks.front()) : lower(others[random() % others.size()]);
            }
            g_last_request = name;
            g_last_at = now;
            pick = g_last_pick;
        } else {
            pick = choice;
        }
    }
    std::string replacement;
    for (const std::string &track : tracks) {
        if (!pick.empty() && lower(track) == lower(pick) && lower(track) != name) replacement = track;
        if (lower(track) == name) g_original = music_folder(rt) / track;
    }
    // The game keeps its own file (its memory must not change: a bigger file
    // leaves the next level without room); the mixer plays the other one in
    // its place (level_music_replacement).
    g_replacement.clear();
    g_replacement_data.reset();
    g_original_head.clear();
    if (!replacement.empty()) {
        const auto read = [](const std::filesystem::path &file) {
            std::ifstream in(file, std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in), {});
        };
        const std::string original = read(g_original), other = read(music_folder(rt) / replacement);
        if (original.size() > kVagHeader + 64u && other.size() > kVagHeader + 16u) {
            g_original_head = original.substr(kVagHeader, 64u);
            g_original_size = original.size() - kVagHeader;
            g_replacement = replacement;
            g_replacement_data = std::make_shared<const std::string>(other.substr(kVagHeader));
        }
    }
    const std::string playing = g_replacement.empty() ? name : g_replacement;
    if (lower(playing) != lower(g_playing)) {
        if (!g_replacement.empty()) std::cerr << "[music] " << name << " -> " << playing << "\n";
        g_playing = playing;
    }
    return {};
}

std::shared_ptr<const std::string> level_music_replacement(const psprecomp::GuestMemory &memory, std::uint32_t address,
                                                           std::int32_t size) {
    const std::lock_guard lock(g_mutex);
    if (!g_replacement_data || g_original_head.empty() || size <= 0) return {};
    if (static_cast<std::size_t>(size) + 64u < g_original_size || !memory.contains(address, 64u)) return {};
    for (std::size_t i = 0u; i < g_original_head.size(); ++i)
        if (memory.aot_load8(address + static_cast<std::uint32_t>(i)) != static_cast<unsigned char>(g_original_head[i])) return {};
    return g_replacement_data;
}

std::string level_music_playing() {
    const std::lock_guard lock(g_mutex);
    return g_playing;
}

}  // namespace spongebob
