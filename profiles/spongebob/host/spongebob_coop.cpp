#include "spongebob_coop.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <type_traits>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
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

namespace g = game;

// --- wire format -------------------------------------------------------------
// Fixed-size, little-endian (all current targets are). Bump kVersion on any change.
constexpr std::uint32_t kMagic = 0x3142434Fu;  // "OCB1"
constexpr std::uint16_t kVersion = 1u;
constexpr std::uint16_t kTypeState = 1u;
constexpr std::uint16_t kTypeBye = 2u;

struct StatePacket {
    std::uint32_t magic{kMagic};
    std::uint16_t version{kVersion};
    std::uint16_t type{kTypeState};
    std::uint32_t sequence{};
    std::uint32_t frame{};
    std::uint64_t send_time_us{};   // sender clock
    std::uint64_t echo_time_us{};   // last send_time_us received from the peer (for ping)
    std::uint32_t flags{};          // kFlagHasPlayer
    float matrix[16]{};             // player world matrix (row-major, translation in row 3)
    float velocity[3]{};
    std::uint32_t move_state{};
    std::uint32_t action{};
    std::uint32_t anim_frame{};
    float anim_time{};
    std::uint32_t health{};
    char name[16]{};
};
static_assert(std::is_trivially_copyable_v<StatePacket>);
constexpr std::uint32_t kFlagHasPlayer = 1u;

// --- session state -----------------------------------------------------------
CoopStatus g_status;
socket_t g_socket = kNoSocket;
sockaddr_in g_peer{};
bool g_peer_known = false;
std::string g_name = "Player";
std::uint32_t g_sequence = 0u;
std::uint32_t g_last_peer_sequence = 0u;
std::uint64_t g_last_peer_send_time = 0u;
std::chrono::steady_clock::time_point g_last_receive{};
StatePacket g_remote{};
bool g_have_remote = false;
std::deque<StatePacket> g_loopback_delay;  // loopback: echo our own state 30 frames late

// Puppet.
std::uint32_t g_puppet = 0u;
float g_shown[3]{};
bool g_shown_valid = false;

std::uint64_t now_us() {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string address_text(const sockaddr_in &address) {
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &address.sin_addr, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(address.sin_port));
}

void close_socket() {
    if (g_socket == kNoSocket) return;
#ifdef _WIN32
    closesocket(g_socket);
#else
    close(g_socket);
#endif
    g_socket = kNoSocket;
}

bool fail(const std::string &what) {
    g_status.error = what;
    std::cerr << "[coop] " << what << "\n";
    close_socket();
    g_status.socket_open = false;
    return false;
}

bool resolve(const std::string &host, std::uint16_t port, sockaddr_in &out) {
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || result == nullptr) return false;
    out = *reinterpret_cast<const sockaddr_in *>(result->ai_addr);
    out.sin_port = htons(port);
    freeaddrinfo(result);
    return true;
}

void send_packet(const StatePacket &packet) {
    if (g_socket == kNoSocket || !g_peer_known) return;
    const auto sent = sendto(g_socket, reinterpret_cast<const char *>(&packet), sizeof packet, 0,
                             reinterpret_cast<const sockaddr *>(&g_peer), sizeof g_peer);
    if (sent == static_cast<decltype(sent)>(sizeof packet)) ++g_status.packets_sent;
}

