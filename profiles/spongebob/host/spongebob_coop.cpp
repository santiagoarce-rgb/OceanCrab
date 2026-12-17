#include "spongebob_coop.hpp"

#include "spongebob_appearance.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_input_script.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_rooms.hpp"
#include "spongebob_savedata.hpp"
#include "spongebob_world.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <filesystem>
#include <fstream>
#include <future>
#include <iostream>
#include <iterator>
#include <random>
#include <string_view>
#include <thread>
#include <type_traits>
#include <vector>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <process.h>
#define getpid _getpid
using socket_t = SOCKET;
constexpr socket_t kNoSocket = INVALID_SOCKET;
#else
#include <arpa/inet.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kNoSocket = -1;
#endif

namespace spongebob {
namespace {

namespace fs = std::filesystem;
using Clock = std::chrono::steady_clock;

// --- wire format -------------------------------------------------------------
// Little-endian plain structs. Bump kProtocol on any change.
constexpr std::uint32_t kMagic = 0x3243434Fu;  // "OCC2"
// Version of the messages below. Both computers must use the same one; bump it
// whenever anything that travels between them, or that changes the game's
// memory online, changes. History:
//   10  right-stick camera in the pads
//   11  gadgets react to player 2, who takes damage
//   12  a camera per player, and cheats online
//   13  split-screen camera swaps its eye-follow pointer
//   14  checkpoint and level select events
//   15  photo mode freezes the world
//   16  the cut levels join the level select
//   17  the mini games join the level select
//   18  Rock Bottom's beta scenery in the level select
//   19  the object distance joins the Welcome; the scenery distance moves the engine's view distance
constexpr std::uint16_t kProtocol = 19u;
enum Type : std::uint16_t { kHello = 1u, kWelcome, kChunk, kInput, kBye, kPunch };

struct Header {
    std::uint32_t magic{kMagic};
    std::uint16_t protocol{kProtocol};
    std::uint16_t type{};
    std::uint64_t session{};  // chosen by the host; 0 = not known yet
};

struct Hello {  // guest -> host, until the session starts
    Header header{.type = kHello};
    std::uint64_t send_time{}, echo_time{};
    char build[16]{};
    char name[16]{};
    std::array<PlayerColors, 2> colors{};
};

struct Welcome {  // host -> guest
    Header header{.type = kWelcome};
    std::uint64_t send_time{}, echo_time{};
    char build[16]{};
    char name[16]{};
    PlayerColors colors{};
    std::uint32_t ready{};  // the fields below are final, and the chunks follow
    std::uint32_t delay{};
    std::uint32_t frame_rate{}, draw_distance{};
    std::uint32_t save_bytes{};
    std::uint32_t own_cameras{};  // 1: each player has a camera ([Coop] Camera = split); 0: one shared
    std::uint32_t object_distance{};  // the host's Rendering.ObjectDistance, resolved (never 0)
};

constexpr std::size_t kChunkBytes = 1024u;
struct Chunk {  // host -> guest: a piece of the host's save
    Header header{.type = kChunk};
    std::uint32_t index{}, size{};
    std::uint8_t data[kChunkBytes]{};
};

struct Pad {
    std::uint16_t buttons{};
    std::uint8_t x{128u}, y{128u};
    std::uint8_t camera_x{128u}, camera_y{128u};  // the right stick (spongebob_camera_stick.hpp)
    // This player's cheats (spongebob_cheats.hpp: PlayerCheats).
    std::uint8_t cheat_flags{};
    std::uint8_t cheat_speed{20u};  // movement speed / 5 (%)
    std::uint8_t cheat_event{};
    std::uint8_t cheat_value[3]{};  // little endian
};
static_assert(sizeof(Pad) == 12u);

constexpr std::uint32_t kMaxInputs = 64u;
struct Input {  // both ways, every tick
    Header header{.type = kInput};
    std::uint64_t send_time{}, echo_time{};
    std::uint64_t received{};    // the sender has the receiver's inputs below this tick
    std::uint64_t first{};       // tick of pads[0]
    std::uint64_t check_tick{};  // game state checksum at that tick
    std::uint64_t check{};
    std::uint32_t count{};
    std::uint32_t reserved{};
    Pad pads[kMaxInputs]{};
};

struct Bye { Header header{.type = kBye}; };
// Host -> a guest that joined by room code: only opens the host's router to it.
struct Punch { Header header{.type = kPunch}; };

union Packet {
    Packet() : header{} {}
    Header header;
    Hello hello;
    Welcome welcome;
    Chunk chunk;
    Input input;
    Bye bye;
    Punch punch;
};
static_assert(std::is_trivially_copyable_v<Packet> && sizeof(Packet) < 1200u);

// --- session state -----------------------------------------------------------
constexpr auto kPeerTimeout = std::chrono::seconds(15);
constexpr std::uint32_t kMinDelay = 2u, kMaxDelay = 12u;
constexpr std::uint64_t kCheckEvery = 120u;  // ticks
constexpr std::size_t kMaxSaveBytes = 64u * 1024u;

CoopStatus g_status;
std::uint64_t g_local_from = 0u;  // PSPRECOMP_COOP=local@<frame>
bool g_online = false;
bool g_restart = false;
socket_t g_socket = kNoSocket;
sockaddr_in g_peer{};
bool g_peer_known = false;
std::uint16_t g_port = kCoopDefaultPort;
std::uint64_t g_session = 0u;
std::uint64_t g_peer_time = 0u, g_peer_time_at = 0u;  // last send_time received, and when
Clock::time_point g_last_receive{}, g_last_send{}, g_ended_at{};
std::uint32_t g_frame_rate = 60u, g_draw_distance = 1u, g_object_distance = 1u;
bool g_own_cameras = true;  // online: the host's [Coop] Camera
fs::path g_guest_stick;

// Room codes (spongebob_rooms.hpp). The host is also reachable by address.
enum class RoomStep : std::uint8_t { Resolving, Asking, Registering, Ready, Failed };
struct RoomState {
    bool active{};
    RoomStep step{RoomStep::Resolving};
    std::string code, token;     // the host's code and secret; the guest's typed code
    std::string self;            // "eps=...&port=..." to send
    StunId stun_id{};
    std::vector<Endpoint> stun_servers;
    std::optional<Endpoint> public_endpoint;
    std::vector<Endpoint> peers;  // host: the guests' addresses; guest: the host's
    Clock::time_point step_at{}, last_stun{}, last_poll{}, last_punch{}, peers_at{};
    std::future<std::vector<Endpoint>> resolving;
    std::future<RoomReply> request;
};
RoomState g_room;

// Each player's controls by tick.
class PadTrack {
public:
    void reset(std::uint64_t neutral_ticks) {
        pads_.fill(Pad{});
        end_ = neutral_ticks;
    }
    void push(Pad pad) { pads_[end_++ % pads_.size()] = pad; }
    [[nodiscard]] const Pad &at(std::uint64_t tick) const { return pads_[tick % pads_.size()]; }
    [[nodiscard]] std::uint64_t end() const { return end_; }  // ticks below this are known

private:
    std::array<Pad, 256> pads_{};
    std::uint64_t end_{};
};
PadTrack g_mine, g_theirs;
std::uint64_t g_peer_has = 0u;  // the peer has my inputs below this tick
Pad g_player1, g_player2;       // for the current tick

struct Check { std::uint64_t tick{}, value{}; };
std::array<Check, 4> g_checks{};  // mine, by tick / kCheckEvery
Check g_peer_check;

// PSPRECOMP_COOP_TEST_LAG=<ms>[:<loss %>]: a bad connection, for tests.
struct Delayed { Clock::time_point due; std::vector<char> bytes; };
std::deque<Delayed> g_delayed;

std::uint64_t now_us() {
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
}

std::string address_text(const sockaddr_in &address) {
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &address.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(address.sin_port));
}

template <std::size_t N>
void put_text(char (&out)[N], const std::string &text) { std::strncpy(out, text.c_str(), N - 1u); }
template <std::size_t N>
std::string get_text(const char (&in)[N]) {
    std::string text(in, strnlen(in, N));
    std::erase_if(text, [](char c) { return c < 0x20 || c == 0x7F; });
    return text;
}

// --- socket ------------------------------------------------------------------
void close_socket() {
    if (g_socket == kNoSocket) return;
#ifdef _WIN32
    closesocket(g_socket);
#else
    close(g_socket);
#endif
    g_socket = kNoSocket;
}

void end_session(const std::string &why) {
    std::cerr << "[coop] " << why << "\n";
    g_status.error = why;
    g_status.phase = CoopPhase::Ended;
    g_status.stalled = false;
    g_ended_at = Clock::now();
    close_socket();
}

bool open_socket(std::uint16_t port) {
#ifdef _WIN32
    static const bool wsa = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!wsa) return false;
#endif
    g_socket = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_socket == kNoSocket) return false;
