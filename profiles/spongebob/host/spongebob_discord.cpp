#include "spongebob_discord.hpp"

#include "spongebob_coop.hpp"
#include "spongebob_puppet.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_world.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iostream>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <cerrno>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#endif

#ifndef OCEANCRAB_VERSION
#define OCEANCRAB_VERSION "dev"
#endif
#ifndef OCEANCRAB_DISCORD_APP_ID
#define OCEANCRAB_DISCORD_APP_ID ""
#endif

namespace spongebob {
namespace {

using Clock = std::chrono::steady_clock;

// Discord's IPC frames: u32 opcode, u32 length (little endian), then JSON.
enum Op : std::uint32_t { kHandshake = 0, kFrame = 1, kClose = 2, kPing = 3, kPong = 4 };

struct Level {
    const char *code;
    const char *title;  // the game's own name for it (strdb_en.pkg, NAM_*)
    int number;         // story order, 0 = not a story level
};
// The story order is the level select's (Act 1-3); sl07 is the ninth.
constexpr std::array kLevels{
    Level{"hub", "Home Sweet Home!", 0},
    Level{"sl01", "Fun times jellyfishing with Patrick", 1},
    Level{"sl02", "Meeting Sandy Cheeks!", 2},
    Level{"sl03", "Bikini Bottom", 3},
    Level{"sbb1", "Pretending to be tuff with Patrick", 4},
    Level{"sl04", "Becoming a FRY COOK!!!", 5},
    Level{"sl05", "Santa! Santa!! SANTA!!!", 6},
    Level{"sl06", "Meeting Mermaidman and Barnacleboy!", 7},
    Level{"sbb2", "Squidward's first yummy Krabby Patty", 8},
    Level{"sl07", "24 hours of Fun at the Krusty Krab with Squidward", 9},
    Level{"sl08", "Kara-TAY with Sandy!", 10},
    Level{"sl09", "Krusty Krab", 11},
    Level{"sbb3", "Hey that's not your formula, Plankton!", 12},
};
constexpr int kStoryLevels = 12;

struct Presence {
    std::string details;
    std::string state;
    bool operator==(const Presence &) const = default;
};

// Shared between the game's thread and the worker; guarded by g_mutex.
std::mutex g_mutex;
std::condition_variable g_wake;
Presence g_presence;
std::uint64_t g_presence_version{0u};
bool g_enabled{false};
bool g_stop{false};
std::string g_status{"Off"};
std::thread g_worker;
std::once_flag g_started;
std::int64_t g_start_time{0};

bool log_enabled() {
    static const bool on = std::getenv("PSPRECOMP_DISCORD_LOG") != nullptr;
    return on;
}

void set_status(std::string status) {
    std::lock_guard lock(g_mutex);
    if (log_enabled() && status != g_status) std::cerr << "[discord] " << status << "\n";
    g_status = std::move(status);
}

std::string json_string(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        default:
            if (static_cast<unsigned char>(c) < 0x20u) continue;
            out += c;
        }
    }
    return out + "\"";
}

// `"key":"value"` from a flat reply; "" when missing.
std::string json_field(const std::string &json, std::string_view key) {
    const std::string needle = "\"" + std::string(key) + "\"";
    const std::size_t at = json.find(needle);
    if (at == std::string::npos) return {};
    std::size_t begin = at + needle.size();
    while (begin < json.size() && (json[begin] == ' ' || json[begin] == ':')) ++begin;
    if (begin >= json.size() || json[begin] != '"') return {};
    ++begin;
    const std::size_t end = json.find('"', begin);
    return end == std::string::npos ? std::string{} : json.substr(begin, end - begin);
}

std::uint32_t process_id() {
#ifdef _WIN32
    return static_cast<std::uint32_t>(GetCurrentProcessId());
#else
    return static_cast<std::uint32_t>(getpid());
#endif
}

// One connection to the Discord app.
class Pipe {
public:
    ~Pipe() { close(); }

