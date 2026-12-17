#include "spongebob_speedrun.hpp"

#include "game/spongebob_player.hpp"
#include "spongebob_achievements.hpp"
#include "spongebob_level.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_world.hpp"

#include <imgui.h>

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
using socket_t = SOCKET;
constexpr socket_t kNoSocket = INVALID_SOCKET;
#else
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kNoSocket = -1;
#endif

namespace spongebob {
namespace g = game;
namespace {

using Clock = std::chrono::steady_clock;

enum class State { Waiting, Running, Finished };

struct Split {
    std::string level;   // the level that was left ("hub", "sl01"...)
    double real{};       // run time at the split, seconds
    double no_loads{};
};

std::mutex g_mutex;
State g_state = State::Waiting;
Clock::time_point g_started{};
Clock::time_point g_last_tick{};
double g_no_loads = 0.0;     // seconds in a level (no menus, movies or loading)
double g_finished_real = 0.0;
std::string g_level;         // the level being timed
double g_level_started = 0.0;  // run time when it began
std::vector<Split> g_splits;
bool g_reset_request = false;

std::string read_text(const psprecomp::GuestMemory &mem, std::uint32_t at, std::size_t limit = 32u) {
    std::string out;
    for (std::size_t i = 0; i < limit; ++i) {
        const char c = static_cast<char>(mem.load8(at + static_cast<std::uint32_t>(i)));
        if (c == '\0') break;
        out.push_back(c);
    }
    return out;
}

std::string format_time(double seconds, bool tenths = true) {
    if (seconds < 0.0) seconds = 0.0;
    const auto total = static_cast<long long>(seconds * 100.0);
    const long long h = total / 360000, m = total / 6000 % 60, s = total / 100 % 60, cs = total % 100;
    char text[32];
    if (h > 0) std::snprintf(text, sizeof text, "%lld:%02lld:%02lld.%02lld", h, m, s, cs);
    else std::snprintf(text, sizeof text, "%lld:%02lld.%02lld", m, s, cs);
    if (!tenths) text[std::string(text).size() - 3] = '\0';
    return text;
}

std::string level_title(const std::string &code) {
    if (const LevelInfo *info = level_info(code); info != nullptr) {
        if (info->number > 0) return std::to_string(info->number) + ". " + info->title;
        return info->title;
    }
    return code;
}

// LiveSplit Server: one line per command over TCP (default port 16834).
class LiveSplit {
public:
    void send(const std::string &command) {
        const std::string &address = spongebob_render_configuration().speedrun.livesplit;
        if (address.empty()) return;
        if (sock_ == kNoSocket && !connect(address)) return;
        const std::string line = command + "\r\n";
        if (::send(sock_, line.data(), static_cast<int>(line.size()), 0) < 0) {
            close();
            if (connect(address)) ::send(sock_, line.data(), static_cast<int>(line.size()), 0);
        }
    }

private:
    bool connect(const std::string &address) {
        const auto now = Clock::now();
        if (now - last_try_ < std::chrono::seconds(5)) return false;  // do not stall the game retrying
        last_try_ = now;
#if defined(_WIN32)
        static const bool started = [] {
            WSADATA data;
            return WSAStartup(MAKEWORD(2, 2), &data) == 0;
        }();
        if (!started) return false;
#endif
        std::string host = address, port = "16834";
        if (const auto colon = address.rfind(':'); colon != std::string::npos) {
            host = address.substr(0u, colon);
            port = address.substr(colon + 1u);
        }
        addrinfo hints{};
        hints.ai_family = AF_UNSPEC;
        hints.ai_socktype = SOCK_STREAM;
        addrinfo *found = nullptr;
        if (getaddrinfo(host.c_str(), port.c_str(), &hints, &found) != 0 || found == nullptr) return false;
        for (addrinfo *at = found; at != nullptr; at = at->ai_next) {
            sock_ = ::socket(at->ai_family, at->ai_socktype, at->ai_protocol);
            if (sock_ == kNoSocket) continue;
            if (::connect(sock_, at->ai_addr, static_cast<int>(at->ai_addrlen)) == 0) break;
            close();
        }
        freeaddrinfo(found);
        if (sock_ != kNoSocket) std::cerr << "[speedrun] LiveSplit connected (" << address << ")\n";
        return sock_ != kNoSocket;
    }
    void close() {
        if (sock_ == kNoSocket) return;
#if defined(_WIN32)
        closesocket(sock_);
#else
        ::close(sock_);
#endif
        sock_ = kNoSocket;
    }
    socket_t sock_ = kNoSocket;
    Clock::time_point last_try_{};
};
LiveSplit g_livesplit;

double run_time(Clock::time_point now) {
    if (g_state == State::Waiting) return 0.0;
    if (g_state == State::Finished) return g_finished_real;
    return std::chrono::duration<double>(now - g_started).count();
}

std::string game_time_command() { return "setgametime " + format_time(g_no_loads); }

}  // namespace

bool apply_speedrun_key(SpeedrunConfiguration &settings, const std::string &key, const std::string &value) {
    std::string v = value;
    for (char &c : v) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    const auto boolean = [&](bool &out) {
        if (v == "1" || v == "true" || v == "on" || v == "yes") out = true;
        else if (v == "0" || v == "false" || v == "off" || v == "no") out = false;
        else return false;
        return true;
    };
    if (key == "timer") return boolean(settings.timer);
    if (key == "splits") return boolean(settings.splits);
    if (key == "livesplit") {
        settings.livesplit = value;
        return true;
    }
    return false;
}

void speedrun_tick(psprecomp::GuestMemory &mem) {
    const SpeedrunConfiguration &settings = spongebob_render_configuration().speedrun;
    const bool driving = settings.timer || !settings.livesplit.empty();
    const std::lock_guard lock(g_mutex);
    const Clock::time_point now = Clock::now();
    const double step = g_last_tick == Clock::time_point{} ? 0.0 : std::chrono::duration<double>(now - g_last_tick).count();
    g_last_tick = now;
    if (g_reset_request) {
        g_reset_request = false;
        g_state = State::Waiting;
        g_splits.clear();
        g_no_loads = 0.0;
        g_level.clear();
        g_livesplit.send("reset");
        achievements_note_speedrun(false);
        std::cerr << "[speedrun] reset\n";
    }
    if (!driving) return;

    const bool in_level = level_main_game(mem) != 0u && g::find_player(mem) != 0u;
    const std::string level = world_level_name();
    const std::uint32_t session = mem.load32(g::kGameSessionPtr);
    const std::string movie = session != 0u ? read_text(mem, session + g::kSessionMovie) : std::string{};

    switch (g_state) {
    case State::Waiting:
        if (in_level && !level.empty()) {
            g_state = State::Running;
            g_started = now;
            g_no_loads = 0.0;
            g_level = level;
            g_level_started = 0.0;
            g_splits.clear();
            g_livesplit.send("starttimer");
            achievements_note_speedrun(true);
            std::cerr << "[speedrun] start in " << level << "\n";
        }
        break;
    case State::Running: {
        // A long gap is a pause or a hitch, not play. Known gap: a level's own
        // loading runs with the main game mode already up, so it still counts.
        if (in_level && step < 1.0) g_no_loads += step;
        const double real = run_time(now);
        if (!level.empty() && level != g_level) {
            g_splits.push_back(Split{g_level, real, g_no_loads});
            g_livesplit.send(game_time_command());
            g_livesplit.send("split");
            std::cerr << "[speedrun] split " << g_level << " " << format_time(real) << " (" << format_time(g_no_loads)
                      << " without loads)\n";
            g_level = level;
            g_level_started = real;
        }
        if (movie.rfind("gameoutro", 0u) == 0u) {  // the ending
            g_splits.push_back(Split{g_level, real, g_no_loads});
            g_finished_real = real;
            g_state = State::Finished;
            g_livesplit.send(game_time_command());
            g_livesplit.send("split");
            std::cerr << "[speedrun] finished " << format_time(real) << " (" << format_time(g_no_loads)
                      << " without loads)\n";
        }
        break;
    }
    case State::Finished: break;
    }
}

bool speedrun_overlay_visible() { return spongebob_render_configuration().speedrun.timer; }

void speedrun_overlay() {
    const SpeedrunConfiguration &settings = spongebob_render_configuration().speedrun;
    if (!settings.timer) return;
    const std::lock_guard lock(g_mutex);
    const double real = run_time(Clock::now());
    const ImGuiIO &io = ImGui::GetIO();
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x - 12.0f, 12.0f), ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::Begin("##speedrun", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoSavedSettings);
    ImGui::SetWindowFontScale(1.6f);
    const ImVec4 color = g_state == State::Finished ? ImVec4(1.0f, 0.85f, 0.2f, 1.0f)
                         : g_state == State::Running ? ImVec4(0.4f, 1.0f, 0.5f, 1.0f)
                                                     : ImVec4(0.7f, 0.7f, 0.7f, 1.0f);
    ImGui::TextColored(color, "%s", format_time(real).c_str());
    ImGui::SetWindowFontScale(1.0f);
    ImGui::TextDisabled("without loads %s", format_time(g_no_loads).c_str());
    if (g_state == State::Waiting) ImGui::TextDisabled("starts with the next level");
    if (settings.splits && g_state != State::Waiting) {
        ImGui::Separator();
        const std::size_t first = g_splits.size() > 6u ? g_splits.size() - 6u : 0u;
        double previous = first > 0u ? g_splits[first - 1u].real : 0.0;
        for (std::size_t i = first; i < g_splits.size(); ++i) {
            ImGui::Text("%-22s %8s", level_title(g_splits[i].level).substr(0u, 22u).c_str(),
                        format_time(g_splits[i].real - previous, false).c_str());
            previous = g_splits[i].real;
        }
        if (g_state == State::Running)
            ImGui::TextColored(ImVec4(0.6f, 0.8f, 1.0f, 1.0f), "%-22s %8s", level_title(g_level).substr(0u, 22u).c_str(),
                               format_time(real - g_level_started, false).c_str());
    }
    ImGui::End();
}