#ifdef _WIN32
    u_long nonblocking = 1;
    ioctlsocket(g_socket, FIONBIO, &nonblocking);
#else
    fcntl(g_socket, F_SETFL, fcntl(g_socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(port);
    return bind(g_socket, reinterpret_cast<const sockaddr *>(&local), sizeof local) == 0;
}

bool resolve(const std::string &host, std::uint16_t port, sockaddr_in &out) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || result == nullptr) return false;
    std::memcpy(&out, result->ai_addr, sizeof out);
    out.sin_port = htons(port);
    freeaddrinfo(result);
    return true;
}

void transmit(const char *bytes, std::size_t size) {
    (void)sendto(g_socket, bytes, static_cast<int>(size), 0, reinterpret_cast<const sockaddr *>(&g_peer), sizeof g_peer);
    ++g_status.packets_sent;
}

void transmit_to(const Endpoint &to, const void *bytes, std::size_t size) {
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.address;
    address.sin_port = to.port;
    (void)sendto(g_socket, static_cast<const char *>(bytes), static_cast<int>(size), 0,
                 reinterpret_cast<const sockaddr *>(&address), sizeof address);
}

std::uint16_t bound_port() {
    sockaddr_in local{};
    socklen_t size = sizeof local;
    if (g_socket == kNoSocket || getsockname(g_socket, reinterpret_cast<sockaddr *>(&local), &size) != 0) return 0u;
    return ntohs(local.sin_port);
}

void flush_delayed() {
    while (!g_delayed.empty() && g_delayed.front().due <= Clock::now()) {
        transmit(g_delayed.front().bytes.data(), g_delayed.front().bytes.size());
        g_delayed.pop_front();
    }
}

template <typename T>
void send(T &packet) {
    if (g_socket == kNoSocket || !g_peer_known) return;
    packet.header.session = g_session;
    const char *bytes = reinterpret_cast<const char *>(&packet);
    static const char *spec = std::getenv("PSPRECOMP_COOP_TEST_LAG");
    static const int lag = spec != nullptr ? std::atoi(spec) : 0;
    static const int loss = spec != nullptr && std::strchr(spec, ':') != nullptr ? std::atoi(std::strchr(spec, ':') + 1) : 0;
    if (lag > 0 || loss > 0) {
        static std::minstd_rand random{std::random_device{}()};
        if (static_cast<int>(random() % 100u) < loss) return;
        g_delayed.push_back({Clock::now() + std::chrono::milliseconds(lag), std::vector<char>(bytes, bytes + sizeof packet)});
        flush_delayed();
        return;
    }
    transmit(bytes, sizeof packet);
}

