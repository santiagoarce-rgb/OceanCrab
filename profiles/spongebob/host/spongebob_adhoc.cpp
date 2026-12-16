#include "spongebob_adhoc.hpp"

#include "spongebob_guest_call.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/guest_memory.hpp"

#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <iostream>
#include <map>
#include <mutex>
#include <optional>
#include <string>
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

using Clock = std::chrono::steady_clock;
using Mac = std::array<std::uint8_t, 6>;
using Group = std::array<char, 8>;

constexpr std::uint16_t kDefaultPort = 27313u;
constexpr std::uint32_t kMagic = 0x4841434Fu;  // "OCAH"
constexpr std::uint8_t kVersion = 1u;

// sceNetAdhoc error codes.
constexpr std::uint32_t kErrorWouldBlock = 0x80410709u;
constexpr std::uint32_t kErrorTimeout = 0x80410715u;
constexpr std::uint32_t kErrorNotEnoughSpace = 0x80410706u;
constexpr std::uint32_t kErrorInvalidSocket = 0x80410701u;
constexpr std::uint32_t kPdpNonblocking = 1u;

// sceNetAdhocctl handler events.
enum : std::uint32_t { kEventError = 0u, kEventConnect = 1u, kEventDisconnect = 2u, kEventScan = 3u };

// sceUtilityMsgDialog status.
enum : std::uint32_t { kDialogNone = 0u, kDialogInit = 1u, kDialogVisible = 2u, kDialogQuit = 3u, kDialogFinished = 4u };

#pragma pack(push, 1)
struct Header {
    std::uint32_t magic;
    std::uint8_t version;
    std::uint8_t type;  // 1 beacon, 2 datagram
};
struct Beacon {
    Header header;
    Mac mac;
    Group group;
    std::uint8_t connected;  // 1: in `group`
    std::uint8_t hosting;    // 1: made `group`
    char nickname[32];
};
struct Datagram {
    Header header;
    Mac source;
    Mac destination;
    std::uint16_t source_port;
    std::uint16_t destination_port;
    // payload follows
};
#pragma pack(pop)

struct Packet {
    Mac source;
    std::uint16_t port;
    std::vector<std::uint8_t> data;
};

struct PdpSocket {
    std::uint16_t port{};
    std::deque<Packet> queue;
};

struct Handler {
    std::uint32_t function{};
    std::uint32_t argument{};
};

struct Event {
    std::uint32_t event{};
    std::uint32_t error{};
};

struct State {
    std::mutex mutex;
    bool configured{};
    bool hosting{};
    std::string peer_name;
    std::uint16_t port{kDefaultPort};
    socket_t socket{kNoSocket};
    sockaddr_in peer{};
    bool peer_known{};
    Clock::time_point last_beacon{};
    // What the other game said about itself.
    bool peer_seen{};
    Mac peer_mac{};
    Group peer_group{};
    bool peer_connected{};
    bool peer_hosting{};
    std::string peer_nickname;
    // This game.
    Mac mac{};
    Group group{};
    bool connected{};
    bool group_hosting{};
    bool scanning{};
    Clock::time_point scan_done{};
    std::map<std::uint32_t, Handler> handlers;
    std::uint32_t next_handler{};
    std::deque<Event> events;
    std::map<std::uint32_t, PdpSocket> sockets;
    std::uint32_t next_socket{1u};
    std::uint64_t sent{}, received{};
    // Message box.
    std::uint32_t dialog_status{kDialogNone};
    std::uint32_t dialog_params{};
    int dialog_updates{};
    std::string message;
};

State &state() {
    static State s;
    return s;
}

bool trace() {
    static const bool on = std::getenv("PSPRECOMP_ADHOC_LOG") != nullptr;
    return on;
}

