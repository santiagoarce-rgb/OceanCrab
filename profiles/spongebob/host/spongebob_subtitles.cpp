#include "spongebob_subtitles.hpp"

#include "spongebob_render_config.hpp"

#include "psprecomp/runtime.hpp"

#include <imgui.h>

#include "fonts/subtitle_font.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <map>
#include <mutex>
#include <set>

namespace spongebob {
namespace fs = std::filesystem;
namespace {

using Clock = std::chrono::steady_clock;

std::mutex g_mutex;
std::string g_text;      // shown now ("" = nothing)
Clock::time_point g_until{};
std::string g_last_voice;  // the game asks for the size, then opens: one subtitle
Clock::time_point g_last_at{};

struct Language {
    std::map<std::string, std::string> lines;  // VOICE (uppercase) -> text
    fs::file_time_type stamp{};
    bool loaded{false};
};
std::map<std::string, Language> g_languages;  // "en", "de"
bool g_templates_checked = false;
ImFont *g_font = nullptr;  // Roboto Medium, rasterized large so it stays sharp when scaled

std::string upper(std::string text) {
    for (char &c : text) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    return text;
}

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

// Who speaks, from the pieces of the file name (HM_SL1_SB_L1: SpongeBob).
std::string speaker_guess(const std::string &voice) {
    static const std::array<std::pair<const char *, const char *>, 9> kSpeakers{{
        {"SB", "SpongeBob"}, {"PK", "Patrick"}, {"PAT", "Patrick"}, {"SQD", "Squidward"}, {"SAN", "Sandy"},
        {"SC", "Sandy"}, {"KRB", "Mr. Krabs"}, {"PLK", "Plankton"}, {"PL", "Plankton"},
    }};
    std::size_t start = 0u;
    while (start <= voice.size()) {
        std::size_t end = voice.find('_', start);
        if (end == std::string::npos) end = voice.size();
        const std::string piece = voice.substr(start, end - start);
        for (const auto &[code, name] : kSpeakers)
            if (piece == code) return name;
        start = end + 1u;
    }
    return {};
}

// en.txt / de.txt with every voice of the disc and no text, on the first run.
void write_templates(const psprecomp::Runtime &rt, const fs::path &folder) {
    std::error_code error;
    fs::create_directories(folder, error);
    const fs::path sound = const_cast<psprecomp::Runtime &>(rt).translate_path("disc0:/PSP_GAME/USRDIR/sound");
    std::map<std::string, std::set<std::string>> voices;  // language -> names
    for (const auto &level : fs::directory_iterator(sound, error)) {
        const std::string dir = lower(level.path().filename().string());
        const auto underscore = dir.find_last_of('_');
        if (!level.is_directory() || underscore == std::string::npos) continue;
        const std::string language = dir.substr(underscore + 1u);
        if (language != "en" && language != "de") continue;
        for (const auto &file : fs::directory_iterator(level.path(), error))
            if (lower(file.path().extension().string()) == ".wav")
                voices[language].insert(upper(file.path().stem().string()));
    }
    for (const auto &[language, names] : voices) {
        const fs::path path = folder / (language + ".txt");
        if (fs::exists(path, error)) continue;
        std::ofstream out(path, std::ios::binary);
        out << "# Ocean Crab subtitles (" << language << "). One voice line per row:\n"
            << "#   VOICE<tab>text        e.g.  HM_SL1_SB_L1\tSpongeBob: ...\n"
            << "# Rows with no text show nothing. Lines starting with # are ignored.\n"
            << "# The guess of who speaks comes from the file name; edit it freely.\n"
            << "# Saved changes show up in the game right away.\n"
            << "# Ocean Crab ships no text: these are your own words.\n\n";
        for (const std::string &name : names) {
            const std::string who = speaker_guess(name);
            // The hub's conversations (HUB_DD*) already show in the game's dialogue box.
            if (name.rfind("HUB_DD", 0u) == 0u) out << "# (the game shows this one) ";
            out << name << '\t' << (who.empty() ? "" : who + ": ") << '\n';
        }
    }
    if (!voices.empty()) std::cerr << "[subtitles] templates written to " << folder.string() << "\n";
}

// The language's lines, read again when the file changes. Under g_mutex.
const Language &language_lines(const std::string &language) {
    Language &entry = g_languages[language];
    const fs::path path = subtitles_folder() / (language + ".txt");
    std::error_code error;
    const fs::file_time_type stamp = fs::last_write_time(path, error);
    if (error || (entry.loaded && stamp == entry.stamp)) return entry;
    entry.lines.clear();
    entry.stamp = stamp;
    entry.loaded = true;
    std::ifstream in(path, std::ios::binary);
    std::string line;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("\xEF\xBB\xBF", 0u) == 0u) line.erase(0u, 3u);
        if (line.empty() || line[0] == '#') continue;
        const auto tab = line.find('\t');
        if (tab == std::string::npos) continue;
        std::string text = line.substr(tab + 1u);
        while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) text.pop_back();
        // "Speaker:" alone is the template's guess, not a subtitle.
        if (text.empty() || text.back() == ':') continue;
        entry.lines[upper(line.substr(0u, tab))] = text;
    }
    std::cerr << "[subtitles] " << entry.lines.size() << " lines in " << path.string() << "\n";
    return entry;
}