// The next packet of this protocol, of the right size for its type.
bool receive(Packet &packet, sockaddr_in &from) {
    flush_delayed();
    for (int tries = 0; tries < 256 && g_socket != kNoSocket; ++tries) {
        socklen_t from_size = sizeof from;
        const auto got = recvfrom(g_socket, reinterpret_cast<char *>(&packet), sizeof packet, 0,
                                  reinterpret_cast<sockaddr *>(&from), &from_size);
        if (got < 0) {
            // The other side is not up yet.
#ifdef _WIN32
            if (WSAGetLastError() == WSAECONNRESET) continue;
#else
            if (errno == ECONNREFUSED) continue;
#endif
            return false;
        }
        const auto size = static_cast<std::size_t>(got);
        if (g_room.active && !g_room.public_endpoint) {
            const auto *bytes = reinterpret_cast<const std::uint8_t *>(&packet);
            if (const auto mine = stun_answer(bytes, size, g_room.stun_id)) {
                g_room.public_endpoint = mine;
                continue;
            }
        }
        if (size < sizeof(Header) || packet.header.magic != kMagic) continue;
        if (packet.header.protocol != kProtocol) {
            g_status.error = "The other player has a different version of Ocean Crab";
            continue;
        }
        static constexpr std::size_t kSizes[] = {0u, sizeof(Hello), sizeof(Welcome), sizeof(Chunk), sizeof(Input),
                                                 sizeof(Bye), sizeof(Punch)};
        const std::uint16_t type = packet.header.type;
        if (type < kHello || type > kPunch || size != kSizes[type]) continue;
        if (type == kPunch) continue;  // it already did its job: opening a router
        // A guest that joined by code sent its Hello to all of the host's
        // addresses: the host's answer says which one works, and from then on
        // only that one is used (the one the host answers on, so both agree).
        if (!g_peer_known && g_room.active && g_status.role == CoopRole::Join && type == kWelcome) {
            g_peer = from;
            g_peer_known = true;
        }
        const bool is_peer = g_peer_known && from.sin_addr.s_addr == g_peer.sin_addr.s_addr && from.sin_port == g_peer.sin_port;
        if (!is_peer && (g_peer_known || type != kHello)) continue;
        ++g_status.packets_received;
        if (is_peer) g_last_receive = Clock::now();
        return true;
    }
    return false;
}

void note_peer_time(std::uint64_t sent) {
    g_peer_time = sent;
    g_peer_time_at = now_us();
}

// The peer's clock now, as far as we know: what we held its packet for is not ping.
std::uint64_t echo_of_peer_time() { return g_peer_time == 0u ? 0u : g_peer_time + (now_us() - g_peer_time_at); }

void note_ping(std::uint64_t echo) {
    if (echo == 0u) return;
    const double ms = static_cast<double>(now_us() - echo) / 1000.0;
    if (ms < 0.0 || ms > 10000.0) return;
    g_status.ping_ms = g_status.ping_ms == 0.0 ? ms : g_status.ping_ms * 0.9 + ms * 0.1;
}

// --- the host's save ---------------------------------------------------------
constexpr std::array<const char *, 2> kSaveFiles = {"SB09SAV0.DAT", "SB09SAV0.DAT.bak"};

fs::path save_folder(const fs::path &stick) { return stick / "PSP" / "SAVEDATA" / "ULUS10478SBTOS"; }

// Byte 0: has a memory stick. Then each file: u32 size (~0 = missing) + bytes.
std::vector<std::uint8_t> pack_save() {
    std::vector<std::uint8_t> out{static_cast<std::uint8_t>(memory_stick_root().empty() ? 0u : 1u)};
    if (out[0] == 0u) return out;
    for (const char *name : kSaveFiles) {
        std::ifstream file(save_folder(memory_stick_root()) / name, std::ios::binary);
        std::vector<char> bytes;
        std::uint32_t size = ~0u;
        if (file) {
            bytes.assign(std::istreambuf_iterator<char>(file), {});
            if (bytes.size() <= kMaxSaveBytes / 4u) size = static_cast<std::uint32_t>(bytes.size());
            else bytes.clear();
        }
        for (int shift = 0; shift < 32; shift += 8) out.push_back(static_cast<std::uint8_t>(size >> shift));
        out.insert(out.end(), bytes.begin(), bytes.end());
    }
    return out;
}

bool unpack_save(const std::vector<std::uint8_t> &in) {
    if (in.empty()) return false;
    if (in[0] == 0u) {
        set_memory_stick_root({});
        return true;
    }
    std::error_code error;
    g_guest_stick = fs::temp_directory_path(error) / ("oceancrab-coop-" + std::to_string(getpid()));
    fs::remove_all(g_guest_stick, error);
    fs::create_directories(save_folder(g_guest_stick), error);
    if (error) return false;
    std::size_t at = 1u;
    bool any = false;
    for (const char *name : kSaveFiles) {
        if (at + 4u > in.size()) return false;
        std::uint32_t size = 0u;
        for (int i = 0; i < 4; ++i) size |= static_cast<std::uint32_t>(in[at + static_cast<std::size_t>(i)]) << (8 * i);
        at += 4u;
        if (size == ~0u) continue;
        if (size > in.size() - at) return false;
        std::ofstream file(save_folder(g_guest_stick) / name, std::ios::binary);
        file.write(reinterpret_cast<const char *>(in.data() + at), static_cast<std::streamsize>(size));
        at += size;
        any = true;
    }
    if (!any) fs::remove_all(save_folder(g_guest_stick), error);  // as on a stick with no save yet
    set_memory_stick_root(g_guest_stick);
    return true;
}

// --- controls ----------------------------------------------------------------
Pad sample_pad(std::uint64_t frame) {
    const HostInputState input = display_window_input();
    static const std::vector<ScriptedPress> script = parse_input_script(std::getenv("PSPRECOMP_INPUT_SCRIPT"));
    std::uint32_t buttons = input.buttons;
    Pad pad;
    pad.x = input.analog_x;
    pad.y = input.analog_y;
    pad.camera_x = static_cast<std::uint8_t>(128 + std::clamp(input.camera_x, -127, 127));
    pad.camera_y = static_cast<std::uint8_t>(128 - std::clamp(input.camera_y, -127, 127));
    apply_input_script(script, frame, buttons, pad.x, pad.y, &pad.camera_x, &pad.camera_y);
    pad.buttons = static_cast<std::uint16_t>(buttons);
    const PlayerCheats mine = take_local_cheats();
    pad.cheat_flags = mine.flags;
    pad.cheat_speed = static_cast<std::uint8_t>(std::clamp<std::uint32_t>(mine.speed_percent / 5u, 1u, 255u));
    pad.cheat_event = static_cast<std::uint8_t>(mine.event);
    for (std::uint32_t i = 0u; i < 3u; ++i) pad.cheat_value[i] = static_cast<std::uint8_t>(mine.value >> (i * 8u));
    return pad;
}