std::string mac_text(const Mac &mac) {
    char text[24];
    std::snprintf(text, sizeof text, "%02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return text;
}

std::string group_text(const Group &group) { return std::string(group.data(), strnlen(group.data(), group.size())); }

Mac read_mac(const psprecomp::GuestMemory &mem, std::uint32_t address) {
    Mac mac{};
    if (address != 0u)
        for (std::size_t i = 0; i < mac.size(); ++i) mac[i] = mem.load8(address + static_cast<std::uint32_t>(i));
    return mac;
}

void write_mac(psprecomp::GuestMemory &mem, std::uint32_t address, const Mac &mac) {
    if (address == 0u) return;
    for (std::size_t i = 0; i < mac.size(); ++i) mem.store8(address + static_cast<std::uint32_t>(i), mac[i]);
}

bool is_broadcast(const Mac &mac) {
    for (std::uint8_t b : mac)
        if (b != 0xFFu) return false;
    return true;
}

// --- configuration and the socket ---------------------------------------------------------------

void configure(State &s) {
    if (s.configured) return;
    s.configured = true;
    const char *text = std::getenv("PSPRECOMP_ADHOC");
    std::string mode = text != nullptr ? text : "";
    if (mode.empty() || mode == "off" || mode == "0") return;
    std::string address;
    if (mode.rfind("host", 0) == 0) {
        s.hosting = true;
        if (const auto colon = mode.find(':'); colon != std::string::npos)
            s.port = static_cast<std::uint16_t>(std::atoi(mode.c_str() + colon + 1));
    } else if (mode.rfind("join:", 0) == 0) {
        address = mode.substr(5);
        if (const auto colon = address.find(':'); colon != std::string::npos) {
            s.port = static_cast<std::uint16_t>(std::atoi(address.c_str() + colon + 1));
            address.resize(colon);
        }
    } else {
        std::cerr << "[adhoc] PSPRECOMP_ADHOC=" << mode << ": expected host[:port] or join:<address>[:port]\n";
        return;
    }
#ifdef _WIN32
    static const bool wsa = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!wsa) return;
#endif
    s.socket = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s.socket == kNoSocket) return;
#ifdef _WIN32
    u_long nonblocking = 1;
    ioctlsocket(s.socket, FIONBIO, &nonblocking);
#else
    fcntl(s.socket, F_SETFL, fcntl(s.socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(s.hosting ? s.port : 0u);
    if (bind(s.socket, reinterpret_cast<const sockaddr *>(&local), sizeof local) != 0) {
        std::cerr << "[adhoc] cannot use port " << s.port << "\n";
#ifdef _WIN32
        closesocket(s.socket);
#else
        close(s.socket);
#endif
        s.socket = kNoSocket;
        return;
    }
    if (!s.hosting) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo *result = nullptr;
        if (getaddrinfo(address.c_str(), nullptr, &hints, &result) != 0 || result == nullptr) {
            std::cerr << "[adhoc] cannot find " << address << "\n";
            return;
        }
        std::memcpy(&s.peer, result->ai_addr, sizeof s.peer);
        s.peer.sin_port = htons(s.port);
        freeaddrinfo(result);
        s.peer_known = true;
    }
    // A made-up address, different on each side.
    s.mac = {0x02, 0x0C, 0xAB, 0x00, 0x00, static_cast<std::uint8_t>(s.hosting ? 1u : 2u)};
    s.peer_name = s.hosting ? "host" : address;
    std::cerr << "[adhoc] " << (s.hosting ? "hosting on port " + std::to_string(s.port) : "joining " + address + ":" + std::to_string(s.port))
              << " as " << mac_text(s.mac) << "\n";
}

void transmit(State &s, const void *bytes, std::size_t size) {
    if (s.socket == kNoSocket || !s.peer_known) return;
    (void)sendto(s.socket, static_cast<const char *>(bytes), static_cast<int>(size), 0,
                 reinterpret_cast<const sockaddr *>(&s.peer), sizeof s.peer);
}

void send_beacon(State &s) {
    Beacon beacon{};
    beacon.header = {kMagic, kVersion, 1u};
    beacon.mac = s.mac;
    beacon.group = s.group;
    beacon.connected = s.connected ? 1u : 0u;
    beacon.hosting = s.group_hosting ? 1u : 0u;
    std::snprintf(beacon.nickname, sizeof beacon.nickname, "%s", s.hosting ? "Player 1" : "Player 2");
    transmit(s, &beacon, sizeof beacon);
    s.last_beacon = Clock::now();
}