void receive_packets() {
    for (;;) {
        StatePacket packet;
        sockaddr_in from{};
        socklen_t from_size = sizeof from;
        const auto got = recvfrom(g_socket, reinterpret_cast<char *>(&packet), sizeof packet, 0,
                                  reinterpret_cast<sockaddr *>(&from), &from_size);
        if (got < 0) break;  // would block: nothing more this frame
        if (got != static_cast<decltype(got)>(sizeof packet) || packet.magic != kMagic ||
            packet.version != kVersion) {
            ++g_status.packets_dropped;
            continue;
        }
        // Host: the first peer that talks to us becomes the partner (2 players for now).
        if (!g_peer_known && g_status.role == CoopRole::Host) {
            g_peer = from;
            g_peer_known = true;
            std::cerr << "[coop] peer joined from " << address_text(from) << "\n";
        }
        if (from.sin_addr.s_addr != g_peer.sin_addr.s_addr || from.sin_port != g_peer.sin_port) {
            ++g_status.packets_dropped;  // a third instance; ignored for now
            continue;
        }
        if (packet.type == kTypeBye) {
            std::cerr << "[coop] peer left\n";
            g_have_remote = false;
            g_status.peer_connected = false;
            if (g_status.role == CoopRole::Host) g_peer_known = false;
            continue;
        }
        // UDP may reorder: keep only newer states.
        if (g_have_remote && static_cast<std::int32_t>(packet.sequence - g_last_peer_sequence) <= 0) {
            ++g_status.packets_dropped;
            continue;
        }
        g_last_peer_sequence = packet.sequence;
        g_last_peer_send_time = packet.send_time_us;
        if (packet.echo_time_us != 0u && g_status.role != CoopRole::Loopback)
            g_status.ping_ms = static_cast<double>(now_us() - packet.echo_time_us) / 1000.0;
        g_remote = packet;
        g_have_remote = true;
        g_last_receive = std::chrono::steady_clock::now();
        ++g_status.packets_received;
        g_status.peer_address = address_text(from);
        g_status.peer_name.assign(packet.name, strnlen(packet.name, sizeof packet.name));
    }
}

StatePacket capture_local(const psprecomp::GuestMemory &mem, std::uint32_t player, std::uint64_t frame) {
    StatePacket p;
    p.sequence = ++g_sequence;
    p.frame = static_cast<std::uint32_t>(frame);
    p.send_time_us = now_us();
    p.echo_time_us = g_last_peer_send_time;
    std::strncpy(p.name, g_name.c_str(), sizeof p.name - 1u);
    if (player == 0u) return p;
    p.flags |= kFlagHasPlayer;
    const auto f = [&](std::uint32_t address) {
        const std::uint32_t bits = mem.load32(address);
        float value;
        std::memcpy(&value, &bits, 4u);
        return value;
    };
    for (std::uint32_t i = 0u; i < 16u; ++i) p.matrix[i] = f(player + g::player::kWorldMatrix + i * 4u);
    for (std::uint32_t i = 0u; i < 3u; ++i) p.velocity[i] = f(player + g::player::kVelocity + i * 4u);
    const std::uint32_t controller = player + g::player::kController;
    p.move_state = mem.load32(controller + g::controller::kMoveState);
    p.action = mem.load32(controller + g::controller::kAction);
    p.anim_frame = mem.load32(player + g::player::kAnimFrame);
    p.anim_time = f(player + g::player::kAnimTime);
    p.health = mem.load32(controller + g::controller::kHealth);
    return p;
}

// --- puppet ------------------------------------------------------------------
bool valid_puppet(const psprecomp::GuestMemory &mem, std::uint32_t entity) {
    if (entity == 0u || mem.raw_pointer(entity, g::enemy::kEntSize) == nullptr ||
        mem.load32(entity) != g::enemy::kEntVtable)
        return false;
    const std::uint32_t control = mem.load32(entity + g::enemy::ent::kControl);
    return mem.raw_pointer(control, 0x100u) != nullptr && mem.load32(control) == g::enemy::kDummyControlVtable &&
           mem.load32(control + g::enemy::control::kEntity) == entity;  // live, linked both ways
}

// The townsfolk closest to where the remote player is (so it is likely loaded and drawn there).
std::uint32_t find_puppet(const psprecomp::GuestMemory &mem, const float target[3]) {
    constexpr std::uint32_t kBegin = 0x08B70000u, kEnd = 0x0A000000u;
    const std::uint8_t *ram = mem.raw_pointer(kBegin, kEnd - kBegin);
    if (ram == nullptr) return 0u;
    std::uint32_t best = 0u;
    float best_d2 = 1e30f;
    for (std::uint32_t off = 0u; off + 4u <= kEnd - kBegin; off += 4u) {
        std::uint32_t word;
        std::memcpy(&word, ram + off, 4u);
        if (word != g::enemy::kEntVtable || !valid_puppet(mem, kBegin + off)) continue;
        float d2 = 0.0f;
        for (std::uint32_t i = 0u; i < 3u; ++i) {
            std::uint32_t bits = mem.load32(kBegin + off + g::player::kPosition + i * 4u);
            float v;
            std::memcpy(&v, &bits, 4u);
            d2 += (v - target[i]) * (v - target[i]);
        }
        if (d2 < best_d2) { best_d2 = d2; best = kBegin + off; }
    }
    return best;
}