PlayerCheats cheats_of(const Pad &pad) {
    PlayerCheats cheats;
    cheats.flags = pad.cheat_flags;
    cheats.speed_percent = static_cast<std::uint16_t>(pad.cheat_speed * 5u);
    cheats.event = pad.cheat_event <= static_cast<std::uint8_t>(CheatEvent::LoadLevel) ? static_cast<CheatEvent>(pad.cheat_event)
                                                                                       : CheatEvent::None;
    cheats.value = pad.cheat_value[0] | (pad.cheat_value[1] << 8u) | (pad.cheat_value[2] << 16u);
    return cheats;
}

void send_inputs() {
    Input packet;
    packet.send_time = now_us();
    packet.echo_time = echo_of_peer_time();
    packet.received = g_theirs.end();
    packet.first = g_peer_has;
    packet.count = static_cast<std::uint32_t>(std::min<std::uint64_t>(g_mine.end() - g_peer_has, kMaxInputs));
    for (std::uint32_t i = 0u; i < packet.count; ++i) packet.pads[i] = g_mine.at(packet.first + i);
    const Check &check = g_checks[(g_status.ticks / kCheckEvery) % g_checks.size()];
    packet.check_tick = check.tick;
    packet.check = check.value;
    send(packet);
    g_last_send = Clock::now();
}

void compare_checks() {
    if (g_status.desynced || g_peer_check.tick == 0u) return;
    const Check &mine = g_checks[(g_peer_check.tick / kCheckEvery) % g_checks.size()];
    if (mine.tick != g_peer_check.tick || mine.value == g_peer_check.value) return;
    g_status.desynced = true;
    std::cerr << "[coop] DESYNC at tick " << mine.tick << ": the two games differ\n";
}

void on_input(const Input &packet) {
    if (packet.header.session != g_session) return;
    note_peer_time(packet.send_time);
    note_ping(packet.echo_time);
    g_peer_has = std::clamp(packet.received, g_peer_has, g_mine.end());
    const std::uint32_t count = std::min(packet.count, kMaxInputs);
    for (std::uint32_t i = 0u; i < count; ++i)
        if (packet.first + i == g_theirs.end()) g_theirs.push(packet.pads[i]);
    if (packet.check_tick > g_peer_check.tick) g_peer_check = {packet.check_tick, packet.check};
    compare_checks();
}

// All of the game's RAM: anything that differs shows up here sooner or later.
std::uint64_t checksum(const psprecomp::GuestMemory &mem) {
    constexpr std::uint32_t kBegin = 0x08800000u, kBytes = 0x01800000u;
    const std::uint8_t *ram = mem.raw_pointer(kBegin, kBytes);
    if (ram == nullptr) return 0u;
    std::array<std::uint64_t, 4> lanes = {1u, 2u, 3u, 4u};
    for (std::uint32_t off = 0u; off < kBytes; off += 32u) {
        std::uint64_t words[4];
        std::memcpy(words, ram + off, sizeof words);
        for (int i = 0; i < 4; ++i) lanes[i] = (lanes[i] ^ words[i]) * 0x9E3779B97F4A7C15ull;
    }
    std::uint64_t hash = 0u;
    for (const std::uint64_t lane : lanes) hash = (hash ^ lane ^ (lane >> 29)) * 0xBF58476D1CE4E5B9ull;
    return hash;
}

// PSPRECOMP_COOP_DUMP=<folder>@<tick>: write RAM there, to compare two games.
void dump_ram(const psprecomp::GuestMemory &mem, std::uint64_t tick) {
    static const char *spec = std::getenv("PSPRECOMP_COOP_DUMP");
    if (spec == nullptr) return;
    static const std::string text = spec;
    static const std::size_t at = text.rfind('@');
    if (at == std::string::npos || tick != std::strtoull(text.c_str() + at + 1u, nullptr, 0)) return;
    std::ofstream file(fs::path(text.substr(0u, at)) / (std::string(coop_role_name(g_status.role)) + ".ram"), std::ios::binary);
    if (const std::uint8_t *ram = mem.raw_pointer(0x08800000u, 0x01800000u))
        file.write(reinterpret_cast<const char *>(ram), 0x01800000);
}

// --- connecting --------------------------------------------------------------
void use_colors(const PlayerColors &host, const std::array<PlayerColors, 2> &guest) {
    // The guest looks as it does when alone, unless that cannot be told apart.
    appearance_set_session({host, guest[0] != host ? guest[0] : guest[1]});
}

void leave_room();

void start_playing(std::uint32_t delay) {
    g_status.delay = delay;
    g_status.phase = CoopPhase::Playing;
    g_status.error.clear();
    g_status.ticks = 0u;
    g_mine.reset(delay);
    g_theirs.reset(delay);
    g_peer_has = delay;
    g_checks = {};
    g_peer_check = {};
    g_last_receive = Clock::now();
    leave_room();  // a game has two players: the code is not needed anymore
    std::cerr << "[coop] playing with " << g_status.peer_name << " (" << g_status.peer_address << "), ping "
              << g_status.ping_ms << " ms, input delay " << delay << "\n";
}

// --- room codes ----------------------------------------------------------------
constexpr auto kStunEvery = std::chrono::milliseconds(300);
constexpr auto kStunWait = std::chrono::milliseconds(2500);  // then go on without the public address
constexpr auto kRoomPollEvery = std::chrono::seconds(1);
constexpr auto kPunchEvery = std::chrono::milliseconds(100);
constexpr auto kPunchFor = std::chrono::seconds(20);
constexpr auto kDirectWait = std::chrono::seconds(15);  // a guest that hears nothing by then is told why

const char *const kTooStrict =
    "Could not reach the host: one of your networks does not allow direct connections (mobile data, some schools "
    "and offices do this). Use Tailscale, and join with the host's Tailscale address instead of the code.";

void begin_room(const std::string &code) {
    g_room = {};
    g_room.active = true;
    g_room.code = code;
    std::random_device random;
    for (std::uint8_t &byte : g_room.stun_id) byte = static_cast<std::uint8_t>(random());
    g_room.step_at = Clock::now();
    g_room.resolving = std::async(std::launch::async, stun_servers);
}

// The room server asks; the host keeps waiting by address if it fails.
void room_failed(const std::string &why) {
    g_room.step = RoomStep::Failed;
    std::cerr << "[coop] room: " << why << "\n";
    if (g_status.role == CoopRole::Join) end_session(why);
    else g_status.room_note = why;
}