// Seconds of a VAG file ("VAGp", big-endian data size at 0x0C and rate at 0x10).
double vag_seconds(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    unsigned char header[0x14]{};
    if (!in.read(reinterpret_cast<char *>(header), sizeof header) || header[0] != 'V' || header[1] != 'A' ||
        header[2] != 'G')
        return 3.0;
    const auto be = [&](int at) {
        return static_cast<std::uint32_t>(header[at]) << 24 | static_cast<std::uint32_t>(header[at + 1]) << 16 |
               static_cast<std::uint32_t>(header[at + 2]) << 8 | header[at + 3];
    };
    const std::uint32_t size = be(0x0C), rate = be(0x10);
    if (rate == 0u) return 3.0;
    return static_cast<double>(size) / 16.0 * 28.0 / static_cast<double>(rate);
}

}  // namespace

fs::path subtitles_folder() {
    const auto has_text = [](const char *text) { return text != nullptr && *text != '\0'; };
    if (const char *path = std::getenv("PSPRECOMP_SUBTITLES"); has_text(path)) return path;
#ifdef _WIN32
    if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) return fs::path(data) / "OceanCrab" / "subtitles";
#endif
    if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) return fs::path(data) / "oceancrab" / "subtitles";
    if (const char *home = std::getenv("HOME"); has_text(home))
        return fs::path(home) / ".local" / "share" / "oceancrab" / "subtitles";
    return "subtitles";
}

void subtitles_file_opened(const psprecomp::Runtime &rt, const std::string &guest_path) {
    const std::string path = lower(guest_path);
    if (!path.ends_with(".wav")) return;
    const auto sound = path.find("sound/");
    if (sound == std::string::npos) return;
    const auto slash = path.find('/', sound + 6u);
    if (slash == std::string::npos) return;
    const std::string level = path.substr(sound + 6u, slash - sound - 6u);  // hub_en
    const auto underscore = level.find_last_of('_');
    if (underscore == std::string::npos) return;
    const std::string language = level.substr(underscore + 1u);
    if (language != "en" && language != "de") return;
    if (!spongebob_render_configuration().accessibility.subtitles) return;
    const std::string voice = upper(fs::path(path.substr(slash + 1u)).stem().string());

    const std::lock_guard lock(g_mutex);
    if (!g_templates_checked) {
        g_templates_checked = true;
        write_templates(rt, subtitles_folder());
    }
    const Clock::time_point now = Clock::now();
    if (voice == g_last_voice && now - g_last_at < std::chrono::seconds(2)) return;
    g_last_voice = voice;
    g_last_at = now;
    static const bool log = std::getenv("PSPRECOMP_SUBTITLE_LOG") != nullptr;
    const Language &lines = language_lines(language);
    const auto found = lines.lines.find(voice);
    if (log) std::cerr << "[subtitles] " << voice << (found == lines.lines.end() ? " (no text)" : "") << "\n";
    if (found == lines.lines.end()) return;
    const double seconds =
        std::clamp(vag_seconds(const_cast<psprecomp::Runtime &>(rt).translate_path(guest_path)) + 0.4, 1.5, 12.0);
    g_text = found->second;
    g_until = now + std::chrono::milliseconds(static_cast<long long>(seconds * 1000.0));
}