void speedrun_menu() {
    SpeedrunConfiguration &settings = spongebob_render_configuration_mutable().speedrun;
    ImGui::SeparatorText("Speedrun");
    if (ImGui::Checkbox("Timer on screen", &settings.timer))
        save_spongebob_setting("Speedrun", "Timer", settings.timer ? "true" : "false");
    ImGui::SetItemTooltip("Starts when a level begins (New Game for a full run), splits at every level change\n"
                          "and stops at the ending. 'Without loads' leaves out menus, movies and loading.");
    ImGui::SameLine();
    if (ImGui::Checkbox("Splits", &settings.splits))
        save_spongebob_setting("Speedrun", "Splits", settings.splits ? "true" : "false");
    ImGui::SameLine();
    if (ImGui::Button("Reset timer")) {
        const std::lock_guard lock(g_mutex);
        g_reset_request = true;
    }
    static char address[96] = {};
    static bool filled = false;
    if (!filled) {
        std::snprintf(address, sizeof address, "%s", settings.livesplit.c_str());
        filled = true;
    }
    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::InputTextWithHint("LiveSplit server", "off  (e.g. localhost:16834)", address, sizeof address))
        settings.livesplit = address;
    if (ImGui::IsItemDeactivatedAfterEdit()) save_spongebob_setting("Speedrun", "LiveSplit", settings.livesplit);
    ImGui::SetItemTooltip("In LiveSplit: right click > Control > Start TCP Server. Ocean Crab then starts,\n"
                          "splits and resets it, and sends the time without loads (compare against Game Time).");
}

}  // namespace spongebob