    bool open() {
        close();
        if (const char *path = std::getenv("PSPRECOMP_DISCORD_IPC"); path != nullptr && *path != '\0')
            return open_path(path);
#ifdef _WIN32
        for (int i = 0; i < 10; ++i)
            if (open_path("\\\\.\\pipe\\discord-ipc-" + std::to_string(i))) return true;
#else
        // Where the Discord app (and its Flatpak/Snap packages, and Vesktop) put the socket.
        std::vector<std::string> folders;
        for (const char *name : {"XDG_RUNTIME_DIR", "TMPDIR", "TMP", "TEMP"})
            if (const char *dir = std::getenv(name); dir != nullptr && *dir != '\0') folders.emplace_back(dir);
        folders.emplace_back("/tmp");
        for (const std::string &folder : folders)
            for (const char *sub : {"", "app/com.discordapp.Discord/", "snap.discord/", ".flatpak/dev.vencord.Vesktop/xdg-run/"})
                for (int i = 0; i < 10; ++i)
                    if (open_path(folder + "/" + sub + "discord-ipc-" + std::to_string(i))) return true;
#endif
        return false;
    }

    void close() {
#ifdef _WIN32
        if (handle_ != INVALID_HANDLE_VALUE) CloseHandle(handle_);
        handle_ = INVALID_HANDLE_VALUE;
#else
        if (fd_ >= 0) ::close(fd_);
        fd_ = -1;
#endif
        buffer_.clear();
    }

    [[nodiscard]] bool is_open() const {
#ifdef _WIN32
        return handle_ != INVALID_HANDLE_VALUE;
#else
        return fd_ >= 0;
#endif
    }

    bool send(std::uint32_t op, const std::string &json) {
        std::string frame(8u, '\0');
        const auto length = static_cast<std::uint32_t>(json.size());
        for (int i = 0; i < 4; ++i) {
            frame[i] = static_cast<char>(op >> (8 * i));
            frame[4 + i] = static_cast<char>(length >> (8 * i));
        }
        frame += json;
        if (log_enabled() && op != kPong) std::cerr << "[discord] send " << op << " " << json << "\n";
        std::size_t sent = 0u;
        while (sent < frame.size()) {
#ifdef _WIN32
            DWORD wrote = 0;
            if (!WriteFile(handle_, frame.data() + sent, static_cast<DWORD>(frame.size() - sent), &wrote, nullptr)) return false;
            sent += wrote;
#else
            const ssize_t wrote = ::send(fd_, frame.data() + sent, frame.size() - sent, MSG_NOSIGNAL);
            if (wrote < 0 && errno == EINTR) continue;
            if (wrote <= 0) return false;
            sent += static_cast<std::size_t>(wrote);
#endif
        }
        return true;
    }