void leave_room() {
    if (!g_room.active || g_room.token.empty()) return;
    const std::string path = "/leave?code=" + g_room.code + "&token=" + g_room.token;
    g_room.token.clear();
    std::thread([path] { (void)room_request(path); }).detach();
}

void start_room_request(const std::string &path) {
    g_room.request = std::async(std::launch::async, [path] { return room_request(path); });
}

bool ready(const auto &future) {
    return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

void room_poll() {
    if (!g_room.active) return;
    const auto now = Clock::now();
    const auto &config = spongebob_render_configuration();
    switch (g_room.step) {
    case RoomStep::Resolving:
        if (!ready(g_room.resolving)) return;
        g_room.stun_servers = g_room.resolving.get();
        g_room.step = RoomStep::Asking;
        g_room.step_at = now;
        [[fallthrough]];
    case RoomStep::Asking: {
        const bool waited = now - g_room.step_at > kStunWait || g_room.stun_servers.empty();
        // One answer is enough; a moment more lets the request to the other one settle.
        if (!waited && !(g_room.public_endpoint && now - g_room.step_at > std::chrono::milliseconds(300))) {
            if (now - g_room.last_stun > kStunEvery) {
                const auto request = stun_request(g_room.stun_id);
                for (const Endpoint &server : g_room.stun_servers) transmit_to(server, request.data(), request.size());
                g_room.last_stun = now;
            }
            return;
        }
        const std::uint16_t port = bound_port();
        std::string endpoints;
        if (g_room.public_endpoint) endpoints = endpoint_text(*g_room.public_endpoint);
        if (const auto lan = local_address())
            endpoints += (endpoints.empty() ? "" : ",") + endpoint_text({*lan, htons(port)});
        std::cerr << "[coop] room: this computer is at " << (endpoints.empty() ? "?" : endpoints) << "\n";
        g_room.self = "eps=" + endpoints + "&port=" + std::to_string(port);
        const std::string who = "v=" + url_encode(OCEANCRAB_VERSION) + "&name=" + url_encode(config.coop.name) + "&";
        start_room_request(g_status.role == CoopRole::Host ? "/host?" + who + g_room.self
                                                           : "/join?code=" + g_room.code + "&" + who + g_room.self);
        g_room.step = RoomStep::Registering;
        return;
    }
    case RoomStep::Registering: {
        if (!ready(g_room.request)) return;
        const RoomReply reply = g_room.request.get();
        if (const std::string why = reply.error(); !why.empty()) return room_failed(why);
        if (g_status.role == CoopRole::Host) {
            g_room.code = reply.get("code");
            g_room.token = reply.get("token");
            g_status.room_code = g_room.code;
            std::cerr << "[coop] room code " << g_room.code << "\n";
        } else {
            g_room.peers = parse_endpoints(reply.get("host"));
            if (g_room.peers.empty()) return room_failed("The room server gave no address for the host.");
            g_status.peer_name = reply.get("name");
            std::cerr << "[coop] room: the host is at " << reply.get("host") << "\n";
        }
        g_room.step = RoomStep::Ready;
        g_room.peers_at = now;
        g_room.last_poll = now;
        return;
    }
    case RoomStep::Ready:
        if (g_status.role == CoopRole::Join) {
            if (!g_peer_known && now - g_room.peers_at > kDirectWait) g_status.error = kTooStrict;
            return;
        }
        // The host: who has joined, and open the way to them.
        if (ready(g_room.request)) {
            const RoomReply reply = g_room.request.get();
            if (reply.status == 404) {  // expired (the computer slept?): get a new code
                g_status.room_code.clear();
                g_room.token.clear();
                g_room.step = RoomStep::Asking;
                g_room.step_at = now - kStunWait;
                return;
            }
            for (const auto &[key, value] : reply.lines) {
                if (key != "guest") continue;
                // "<id> <ip:port,...> <name>"
                const std::size_t a = value.find(' '), b = value.find(' ', a + 1u);
                if (a == std::string::npos) continue;
                for (const Endpoint &endpoint : parse_endpoints(value.substr(a + 1u, b - a - 1u)))
                    if (std::find(g_room.peers.begin(), g_room.peers.end(), endpoint) == g_room.peers.end()) {
                        g_room.peers.push_back(endpoint);
                        g_room.peers_at = now;
                        std::cerr << "[coop] room: a guest is at " << endpoint_text(endpoint) << "\n";
                    }
            }
        }
        if (!g_room.request.valid() && now - g_room.last_poll > kRoomPollEvery) {
            start_room_request("/poll?code=" + g_room.code + "&token=" + g_room.token);
            g_room.last_poll = now;
        }
        if (!g_peer_known && now - g_room.peers_at < kPunchFor && now - g_room.last_punch > kPunchEvery) {
            Punch punch;
            for (const Endpoint &to : g_room.peers) transmit_to(to, &punch, sizeof punch);
            g_room.last_punch = now;
        }
        return;
    case RoomStep::Failed: return;
    }
}

class HostConnector {
public:
    void poll() {
        Packet packet;
        sockaddr_in from{};
        while (g_status.phase == CoopPhase::Connecting && receive(packet, from)) {
            if (packet.header.type == kHello) on_hello(packet.hello, from);
            else if (packet.header.type == kInput && ready_ && packet.header.session == g_session) {
                // The guest has everything and is playing: so do we.
                start_playing(delay_);
                on_input(packet.input);
            } else if (packet.header.type == kBye) forget_guest();
        }
        if (g_peer_known && Clock::now() - g_last_receive > std::chrono::seconds(5)) forget_guest();
    }

private:
    void forget_guest() {
        g_peer_known = ready_ = false;
        samples_ = 0u;
        g_status.peer_name.clear();
        g_status.ping_ms = 0.0;
        g_peer_time = 0u;
    }

    void on_hello(const Hello &hello, const sockaddr_in &from) {
        if (get_text(hello.build) != OCEANCRAB_VERSION) {
            g_status.error = "The other player has Ocean Crab " + get_text(hello.build) + ", and this is " OCEANCRAB_VERSION;
            // Answer anyway: the guest sees our version and tells its player.
        }
        if (!g_peer_known) {
            g_peer = from;
            g_peer_known = true;
            g_last_receive = Clock::now();
            g_session = std::uniform_int_distribution<std::uint64_t>(1u)(random_);
        }
        g_status.peer_name = get_text(hello.name);
        g_status.peer_address = address_text(from);
        note_peer_time(hello.send_time);
        const auto &config = spongebob_render_configuration();
        if (hello.echo_time != 0u) {
            note_ping(hello.echo_time);
            ++samples_;
        }
        if (!ready_ && samples_ >= 10u && get_text(hello.build) == OCEANCRAB_VERSION) {
            // One way plus a tick and a half for jitter.
            const char *forced = std::getenv("PSPRECOMP_COOP_DELAY");
            delay_ = forced != nullptr ? static_cast<std::uint32_t>(std::atoi(forced))
                                       : static_cast<std::uint32_t>(std::ceil(g_status.ping_ms * 0.5 / 16.7 + 1.5));
            delay_ = std::clamp(delay_, kMinDelay, kMaxDelay);
            save_ = pack_save();
            g_frame_rate = config.timing.frame_rate;
            g_draw_distance = config.rendering.draw_distance_scale;
            g_object_distance = config.rendering.object_distance_scale != 0u ? config.rendering.object_distance_scale
                                                                             : g_draw_distance;
            g_own_cameras = config.coop.split_screen;
            if (const char *forced = std::getenv("PSPRECOMP_COOP_CAMERA")) g_own_cameras = std::string_view(forced) != "shared";
            use_colors(config.appearance.players[0], hello.colors);
            ready_ = true;
        }
        Welcome welcome;
        welcome.send_time = now_us();
        welcome.echo_time = echo_of_peer_time();
        put_text(welcome.build, OCEANCRAB_VERSION);
        put_text(welcome.name, config.coop.name);
        welcome.colors = config.appearance.players[0];
        welcome.ready = ready_ ? 1u : 0u;
        welcome.delay = delay_;
        welcome.frame_rate = g_frame_rate;
        welcome.draw_distance = g_draw_distance;
        welcome.object_distance = g_object_distance;
        welcome.own_cameras = g_own_cameras ? 1u : 0u;
        welcome.save_bytes = static_cast<std::uint32_t>(save_.size());
        send(welcome);
        if (!ready_) return;
        for (std::size_t at = 0u; at < save_.size(); at += kChunkBytes) {
            Chunk chunk;
            chunk.index = static_cast<std::uint32_t>(at / kChunkBytes);
            chunk.size = static_cast<std::uint32_t>(std::min(kChunkBytes, save_.size() - at));
            std::memcpy(chunk.data, save_.data() + at, chunk.size);
            send(chunk);
        }
    }

    std::mt19937_64 random_{std::random_device{}()};
    std::uint32_t samples_{}, delay_{};
    bool ready_{};
    std::vector<std::uint8_t> save_;
};

class GuestConnector {
public:
    void poll() {
        const auto &config = spongebob_render_configuration();
        if (Clock::now() - g_last_send > std::chrono::milliseconds(50)) {
            Hello hello;
            hello.send_time = now_us();
            hello.echo_time = echo_of_peer_time();
            put_text(hello.build, OCEANCRAB_VERSION);
            put_text(hello.name, config.coop.name);
            hello.colors = config.appearance.players;
            if (g_peer_known) {
                send(hello);
            } else {  // joined by code: every address the host has, until one answers
                hello.header.session = g_session;
                for (const Endpoint &to : g_room.peers) transmit_to(to, &hello, sizeof hello);
            }
            g_last_send = Clock::now();
        }
        Packet packet;
        sockaddr_in from{};
        while (g_status.phase == CoopPhase::Connecting && receive(packet, from)) {
            if (packet.header.type == kWelcome) on_welcome(packet.welcome);
            else if (packet.header.type == kChunk) on_chunk(packet.chunk);
            else continue;
            if (!welcome_.ready || got_ < save_.size() || save_.empty()) continue;
            if (!unpack_save(save_)) {
                end_session("Could not use the host's save");
                return;
            }
            g_frame_rate = welcome_.frame_rate;
            g_draw_distance = std::clamp(welcome_.draw_distance, 1u, 1000u);
            g_object_distance = std::clamp(welcome_.object_distance, 1u, 1000u);
            g_own_cameras = welcome_.own_cameras != 0u;
            use_colors(welcome_.colors, config.appearance.players);
            start_playing(std::clamp(welcome_.delay, kMinDelay, kMaxDelay));
        }
    }

private:
    void on_welcome(const Welcome &welcome) {
        note_peer_time(welcome.send_time);
        note_ping(welcome.echo_time);
        g_status.peer_name = get_text(welcome.name);
        g_status.peer_address = address_text(g_peer);
        if (get_text(welcome.build) != OCEANCRAB_VERSION) {
            g_status.error = "The host has Ocean Crab " + get_text(welcome.build) + ", and this is " OCEANCRAB_VERSION;
            return;
        }
        if (welcome.header.session != g_session) {  // the host started over
            g_session = welcome.header.session;
            welcome_ = {};
            save_.clear();
        }
        if (!welcome.ready || welcome_.ready || welcome.save_bytes == 0u || welcome.save_bytes > kMaxSaveBytes) return;
        welcome_ = welcome;
        save_.assign(welcome.save_bytes, 0u);
        have_.assign((welcome.save_bytes + kChunkBytes - 1u) / kChunkBytes, false);
        got_ = 0u;
    }

    void on_chunk(const Chunk &chunk) {
        if (chunk.header.session != g_session || chunk.index >= have_.size() || !welcome_.ready || have_[chunk.index]) return;
        const std::size_t at = chunk.index * kChunkBytes;
        if (chunk.size != std::min(kChunkBytes, save_.size() - at)) return;
        std::memcpy(save_.data() + at, chunk.data, chunk.size);
        have_[chunk.index] = true;
        got_ += chunk.size;
    }

    Welcome welcome_{};
    std::vector<std::uint8_t> save_;
    std::vector<bool> have_;
    std::size_t got_{};
};

void remove_guest_stick() {
    if (g_guest_stick.empty()) return;
    std::error_code error;
    fs::remove_all(g_guest_stick, error);
}

}  // namespace