void subtitles_load_font() {
    ImGuiIO &io = ImGui::GetIO();
    if (io.Fonts->Fonts.empty()) io.Fonts->AddFontDefault();  // the menu keeps ImGui's own font
    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.OversampleH = 2;
    std::snprintf(config.Name, sizeof config.Name, "Subtitles");
    // Latin-1 covers the German lines too.
    static const ImWchar kRanges[] = {0x0020, 0x00FF, 0x2010, 0x201F, 0x2026, 0x2026, 0};
    g_font = io.Fonts->AddFontFromMemoryTTF(const_cast<unsigned char *>(kSubtitleFont), sizeof kSubtitleFont, 40.0f,
                                            &config, kRanges);
}

bool subtitles_showing() {
    const std::lock_guard lock(g_mutex);
    return !g_text.empty() && Clock::now() < g_until;
}

void subtitles_overlay() {
    std::string text;
    {
        const std::lock_guard lock(g_mutex);
        if (g_text.empty()) return;
        if (Clock::now() >= g_until) {
            g_text.clear();
            return;
        }
        text = g_text;
    }
    const AccessibilityConfiguration &settings = spongebob_render_configuration().accessibility;
    if (!settings.subtitles) return;
    const ImGuiIO &io = ImGui::GetIO();
    // About 1/22 of the window's height at 100 %.
    const float size = std::max(12.0f, io.DisplaySize.y / 22.0f * static_cast<float>(settings.subtitle_size) / 100.0f);
    ImFont *font = g_font != nullptr ? g_font : ImGui::GetFont();
    const float wrap = io.DisplaySize.x * 0.7f;
    const ImVec2 extent = font->CalcTextSizeA(size, FLT_MAX, wrap, text.c_str());
    const float pad = size * 0.35f;
    const ImVec2 at((io.DisplaySize.x - extent.x) * 0.5f, io.DisplaySize.y * 0.88f - extent.y);
    ImDrawList *draw = ImGui::GetForegroundDrawList();
    draw->AddRectFilled(ImVec2(at.x - pad, at.y - pad), ImVec2(at.x + extent.x + pad, at.y + extent.y + pad),
                        IM_COL32(0, 0, 0, 170), pad);
    // A dark shadow keeps it readable over bright scenes even without the box.
    draw->AddText(font, size, ImVec2(at.x + size * 0.06f, at.y + size * 0.06f), IM_COL32(0, 0, 0, 220), text.c_str(),
                  nullptr, wrap);
    draw->AddText(font, size, at, IM_COL32(255, 255, 255, 255), text.c_str(), nullptr, wrap);
}

void subtitles_menu() {
    AccessibilityConfiguration &settings = spongebob_render_configuration_mutable().accessibility;
    ImGui::SeparatorText("Subtitles");
    if (ImGui::Checkbox("Subtitles for voice lines", &settings.subtitles))
        save_spongebob_setting("Accessibility", "Subtitles", settings.subtitles ? "true" : "false");
    ImGui::SetItemTooltip("The disc has no text for most voice lines, so the lines come from your own\n"
                          "files: en.txt / de.txt in the subtitles folder (written on the first voice,\n"
                          "listing every line with who speaks). Fill in the text; it shows up right away.");
    ImGui::BeginDisabled(!settings.subtitles);
    int size = settings.subtitle_size;
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::SliderInt("Subtitle size", &size, 50, 250, "%d%%")) settings.subtitle_size = size;
    if (ImGui::IsItemDeactivatedAfterEdit())
        save_spongebob_setting("Accessibility", "SubtitleSize", std::to_string(settings.subtitle_size));
    ImGui::EndDisabled();
    ImGui::TextDisabled("Folder: %s", subtitles_folder().string().c_str());
}

}  // namespace spongebob