void drive_puppet(psprecomp::GuestMemory &mem, std::uint64_t frame) {
    const bool show = g_have_remote && g_status.peer_connected && (g_remote.flags & kFlagHasPlayer) != 0u &&
                      g::find_player(mem) != 0u;
    if (!show) {
        g_puppet = 0u;
        g_shown_valid = false;
        g_status.puppet_active = false;
        g_status.puppet_entity = 0u;
        return;
    }
    const float target[3] = {g_remote.matrix[12], g_remote.matrix[13], g_remote.matrix[14]};
    if (!valid_puppet(mem, g_puppet)) {
        g_puppet = 0u;
        g_shown_valid = false;
        if (frame % 60u != 0u) return;  // the heap scan is not free
        g_puppet = find_puppet(mem, target);
        if (g_puppet == 0u) return;
        std::cerr << "[coop] puppet: townsfolk 0x" << std::hex << g_puppet << std::dec << "\n";
    }
    // Smooth the position (packets arrive at a jittery 60 Hz); snap on big jumps.
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const float d = target[i] - g_shown[i];
        g_shown[i] = (!g_shown_valid || std::fabs(d) > 4.0f) ? target[i] : g_shown[i] + d * 0.5f;
    }
    g_shown_valid = true;
    std::array<std::uint32_t, 16> m{};
    for (std::uint32_t i = 0u; i < 16u; ++i) {
        const float value = i >= 12u && i < 15u ? g_shown[i - 12u] : g_remote.matrix[i];
        std::memcpy(&m[i], &value, 4u);
    }
    for (std::uint32_t i = 0u; i < 16u; ++i) {
        mem.store32(g_puppet + g::player::kWorldMatrix + i * 4u, m[i]);
        mem.store32(g_puppet + g::player::kRenderMatrix + i * 4u, m[i]);
    }
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        mem.store32(g_puppet + g::player::kPositionCopy + i * 4u, m[12u + i]);
        mem.store32(g_puppet + g::player::kVelocity + i * 4u, 0u);
    }
    g_status.puppet_active = true;
    g_status.puppet_entity = g_puppet;
}

}  // namespace

const char *coop_role_name(CoopRole role) noexcept {
    switch (role) {
    case CoopRole::Host: return "host";
    case CoopRole::Join: return "join";
    case CoopRole::Loopback: return "loopback";
    default: return "off";
    }
}

bool coop_start(CoopRole role, const std::string &address, std::uint16_t port, const std::string &name) {
    coop_stop();
    g_status = CoopStatus{};
    g_status.role = role;
    if (role == CoopRole::Off) return true;
    if (!name.empty()) g_name = name;
#ifdef _WIN32
    static const bool wsa = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!wsa) return fail("WSAStartup failed");
#endif
    g_socket = socket(AF_INET, SOCK_DGRAM, 0);
    if (g_socket == kNoSocket) return fail("cannot create a UDP socket");
#ifdef _WIN32
    u_long nonblocking = 1;
    ioctlsocket(g_socket, FIONBIO, &nonblocking);