void pump(State &s) {
    configure(s);
    if (s.socket == kNoSocket) return;
    if (Clock::now() - s.last_beacon > std::chrono::milliseconds(200)) send_beacon(s);
    std::array<std::uint8_t, 2048> buffer{};
    for (;;) {
        sockaddr_in from{};
        socklen_t from_size = sizeof from;
        const auto got = recvfrom(s.socket, reinterpret_cast<char *>(buffer.data()), static_cast<int>(buffer.size()), 0,
                                  reinterpret_cast<sockaddr *>(&from), &from_size);
        if (got <= 0) break;
        const auto size = static_cast<std::size_t>(got);
        if (size < sizeof(Header)) continue;
        Header header{};
        std::memcpy(&header, buffer.data(), sizeof header);
        if (header.magic != kMagic || header.version != kVersion) continue;
        if (!s.peer_known || s.hosting) {  // the host answers whoever talks to it
            s.peer = from;
            s.peer_known = true;
        }
        if (header.type == 1u && size >= sizeof(Beacon)) {
            Beacon beacon{};
            std::memcpy(&beacon, buffer.data(), sizeof beacon);
            if (!s.peer_seen) std::cerr << "[adhoc] the other game is there (" << mac_text(beacon.mac) << ")\n";
            s.peer_seen = true;
            s.peer_mac = beacon.mac;
            s.peer_group = beacon.group;
            s.peer_connected = beacon.connected != 0u;
            s.peer_hosting = beacon.hosting != 0u;
            s.peer_nickname.assign(beacon.nickname, strnlen(beacon.nickname, sizeof beacon.nickname));
        } else if (header.type == 2u && size >= sizeof(Datagram)) {
            Datagram datagram{};
            std::memcpy(&datagram, buffer.data(), sizeof datagram);
            if (!is_broadcast(datagram.destination) && datagram.destination != s.mac) continue;
            for (auto &[id, socket] : s.sockets) {
                if (socket.port != datagram.destination_port) continue;
                Packet packet;
                packet.source = datagram.source;
                packet.port = datagram.source_port;
                packet.data.assign(buffer.begin() + sizeof(Datagram), buffer.begin() + static_cast<std::ptrdiff_t>(size));
                if (socket.queue.size() < 256u) socket.queue.push_back(std::move(packet));
                ++s.received;
                break;
            }
        }
    }
    if (s.scanning && Clock::now() >= s.scan_done) {
        s.scanning = false;
        s.events.push_back({kEventScan, 0u});
    }
}

// The game's handlers, called from its own thread (inside an HLE call or the
// VBlank wait), as the PSP's ad hoc thread would.
void deliver(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, State &s, std::unique_lock<std::mutex> &lock) {
    if (host_call_active()) return;
    while (!s.events.empty()) {
        const Event event = s.events.front();
        s.events.pop_front();
        const auto handlers = s.handlers;
        lock.unlock();
        for (const auto &[id, handler] : handlers) {
            if (trace())
                std::cerr << "[adhoc] event " << event.event << " -> handler " << psprecomp::hex32(handler.function) << "\n";
            const GuestCallResult result = host_call_guest(rt, caller, handler.function, {event.event, event.error, handler.argument});
            if (!result.ok) std::cerr << "[adhoc] the game's handler for event " << event.event << " did not finish\n";
        }
        lock.lock();
    }
}

// --- the HLE functions ------------------------------------------------------------------------------

using Hle = void (*)(psprecomp::Runtime &, psprecomp::AllegrexContext &, State &);

void reg(psprecomp::Runtime &rt, const char *library, std::uint32_t nid, const char *name, Hle function) {
    rt.register_hle(library, nid, [function, name](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx) {
        State &s = state();
        std::unique_lock lock(s.mutex);
        pump(s);
        function(r, ctx, s);
        if (trace())
            std::cerr << "[adhoc] " << name << "(" << psprecomp::hex32(ctx.gpr[4]) << ", " << psprecomp::hex32(ctx.gpr[5])
                      << ", " << psprecomp::hex32(ctx.gpr[6]) << ", " << psprecomp::hex32(ctx.gpr[7]) << ") -> "
                      << psprecomp::hex32(ctx.gpr[2]) << "\n";
        deliver(r, ctx, s, lock);
    });
}

void ok(psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); }

}  // namespace