const char *coop_role_name(CoopRole role) noexcept {
    switch (role) {
    case CoopRole::Host: return "host";
    case CoopRole::Join: return "join";
    case CoopRole::Local: return "local";
    default: return "off";
    }
}

const CoopStatus &coop_status() { return g_status; }
bool coop_online() noexcept { return g_online; }
bool coop_restart_requested() noexcept { return g_restart; }
std::uint32_t coop_frame_rate() noexcept { return g_frame_rate; }
std::uint32_t coop_draw_distance() noexcept { return g_draw_distance; }
std::uint32_t coop_object_distance() noexcept { return g_object_distance; }

void coop_start_local() {
    coop_stop();
    g_status = CoopStatus{};
    g_status.role = CoopRole::Local;
    g_status.phase = CoopPhase::Playing;
    std::cerr << "[coop] local co-op on: player 2 joins at the next level load\n";
}

void coop_stop() {
    leave_room();
    if (g_socket != kNoSocket && g_peer_known) {
        Bye bye;
        for (int i = 0; i < 3; ++i) send(bye);
        flush_delayed();
    }
    if (g_status.role == CoopRole::Local) g_status = CoopStatus{};
    else if (g_status.phase == CoopPhase::Playing || g_status.phase == CoopPhase::Connecting) end_session("Disconnected");
    close_socket();
}