    // The next whole frame, without waiting. False when none is there; `closed` when the
    // other side went away.
    bool receive(std::uint32_t &op, std::string &json, bool &closed) {
        closed = false;
        char chunk[4096];
        for (;;) {
#ifdef _WIN32
            DWORD available = 0;
            if (!PeekNamedPipe(handle_, nullptr, 0, nullptr, &available, nullptr)) { closed = true; break; }
            if (available == 0) break;
            DWORD got = 0;
            if (!ReadFile(handle_, chunk, std::min<DWORD>(available, sizeof chunk), &got, nullptr) || got == 0) { closed = true; break; }
            buffer_.append(chunk, got);
#else
            const ssize_t got = ::recv(fd_, chunk, sizeof chunk, MSG_DONTWAIT);
            if (got == 0) { closed = true; break; }
            if (got < 0) {
                if (errno == EINTR) continue;
                if (errno != EAGAIN && errno != EWOULDBLOCK) closed = true;
                break;
            }
            buffer_.append(chunk, static_cast<std::size_t>(got));
#endif
        }
        if (buffer_.size() < 8u) return false;
        const auto word = [&](std::size_t at) {
            std::uint32_t value = 0u;
            for (int i = 3; i >= 0; --i) value = (value << 8) | static_cast<unsigned char>(buffer_[at + i]);
            return value;
        };
        const std::uint32_t length = word(4u);
        if (length > (1u << 20)) { closed = true; return false; }
        if (buffer_.size() < 8u + length) return false;
        op = word(0u);
        json = buffer_.substr(8u, length);
        buffer_.erase(0u, 8u + length);
        closed = false;
        return true;
    }

private:
    bool open_path(const std::string &path) {
#ifdef _WIN32
        const int wide_length = MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, nullptr, 0);
        std::wstring wide(static_cast<std::size_t>(wide_length), L'\0');
        MultiByteToWideChar(CP_UTF8, 0, path.c_str(), -1, wide.data(), wide_length);
        handle_ = CreateFileW(wide.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        return handle_ != INVALID_HANDLE_VALUE;
#else
        sockaddr_un address{};
        if (path.size() >= sizeof address.sun_path) return false;
        address.sun_family = AF_UNIX;
        std::memcpy(address.sun_path, path.c_str(), path.size() + 1u);
        fd_ = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (fd_ < 0) return false;
        if (::connect(fd_, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        return true;
#endif
    }

#ifdef _WIN32
    HANDLE handle_{INVALID_HANDLE_VALUE};
#else
    int fd_{-1};
#endif
    std::string buffer_;
};

std::string activity_json(const Presence &presence, std::uint64_t nonce) {
    std::string activity = "{";
    if (!presence.details.empty()) activity += "\"details\":" + json_string(presence.details) + ",";
    if (!presence.state.empty()) activity += "\"state\":" + json_string(presence.state) + ",";
    activity += "\"timestamps\":{\"start\":" + std::to_string(g_start_time) + "},";
    activity += "\"assets\":{\"large_image\":\"logo\",\"large_text\":\"Ocean Crab " OCEANCRAB_VERSION "\"}}";
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(process_id()) + ",\"activity\":" + activity +
           "},\"nonce\":\"" + std::to_string(nonce) + "\"}";
}

std::string clear_json(std::uint64_t nonce) {
    return "{\"cmd\":\"SET_ACTIVITY\",\"args\":{\"pid\":" + std::to_string(process_id()) + "},\"nonce\":\"" +
           std::to_string(nonce) + "\"}";
}

void worker() {
    Pipe pipe;
    bool ready = false;          // Discord answered the handshake
    bool shown = false;          // an activity is on Discord now
    std::uint64_t sent_version = 0u;
    std::uint64_t nonce = 0u;
    Clock::time_point next_connect{};
    Clock::time_point last_send{};
    // Discord takes 5 activity updates every 20 s; the newest one wins in between.
    constexpr auto kMinGap = std::chrono::seconds(4);

    const auto disconnect = [&](std::string why, std::chrono::seconds retry) {
        pipe.close();
        ready = false;
        shown = false;
        next_connect = Clock::now() + retry;
        set_status(std::move(why));
    };

    for (;;) {
        Presence presence;
        std::uint64_t version = 0u;
        bool enabled = false;
        {
            std::unique_lock lock(g_mutex);
            g_wake.wait_for(lock, std::chrono::milliseconds(500), [] { return g_stop; });
            if (g_stop) break;
            presence = g_presence;
            version = g_presence_version;
            enabled = g_enabled;
        }
        const Clock::time_point now = Clock::now();

        if (!enabled) {
            if (pipe.is_open()) {
                if (shown) pipe.send(kFrame, clear_json(++nonce));
                pipe.close();
            }
            ready = shown = false;
            sent_version = 0u;
            next_connect = {};
            set_status("Off");
            continue;
        }

        if (!pipe.is_open()) {
            if (now < next_connect) continue;
            if (!pipe.open()) {
                disconnect("Discord is not running", std::chrono::seconds(15));
                continue;
            }
            sent_version = 0u;
            if (!pipe.send(kHandshake, "{\"v\":1,\"client_id\":\"" OCEANCRAB_DISCORD_APP_ID "\"}")) {
                disconnect("Discord did not answer", std::chrono::seconds(15));
                continue;
            }
            set_status("Connecting to Discord");
        }

        std::uint32_t op = 0u;
        std::string json;
        bool closed = false;
        while (pipe.receive(op, json, closed)) {
            if (log_enabled()) std::cerr << "[discord] got " << op << " " << json << "\n";
            if (op == kPing) pipe.send(kPong, json);
            else if (op == kClose) closed = true;
            else if (op == kFrame && json_field(json, "evt") == "READY") {
                ready = true;
                set_status("Showing on Discord");
            } else if (op == kFrame && json_field(json, "evt") == "ERROR") {
                set_status("Discord refused: " + json_field(json, "message"));
            }
            if (closed) break;
        }
        if (closed) {
            const std::string message = json_field(json, "message");
            disconnect(message.empty() ? "Discord closed the connection" : "Discord: " + message, std::chrono::seconds(15));
            continue;
        }

        if (ready && version != sent_version && now - last_send >= kMinGap) {
            if (!pipe.send(kFrame, activity_json(presence, ++nonce))) {
                disconnect("Discord closed the connection", std::chrono::seconds(5));
                continue;
            }
            sent_version = version;
            last_send = now;
            shown = true;
        }
    }

    if (pipe.is_open() && shown) pipe.send(kFrame, clear_json(++nonce));
}

void start_worker() {
    std::call_once(g_started, [] { g_worker = std::thread(worker); });
}

bool headless_test_run() {
    for (const char *name : {"PSPRECOMP_INPUT_SCRIPT", "PSPRECOMP_INPUT_REPLAY", "PSPRECOMP_SIMULATE_BUTTON"})
        if (const char *value = std::getenv(name); value != nullptr && *value != '\0') return true;
    return false;
}

// Whether the build and this run allow it at all (the setting aside).
bool allowed() {
    static const bool ok = [] {
        if (std::string_view(OCEANCRAB_DISCORD_APP_ID).empty()) return false;
        if (const char *value = std::getenv("PSPRECOMP_DISCORD"); value != nullptr && *value != '\0')
            return std::string_view(value) != "0";
        return !headless_test_run();
    }();
    return ok;
}

std::string coop_label() {
    // Only once player 2 is in the world (local co-op waits for the next level load).
    const CoopStatus &coop = coop_status();
    if (coop.phase != CoopPhase::Playing || puppet_status().entity == 0u) return "Solo";
    switch (coop.role) {
    case CoopRole::Local: return "Local co-op";
    case CoopRole::Host:
    case CoopRole::Join: return "Online co-op";
    default: return "Solo";
    }
}

Presence presence_now() {
    Presence presence;
    const std::string code = world_level_name();
    presence.state = coop_label();
    if (code.empty()) {
        presence.details = "In the menus";
        return presence;
    }
    for (const Level &level : kLevels) {
        if (code != level.code) continue;
        presence.details = level.title;
        if (level.number > 0)
            presence.state = "Level " + std::to_string(level.number) + " of " + std::to_string(kStoryLevels) + " · " + presence.state;
        return presence;
    }
    presence.details = "Exploring Bikini Bottom";
    return presence;
}

}  // namespace

void discord_tick(psprecomp::Runtime &, std::uint64_t frame) {
    if (!allowed()) return;
    static bool first = true;
    if (first) {
        first = false;
        g_start_time = static_cast<std::int64_t>(std::time(nullptr));
        discord_set_enabled(spongebob_render_configuration().discord.rich_presence);
    }
    if (frame % 30u != 0u) return;  // the level and co-op change rarely
    Presence presence = presence_now();
    std::lock_guard lock(g_mutex);
    if (presence == g_presence) return;
    g_presence = std::move(presence);
    ++g_presence_version;
    g_wake.notify_all();
}

void discord_set_enabled(bool enabled) {
    if (!allowed()) return;
    start_worker();
    std::lock_guard lock(g_mutex);
    g_enabled = enabled;
    g_wake.notify_all();
}

bool discord_enabled() noexcept {
    std::lock_guard lock(g_mutex);
    return g_enabled;
}

std::string discord_status() {
    if (std::string_view(OCEANCRAB_DISCORD_APP_ID).empty()) return "Not in this build";
    if (!allowed()) return "Off for this run (PSPRECOMP_DISCORD)";
    std::lock_guard lock(g_mutex);
    return g_status;
}

void discord_shutdown() {
    {
        std::lock_guard lock(g_mutex);
        g_stop = true;
        g_wake.notify_all();
    }
    if (g_worker.joinable()) g_worker.join();
}

}  // namespace spongebob