void adhoc_install(psprecomp::Runtime &rt) {
    // sceWlanGetSwitchState: the wireless switch is on.
    reg(rt, "sceWlanDrv", 0xD7763699u, "sceWlanGetSwitchState",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &) { ctx.set_gpr(2, 1u); });

    reg(rt, "sceNet", 0x39AF39A6u, "sceNetInit", [](auto &, auto &ctx, auto &) { ok(ctx); });
    reg(rt, "sceNet", 0x281928A9u, "sceNetTerm", [](auto &, auto &ctx, auto &) { ok(ctx); });
    reg(rt, "sceNet", 0x0BF0A3AEu, "sceNetGetLocalEtherAddr",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            write_mac(r.memory(), ctx.gpr[4], s.mac);
            ok(ctx);
        });

    reg(rt, "sceNetAdhoc", 0xE1D621D7u, "sceNetAdhocInit", [](auto &, auto &ctx, auto &) { ok(ctx); });
    reg(rt, "sceNetAdhoc", 0xA62C6F57u, "sceNetAdhocTerm", [](auto &, auto &ctx, State &s) {
        s.sockets.clear();
        ok(ctx);
    });
    reg(rt, "sceNetAdhoc", 0x6F92741Bu, "sceNetAdhocPdpCreate",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            const std::uint32_t id = s.next_socket++;
            s.sockets[id].port = static_cast<std::uint16_t>(ctx.gpr[5]);
            ctx.set_gpr(2, id);
        });
    reg(rt, "sceNetAdhoc", 0x7F27BB5Eu, "sceNetAdhocPdpDelete",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            s.sockets.erase(ctx.gpr[4]);
            ok(ctx);
        });
    // sceNetAdhocPdpSend(id, mac*, port, data*, length, timeout, flag)
    reg(rt, "sceNetAdhoc", 0xABED3790u, "sceNetAdhocPdpSend",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            const auto found = s.sockets.find(ctx.gpr[4]);
            if (found == s.sockets.end()) return ctx.set_gpr(2, kErrorInvalidSocket);
            const std::uint32_t length = std::min<std::uint32_t>(ctx.gpr[8], 1400u);
            std::vector<std::uint8_t> bytes(sizeof(Datagram) + length);
            Datagram datagram{};
            datagram.header = {kMagic, kVersion, 2u};
            datagram.source = s.mac;
            datagram.destination = read_mac(r.memory(), ctx.gpr[5]);
            datagram.source_port = found->second.port;
            datagram.destination_port = static_cast<std::uint16_t>(ctx.gpr[6]);
            std::memcpy(bytes.data(), &datagram, sizeof datagram);
            if (length != 0u) r.memory().copy_out(ctx.gpr[7], std::span(bytes.data() + sizeof datagram, length));
            transmit(s, bytes.data(), bytes.size());
            ++s.sent;
            ok(ctx);
        });
    // sceNetAdhocPdpRecv(id, mac*, port*, data*, length*, timeout, flag)
    reg(rt, "sceNetAdhoc", 0xDFE53E03u, "sceNetAdhocPdpRecv",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            const auto found = s.sockets.find(ctx.gpr[4]);
            if (found == s.sockets.end()) return ctx.set_gpr(2, kErrorInvalidSocket);
            auto &queue = found->second.queue;
            if (queue.empty()) return ctx.set_gpr(2, (ctx.gpr[10] & kPdpNonblocking) != 0u ? kErrorWouldBlock : kErrorTimeout);
            const Packet &packet = queue.front();
            const std::uint32_t room = ctx.gpr[8] != 0u ? mem.load32(ctx.gpr[8]) : 0u;
            const auto size = static_cast<std::uint32_t>(packet.data.size());
            if (ctx.gpr[8] != 0u) mem.store32(ctx.gpr[8], size);
            if (size > room) return ctx.set_gpr(2, kErrorNotEnoughSpace);
            write_mac(mem, ctx.gpr[5], packet.source);
            if (ctx.gpr[6] != 0u) mem.store16(ctx.gpr[6], packet.port);
            if (size != 0u) mem.copy_in(ctx.gpr[7], std::span(packet.data.data(), size));
            queue.pop_front();
            ok(ctx);
        });

    reg(rt, "sceNetAdhocctl", 0xE26F226Eu, "sceNetAdhocctlInit", [](auto &, auto &ctx, auto &) { ok(ctx); });
    reg(rt, "sceNetAdhocctl", 0x9D689E13u, "sceNetAdhocctlTerm", [](auto &, auto &ctx, State &s) {
        s.connected = s.group_hosting = s.scanning = false;
        s.group = {};
        s.events.clear();
        ok(ctx);
    });
    reg(rt, "sceNetAdhocctl", 0x20B317A0u, "sceNetAdhocctlAddHandler",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            const std::uint32_t id = s.next_handler++;
            s.handlers[id] = {ctx.gpr[4], ctx.gpr[5]};
            ctx.set_gpr(2, id);
        });
    reg(rt, "sceNetAdhocctl", 0x6402490Bu, "sceNetAdhocctlDelHandler",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            s.handlers.erase(ctx.gpr[4]);
            ok(ctx);
        });
    // sceNetAdhocctlCreate(groupName*): this game makes the network; the other one finds it by scanning.
    reg(rt, "sceNetAdhocctl", 0xEC0635C1u, "sceNetAdhocctlCreate",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            s.group = {};
            for (std::size_t i = 0; i < s.group.size() && ctx.gpr[4] != 0u; ++i)
                s.group[i] = static_cast<char>(r.memory().load8(ctx.gpr[4] + static_cast<std::uint32_t>(i)));
            s.connected = s.group_hosting = true;
            std::cerr << "[adhoc] made the network \"" << group_text(s.group) << "\"\n";
            send_beacon(s);
            s.events.push_back({kEventConnect, 0u});
            ok(ctx);
        });
    reg(rt, "sceNetAdhocctl", 0x08FFF7A0u, "sceNetAdhocctlScan",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            s.scanning = true;
            s.scan_done = Clock::now() + std::chrono::milliseconds(800);
            ok(ctx);
        });
    // sceNetAdhocctlGetScanInfo(length*, buffer*): the networks in reach (the other game's, if it made one).
    reg(rt, "sceNetAdhocctl", 0x81AEE1BEu, "sceNetAdhocctlGetScanInfo",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            constexpr std::uint32_t kEntry = 0x1Cu;
            const bool found = s.peer_seen && s.peer_hosting && s.peer_connected;
            const std::uint32_t needed = found ? kEntry : 0u;
            if (ctx.gpr[4] == 0u) return ctx.set_gpr(2, 0x80410B12u);  // invalid argument
            if (ctx.gpr[5] == 0u) {
                mem.store32(ctx.gpr[4], needed);
                return ok(ctx);
            }
            if (found && mem.load32(ctx.gpr[4]) >= kEntry) {
                const std::uint32_t at = ctx.gpr[5];
                mem.zero(at, kEntry);
                mem.store32(at + 0x00u, 0u);   // next
                mem.store32(at + 0x04u, 1u);   // channel
                for (std::size_t i = 0; i < 8u; ++i) mem.store8(at + 0x08u + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(s.peer_group[i]));
                write_mac(mem, at + 0x10u, s.peer_mac);
                mem.store32(at + 0x18u, 1u);   // mode
                mem.store32(ctx.gpr[4], kEntry);
            } else {
                mem.store32(ctx.gpr[4], 0u);
            }
            ok(ctx);
        });
    // sceNetAdhocctlJoin(scanInfo*)
    reg(rt, "sceNetAdhocctl", 0x5E7F79C9u, "sceNetAdhocctlJoin",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            s.group = {};
            for (std::size_t i = 0; i < s.group.size() && ctx.gpr[4] != 0u; ++i)
                s.group[i] = static_cast<char>(r.memory().load8(ctx.gpr[4] + 0x08u + static_cast<std::uint32_t>(i)));
            s.connected = true;
            s.group_hosting = false;
            std::cerr << "[adhoc] joined the network \"" << group_text(s.group) << "\"\n";
            send_beacon(s);
            s.events.push_back({kEventConnect, 0u});
            ok(ctx);
        });
    reg(rt, "sceNetAdhocctl", 0x34401D65u, "sceNetAdhocctlDisconnect",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            if (s.connected) s.events.push_back({kEventDisconnect, 0u});
            s.connected = s.group_hosting = false;
            s.group = {};
            send_beacon(s);
            ok(ctx);
        });
    // sceNetAdhocctlGetPeerList(length*, buffer*): the other game, once it is in the same network.
    reg(rt, "sceNetAdhocctl", 0xE162CB14u, "sceNetAdhocctlGetPeerList",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            constexpr std::uint32_t kEntry = 152u;
            const bool found = s.connected && s.peer_seen && s.peer_connected && s.peer_group == s.group;
            if (trace() && ctx.gpr[5] != 0u)
                std::cerr << "[adhoc] peer list: found " << found << " (connected " << s.connected << ", seen " << s.peer_seen
                          << ", peer in a network " << s.peer_connected << ", \"" << group_text(s.peer_group) << "\" vs \""
                          << group_text(s.group) << "\", room " << mem.load32(ctx.gpr[4]) << ")\n";
            if (ctx.gpr[4] == 0u) return ctx.set_gpr(2, 0x80410B12u);
            if (ctx.gpr[5] == 0u) {
                mem.store32(ctx.gpr[4], found ? kEntry : 0u);
                return ok(ctx);
            }
            if (found && mem.load32(ctx.gpr[4]) >= kEntry) {
                const std::uint32_t at = ctx.gpr[5];
                mem.zero(at, kEntry);
                for (std::size_t i = 0; i < s.peer_nickname.size() && i < 127u; ++i)
                    mem.store8(at + 4u + static_cast<std::uint32_t>(i), static_cast<std::uint8_t>(s.peer_nickname[i]));
                write_mac(mem, at + 132u, s.peer_mac);
                mem.store32(at + 140u, 0x400u);  // flags
                mem.store32(ctx.gpr[4], kEntry);
            } else {
                mem.store32(ctx.gpr[4], 0u);
            }
            ok(ctx);
        });

    // sceUtilityGetSystemParamString(id, buffer*, length): the player's nickname
    // (id 1) is what the other game shows; the network menus spin forever on
    // whatever was in the buffer before.
    reg(rt, "sceUtility", 0x34B78343u, "sceUtilityGetSystemParamString",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            configure(s);
            const std::string text = ctx.gpr[4] == 1u ? (s.hosting ? "Player 1" : "Player 2") : "";
            const std::uint32_t length = ctx.gpr[6];
            if (ctx.gpr[5] != 0u && length != 0u) {
                const std::uint32_t n = std::min<std::uint32_t>(static_cast<std::uint32_t>(text.size()), length - 1u);
                for (std::uint32_t i = 0; i < n; ++i) r.memory().store8(ctx.gpr[5] + i, static_cast<std::uint8_t>(text[i]));
                r.memory().store8(ctx.gpr[5] + n, 0u);
            }
            ok(ctx);
        });

    // sceUtilityMsgDialog: the message box. Nobody sees it yet: it is answered
    // "yes / OK" at once, and its text goes to the log.
    reg(rt, "sceUtility", 0x2AD8E239u, "sceUtilityMsgDialogInitStart",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            s.dialog_params = ctx.gpr[4];
            s.dialog_status = kDialogInit;
            s.dialog_updates = 0;
            const std::uint32_t mode = mem.load32(s.dialog_params + 0x34u);
            s.message = mode == 0u ? "error " + psprecomp::hex32(mem.load32(s.dialog_params + 0x38u))
                                   : mem.read_c_string(s.dialog_params + 0x3Cu, 512u);
            std::cerr << "[adhoc] message box: " << s.message << "\n";
            ok(ctx);
        });
    reg(rt, "sceUtility", 0x95FC253Bu, "sceUtilityMsgDialogUpdate",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            if (s.dialog_status == kDialogInit) s.dialog_status = kDialogVisible;
            else if (s.dialog_status == kDialogVisible && ++s.dialog_updates > 30) {
                r.memory().store32(s.dialog_params + 0x30u, 0u);   // result
                r.memory().store32(s.dialog_params + 0x240u, 1u);  // button: yes / OK
                s.dialog_status = kDialogQuit;
            }
            ok(ctx);
        });
    reg(rt, "sceUtility", 0x9A1C91D7u, "sceUtilityMsgDialogGetStatus",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            ctx.set_gpr(2, s.dialog_status);
            if (s.dialog_status == kDialogFinished) s.dialog_status = kDialogNone;
        });
    reg(rt, "sceUtility", 0x67AF3428u, "sceUtilityMsgDialogShutdownStart",
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx, State &s) {
            s.dialog_status = kDialogFinished;
            ok(ctx);
        });
}

void adhoc_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx) {
    State &s = state();
    std::unique_lock lock(s.mutex);
    if (s.socket == kNoSocket && s.configured) return;
    pump(s);
    deliver(rt, ctx, s, lock);
}

AdhocStatus adhoc_status() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    AdhocStatus status;
    status.enabled = s.socket != kNoSocket;
    status.hosting = s.hosting;
    status.peer_seen = s.peer_seen;
    status.group = group_text(s.group);
    status.sent = s.sent;
    status.received = s.received;
    status.message = s.message;
    return status;
}

}  // namespace spongebob