void coop_shutdown() {
    coop_stop();
    remove_guest_stick();
}

void coop_request_session(CoopRole role, const std::string &address, std::uint16_t port) {
    std::string spec = coop_role_name(role);
    if (role == CoopRole::Join) spec += ":" + address;
    spec += ":" + std::to_string(port);
#ifdef _WIN32
    _putenv_s("PSPRECOMP_COOP", spec.c_str());
#else
    setenv("PSPRECOMP_COOP", spec.c_str(), 1);
#endif
    g_restart = true;
}

void coop_start_from_environment() {
    std::string spec;
    if (const char *env = std::getenv("PSPRECOMP_COOP")) spec = env;
    else if (spongebob_render_configuration().coop.local) spec = "local";
    if (spec.empty()) return;
    const std::size_t colon = spec.find(':');
    const std::string mode = spec.substr(0u, colon);
    std::string rest = colon == std::string::npos ? std::string{} : spec.substr(colon + 1u);
    if (mode == "local") return coop_start_local();
    if (mode.rfind("local@", 0u) == 0u) {  // after a recorded input replay reaches a level
        g_local_from = std::strtoull(mode.c_str() + 6u, nullptr, 0);
        return;
    }
    if (mode != "host" && mode != "join") {
        std::cerr << "[coop] PSPRECOMP_COOP: expected host[:port], join:<address or room code>[:port] or local\n";
        return;
    }
    g_online = true;
    g_status.role = mode == "host" ? CoopRole::Host : CoopRole::Join;
    g_status.phase = CoopPhase::Connecting;
    if (mode == "host") {
        if (!rest.empty()) g_port = static_cast<std::uint16_t>(std::atoi(rest.c_str()));
        if (!open_socket(g_port))
            end_session("Cannot open UDP port " + std::to_string(g_port) + " (is another copy running?)");
        else if (!room_server().empty()) begin_room({});
        return;
    }
    if (const std::size_t at = rest.rfind(':'); at != std::string::npos) {
        g_port = static_cast<std::uint16_t>(std::atoi(rest.c_str() + at + 1));
        rest.resize(at);
    }
    if (rest.empty()) rest = "127.0.0.1";
    if (looks_like_room_code(rest)) {
        for (char &c : rest) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        if (room_server().empty()) return end_session("This copy of Ocean Crab has no room server: join with the host's address.");
        if (!open_socket(0u)) return end_session("Cannot open a UDP socket");
        return begin_room(rest);
    }
    g_peer_known = resolve(rest, g_port, g_peer);
    if (!g_peer_known) end_session("There is no computer called '" + rest + "'");
    else if (!open_socket(0u)) end_session("Cannot open a UDP socket");
}