#else
    fcntl(g_socket, F_SETFL, fcntl(g_socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(role == CoopRole::Loopback ? INADDR_LOOPBACK : INADDR_ANY);
    local.sin_port = htons(role == CoopRole::Host ? port : 0u);
    if (bind(g_socket, reinterpret_cast<const sockaddr *>(&local), sizeof local) != 0)
        return fail("cannot bind UDP port " + std::to_string(role == CoopRole::Host ? port : 0u) +
                    " (already in use?)");
    if (role == CoopRole::Join) {
        if (!resolve(address, port, g_peer)) return fail("cannot resolve '" + address + "'");
        g_peer_known = true;
    } else if (role == CoopRole::Loopback) {
        socklen_t size = sizeof g_peer;
        getsockname(g_socket, reinterpret_cast<sockaddr *>(&g_peer), &size);
        g_peer_known = true;
    }
    g_status.socket_open = true;
    std::cerr << "[coop] " << coop_role_name(role) << " started"
              << (role == CoopRole::Host ? " on port " + std::to_string(port) : "")
              << (role == CoopRole::Join ? " -> " + address_text(g_peer) : "") << "\n";
    return true;
}

void coop_stop() {
    if (g_socket != kNoSocket && g_peer_known) {
        StatePacket bye;
        bye.type = kTypeBye;
        send_packet(bye);
    }
    close_socket();
    g_peer_known = false;
    g_have_remote = false;
    g_sequence = g_last_peer_sequence = 0u;
    g_last_peer_send_time = 0u;
    g_loopback_delay.clear();
    g_puppet = 0u;
    g_shown_valid = false;
    const CoopRole role = g_status.role;
    g_status = CoopStatus{};
    if (role != CoopRole::Off) std::cerr << "[coop] stopped\n";
}

void coop_tick(psprecomp::Runtime &rt, std::uint64_t frame) {
    if (g_socket == kNoSocket) return;
    auto &mem = rt.memory();
    StatePacket local = capture_local(mem, g::find_player(mem), frame);
    if (g_status.role == CoopRole::Loopback) {
        // Talk to ourselves: our state from 30 frames ago, 1.5 units to the side.
        local.matrix[14] += 1.5f;
        g_loopback_delay.push_back(local);
        if (g_loopback_delay.size() > 30u) {
            send_packet(g_loopback_delay.front());
            g_loopback_delay.pop_front();
        }
    } else {
        send_packet(local);
    }
    receive_packets();
    g_status.peer_connected = g_have_remote && std::chrono::steady_clock::now() - g_last_receive < std::chrono::seconds(3);
    g_status.remote_has_player = g_have_remote && (g_remote.flags & kFlagHasPlayer) != 0u;
    std::copy(g_remote.matrix + 12, g_remote.matrix + 15, g_status.remote_position);
    drive_puppet(mem, frame);
    if (frame % 300u == 0u)
        std::cerr << "[coop] frame " << frame << " sent=" << g_status.packets_sent
                  << " recv=" << g_status.packets_received << " peer=" << (g_status.peer_connected ? "yes" : "no")
                  << " remote=(" << g_status.remote_position[0] << ", " << g_status.remote_position[1] << ", "
                  << g_status.remote_position[2] << ") puppet=0x" << std::hex << g_status.puppet_entity << std::dec
                  << "\n";
}

const CoopStatus &coop_status() { return g_status; }

void coop_start_from_environment() {
    std::string spec;
    if (const char *env = std::getenv("PSPRECOMP_COOP")) spec = env;
    else if (std::getenv("PSPRECOMP_PUPPET_TEST") != nullptr) spec = "loopback";
    if (spec.empty()) return;
    // host[:port] | join:<address>[:port] | loopback
    const std::size_t colon = spec.find(':');
    const std::string mode = spec.substr(0u, colon);
    std::string rest = colon == std::string::npos ? std::string{} : spec.substr(colon + 1u);
    std::uint16_t port = kCoopDefaultPort;
    if (mode == "host") {
        if (!rest.empty()) port = static_cast<std::uint16_t>(std::atoi(rest.c_str()));
        coop_start(CoopRole::Host, {}, port, "Host");
    } else if (mode == "join") {
        const std::size_t port_colon = rest.rfind(':');
        if (port_colon != std::string::npos) {
            port = static_cast<std::uint16_t>(std::atoi(rest.c_str() + port_colon + 1));
            rest.resize(port_colon);
        }
        coop_start(CoopRole::Join, rest.empty() ? "127.0.0.1" : rest, port, "Guest");
    } else if (mode == "loopback") {
        coop_start(CoopRole::Loopback, {}, 0u, "Loopback");
    } else {
        std::cerr << "[coop] PSPRECOMP_COOP: expected host[:port], join:<address>[:port] or loopback\n";
    }
}

}  // namespace spongebob