void coop_connect() {
    HostConnector host;
    GuestConnector guest;
    while (g_status.phase == CoopPhase::Connecting && !display_window_closed() && !g_restart) {
        room_poll();
        if (g_status.role == CoopRole::Host) host.poll();
        else guest.poll();
        display_window_redraw();
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    // Alone after all: play normally.
    if (g_status.phase == CoopPhase::Ended) {
        g_online = false;
        g_status.role = CoopRole::Off;
    }
}

void coop_tick(psprecomp::Runtime &rt, std::uint64_t frame) {
    if (g_local_from != 0u && frame >= g_local_from) {
        g_local_from = 0u;
        coop_start_local();
    }
    // PSPRECOMP_COOP_RESTART_TEST=<frame>: press F1 > Co-op > Host a game there.
    static const char *restart_test = std::getenv("PSPRECOMP_COOP_RESTART_TEST");
    if (restart_test != nullptr && !g_online && frame == std::strtoull(restart_test, nullptr, 0))
        coop_request_session(CoopRole::Host, {}, static_cast<std::uint16_t>(spongebob_render_configuration().coop.port));
    if (!g_online) return;
    cheats().fly = false;
    if (g_status.phase != CoopPhase::Playing) {  // ended: go on alone, as player 1
        g_player1 = sample_pad(frame);
        g_player2 = {};
        return;
    }
    const std::uint64_t tick = g_status.ticks;
    if (tick != 0u && tick % kCheckEvery == 0u) {
        g_checks[(tick / kCheckEvery) % g_checks.size()] = {tick, checksum(rt.memory())};
        compare_checks();
    }
    dump_ram(rt.memory(), tick);
    g_mine.push(sample_pad(frame));
    send_inputs();
    const auto started = Clock::now();
    auto last_redraw = started;
    for (;;) {
        Packet packet;
        sockaddr_in from{};
        while (receive(packet, from)) {
            if (packet.header.type == kInput) on_input(packet.input);
            else if (packet.header.type == kBye && packet.header.session == g_session) {
                end_session(g_status.peer_name + " left the game");
                break;
            }
        }
        if (g_status.phase != CoopPhase::Playing || g_theirs.end() > tick) break;
        const auto now = Clock::now();
        if (now - g_last_receive > kPeerTimeout) {
            end_session("Lost the connection with " + g_status.peer_name);
            break;
        }
        if (now - g_last_send > std::chrono::milliseconds(10)) send_inputs();
        if (now - started > std::chrono::milliseconds(150) && now - last_redraw > std::chrono::milliseconds(16)) {
            g_status.stalled = now - started > std::chrono::milliseconds(1000);
            last_redraw = now;
            display_window_redraw();
            if (display_window_closed() || g_restart) break;
        }
        std::this_thread::sleep_for(std::chrono::microseconds(300));
    }
    g_status.stalled = false;
    if (g_status.phase != CoopPhase::Playing || g_theirs.end() <= tick) {
        g_player1 = sample_pad(frame);
        g_player2 = {};
        return;
    }
    const bool host = g_status.role == CoopRole::Host;
    g_player1 = (host ? g_mine : g_theirs).at(tick);
    g_player2 = (host ? g_theirs : g_mine).at(tick);
    g_status.ticks = tick + 1u;
    if (tick % 300u == 0u)
        std::cerr << "[coop] tick " << tick << " frame " << frame << " ping=" << g_status.ping_ms << " check="
                  << g_checks[(tick / kCheckEvery) % g_checks.size()].value << (g_status.desynced ? " DESYNCED" : "") << "\n";
}

void coop_cheats(PlayerCheats &player1, PlayerCheats &player2) {
    player1 = cheats_of(g_player1);
    player2 = cheats_of(g_player2);
}

HostInputState coop_player1_input() {
    HostInputState input;
    input.buttons = g_player1.buttons;
    input.analog_x = g_player1.x;
    input.analog_y = g_player1.y;
    input.camera_x = static_cast<int>(g_player1.camera_x) - 128;
    input.camera_y = 128 - static_cast<int>(g_player1.camera_y);
    return input;
}

bool coop_split_screen() {
    // Online: the host's choice, sent with the welcome (it changes how player 2
    // moves, so both computers must agree). Each computer then shows its own view.
    if (g_online) return g_status.phase == CoopPhase::Playing && g_own_cameras;
    // PSPRECOMP_COOP_CAMERA=split|shared overrides [Coop] Camera.
    static const char *forced = std::getenv("PSPRECOMP_COOP_CAMERA");
    const bool split = forced != nullptr ? std::string_view(forced) != "shared"
                                         : spongebob_render_configuration().coop.split_screen;
    return split && g_status.role == CoopRole::Local;
}

std::uint32_t coop_own_view() {
    if (!g_online || !coop_split_screen()) return 0u;
    return g_status.role == CoopRole::Host ? 1u : 2u;
}

PuppetTarget coop_puppet_target() {
    PuppetTarget target;
    HostInputState input;
    std::uint8_t camera_x = 128u, camera_y = 128u;
    if (g_online && g_status.phase == CoopPhase::Playing) {
        input.buttons = g_player2.buttons;
        input.analog_x = g_player2.x;
        input.analog_y = g_player2.y;
        camera_x = g_player2.camera_x;  // their own camera (coop_split_screen)
        camera_y = g_player2.camera_y;
    } else if (g_status.role == CoopRole::Local) {
        static const std::vector<ScriptedPress> script = parse_input_script(std::getenv("PSPRECOMP_INPUT_SCRIPT2"));
        input = display_window_input_player2();
        camera_x = static_cast<std::uint8_t>(128 + std::clamp(input.camera_x, -127, 127));
        camera_y = static_cast<std::uint8_t>(128 - std::clamp(input.camera_y, -127, 127));
        apply_input_script(script, world_frame(), input.buttons, input.analog_x, input.analog_y, &camera_x, &camera_y);
    } else {
        return target;
    }
    target.active = true;
    target.split_screen = coop_split_screen();
    target.camera[0] = camera_x;
    target.camera[1] = camera_y;
    // Start pauses and L/R turn the (shared) camera: player 1 only.
    target.held_buttons = input.buttons & (0x00F0u /* d-pad */ | 0xF000u /* face buttons */);
    target.stick[0] = static_cast<float>(input.analog_x - 128) / 127.0f;
    target.stick[1] = static_cast<float>(128 - input.analog_y) / 127.0f;
    return target;
}

bool coop_wants_player2(std::uint64_t frame) {
    // PSPRECOMP_COOP_FROM=<frame>: player 2 joins from then on (an input replay
    // recorded alone has to reach its level first).
    static const char *from = std::getenv("PSPRECOMP_COOP_FROM");
    static const std::uint64_t first = from != nullptr ? std::strtoull(from, nullptr, 0) : 0u;
    return g_status.phase == CoopPhase::Playing && frame >= first;
}

std::string coop_message() {
    const std::string who = g_status.peer_name.empty() ? "the other player" : g_status.peer_name;
    switch (g_status.phase) {
    case CoopPhase::Connecting:
        if (!g_status.error.empty()) return g_status.error;
        if (g_status.role == CoopRole::Host && !g_status.peer_address.empty()) return "Starting with " + who + "...";
        if (g_status.role == CoopRole::Join && g_peer_known && !g_status.peer_name.empty()) return "Starting with " + who + "...";
        if (g_status.role == CoopRole::Join) return g_room.active ? "Looking for " + who + "..." : "Looking for the host...";
        if (!g_status.room_code.empty())
            return "Room code: " + g_status.room_code + "\nGive it to the other player: they type it in F1 > Co-op > Join.";
        if (g_room.active && g_room.step != RoomStep::Failed) return "Getting a room code...";
        return (g_status.room_note.empty() ? std::string{} : "No room code (" + g_status.room_note + ").\n") +
               "Waiting for someone to join by address, on port " + std::to_string(g_port) + "...";
    case CoopPhase::Playing:
        if (g_status.stalled) return "Waiting for " + who + "...";
        if (g_status.desynced) return "The two games no longer match. Both players: F1 > Co-op, and connect again.";
        return {};
    case CoopPhase::Ended:
        return Clock::now() - g_ended_at < std::chrono::seconds(8) ? g_status.error : std::string{};
    default: return {};
    }
}

}  // namespace spongebob
