#include "spongebob_adhoc.hpp"

#include "spongebob_guest_call.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_rooms.hpp"
#include "spongebob_savedata.hpp"
#include "psprecomp/common.hpp"
#include "psprecomp/guest_memory.hpp"

#include <array>
#include <chrono>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <algorithm>
#include <deque>
#include <filesystem>
#include <future>
#include <random>
#include <thread>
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
#include <signal.h>
#include <spawn.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
using socket_t = int;
constexpr socket_t kNoSocket = -1;
#endif

namespace spongebob {
namespace {

using Clock = std::chrono::steady_clock;
using Mac = std::array<std::uint8_t, 6>;
using Group = std::array<char, 8>;

constexpr std::uint16_t kDefaultPort = kAdhocDefaultPort;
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

// Another game in reach: what its beacons say, and where its packets come from
// (the host itself, for the others behind it).
struct Peer {
    Mac mac{};
    Group group{};
    bool connected{};
    bool hosting{};
    std::string nickname;
    Endpoint via{};
    Clock::time_point seen{};
};

enum class RoomStep { None, Resolving, Asking, Registering, Ready, Failed };

struct State {
    std::mutex mutex;
    bool configured{};
    AdhocMode mode{AdhocMode::Off};
    bool online{};            // through a room code
    std::string target;       // join: address or code
    std::uint16_t port{kDefaultPort};
    std::string name;
    socket_t socket{kNoSocket};
    // join: where the host may be (all its addresses, until one answers), then where it is
    std::vector<Endpoint> host_candidates;
    std::optional<Endpoint> host_at;
    // host: the guests' addresses (from the room server, until they talk; then from their packets)
    std::vector<Endpoint> guest_candidates;
    std::map<std::uint32_t, Endpoint> guests;  // by the last bytes of their address
    std::vector<Peer> peers;
    Clock::time_point last_beacon{};
    // Room codes.
    RoomStep room_step{RoomStep::None};
    std::string code, token, room_note;
    StunId stun_id{};
    std::vector<Endpoint> stun_servers;
    std::optional<Endpoint> public_endpoint;
    std::future<std::vector<Endpoint>> resolving;
    std::future<RoomReply> request;
    Clock::time_point step_at{}, last_stun{}, last_poll{};
    // This game, as the PSP sees it.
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
    std::string error;
    bool pending_local{};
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

std::uint32_t mac_key(const Mac &mac) {
    return (std::uint32_t{mac[2]} << 24u) | (std::uint32_t{mac[3]} << 16u) | (std::uint32_t{mac[4]} << 8u) | mac[5];
}

Endpoint endpoint_of(const sockaddr_in &address) { return {address.sin_addr.s_addr, address.sin_port}; }

// --- the socket -----------------------------------------------------------------------------------

void close_socket(State &s) {
    if (s.socket == kNoSocket) return;
#ifdef _WIN32
    closesocket(s.socket);
#else
    close(s.socket);
#endif
    s.socket = kNoSocket;
}

void send_to(State &s, const Endpoint &to, const void *bytes, std::size_t size) {
    if (s.socket == kNoSocket) return;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_addr.s_addr = to.address;
    address.sin_port = to.port;
    (void)sendto(s.socket, static_cast<const char *>(bytes), static_cast<int>(size), 0,
                 reinterpret_cast<const sockaddr *>(&address), sizeof address);
}

std::uint16_t bound_port(State &s) {
    sockaddr_in local{};
    socklen_t size = sizeof local;
    if (s.socket == kNoSocket || getsockname(s.socket, reinterpret_cast<sockaddr *>(&local), &size) != 0) return 0u;
    return ntohs(local.sin_port);
}

bool open_socket(State &s, std::uint16_t port) {
#ifdef _WIN32
    static const bool wsa = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    if (!wsa) return false;
#endif
    s.socket = ::socket(AF_INET, SOCK_DGRAM, 0);
    if (s.socket == kNoSocket) return false;
#ifdef _WIN32
    u_long nonblocking = 1;
    ioctlsocket(s.socket, FIONBIO, &nonblocking);
#else
    fcntl(s.socket, F_SETFL, fcntl(s.socket, F_GETFL, 0) | O_NONBLOCK);
#endif
    sockaddr_in local{};
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(INADDR_ANY);
    local.sin_port = htons(port);
    if (bind(s.socket, reinterpret_cast<const sockaddr *>(&local), sizeof local) == 0) return true;
    close_socket(s);
    return false;
}

std::optional<Endpoint> resolve(const std::string &host, std::uint16_t port) {
    if (auto parsed = parse_endpoint(host + ":" + std::to_string(port))) return parsed;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo *result = nullptr;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &result) != 0 || result == nullptr) return std::nullopt;
    sockaddr_in address{};
    std::memcpy(&address, result->ai_addr, sizeof address);
    freeaddrinfo(result);
    return Endpoint{address.sin_addr.s_addr, htons(port)};
}

void reset_network(State &s) {
    close_socket(s);
    s.host_candidates.clear();
    s.host_at.reset();
    s.guest_candidates.clear();
    s.guests.clear();
    s.peers.clear();
    s.room_step = RoomStep::None;
    s.code.clear();
    s.token.clear();
    s.room_note.clear();
    s.public_endpoint.reset();
    s.error.clear();
}

void leave_room(State &s) {
    if (s.token.empty()) return;
    const std::string path = "/leave?code=" + s.code + "&token=" + s.token;
    s.token.clear();
    std::thread([path] { (void)room_request(path); }).detach();
}

void start(State &s) {
    reset_network(s);
    if (s.mode == AdhocMode::Off) return;
    // A made-up address: the host is always ...:01, a guest something else.
    std::random_device random;
    s.mac = {0x02, 0x0C, 0xAB, static_cast<std::uint8_t>(random()), static_cast<std::uint8_t>(random()),
             static_cast<std::uint8_t>(s.mode == AdhocMode::Host ? 1u : 2u + random() % 250u)};
    if (s.mode == AdhocMode::Host) s.mac[3] = s.mac[4] = 0u;
    if (!open_socket(s, s.mode == AdhocMode::Host ? s.port : 0u) && !open_socket(s, 0u)) {
        s.error = "Could not open a network port.";
        std::cerr << "[adhoc] " << s.error << "\n";
        return;
    }
    if (s.mode == AdhocMode::Host && bound_port(s) != s.port)
        std::cerr << "[adhoc] port " << s.port << " is taken; using " << bound_port(s) << "\n";
    const bool code = s.mode == AdhocMode::Join && looks_like_room_code(s.target);
    if (s.online || code) {
        if (room_server().empty()) {
            s.error = "There is no room server.";
            return;
        }
        if (code) {
            s.code = s.target;
            for (char &c : s.code) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        }
        for (std::uint8_t &byte : s.stun_id) byte = static_cast<std::uint8_t>(random());
        s.resolving = std::async(std::launch::async, stun_servers);
        s.room_step = RoomStep::Resolving;
        s.step_at = Clock::now();
    } else if (s.mode == AdhocMode::Join) {
        std::string host = s.target;
        std::uint16_t port = s.port;
        if (const auto colon = host.find(':'); colon != std::string::npos) {
            port = static_cast<std::uint16_t>(std::atoi(host.c_str() + colon + 1));
            host.resize(colon);
        }
        const auto at = resolve(host, port);
        if (!at) {
            s.error = "Cannot find " + host + ".";
            std::cerr << "[adhoc] " << s.error << "\n";
            return;
        }
        s.host_candidates.push_back(*at);
    }
    std::cerr << "[adhoc] " << (s.mode == AdhocMode::Host ? "hosting" : "joining " + s.target) << " on port "
              << bound_port(s) << " as " << mac_text(s.mac) << (s.online ? " (room code)" : "") << "\n";
}

void configure(State &s) {
    if (s.configured) return;
    s.configured = true;
    s.name = spongebob_render_configuration().coop.name;
    const char *text = std::getenv("PSPRECOMP_ADHOC");
    const std::string mode = text != nullptr ? text : "";
    if (mode.empty() || mode == "off" || mode == "0") return;
    if (mode == "local") {  // headless tests: open player 2's window at once
        s.pending_local = true;
        return;
    }
    if (mode.rfind("host", 0) == 0) {
        s.mode = AdhocMode::Host;
        s.online = mode.rfind("host-online", 0) == 0;
        if (const auto colon = mode.find(':'); colon != std::string::npos)
            s.port = static_cast<std::uint16_t>(std::atoi(mode.c_str() + colon + 1));
    } else if (mode.rfind("join:", 0) == 0) {
        s.mode = AdhocMode::Join;
        s.target = mode.substr(5);
    } else {
        std::cerr << "[adhoc] PSPRECOMP_ADHOC=" << mode << ": expected host[:port], host-online or join:<address|code>\n";
        return;
    }
    start(s);
}

// --- room codes (as online co-op does, spongebob_coop.cpp) ----------------------------------------

template <typename T> bool ready(const std::future<T> &future) {
    return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

void room_failed(State &s, const std::string &why) {
    s.room_step = RoomStep::Failed;
    s.error = why;
    std::cerr << "[adhoc] room: " << why << "\n";
}

void room_poll(State &s) {
    const auto now = Clock::now();
    switch (s.room_step) {
    case RoomStep::None:
    case RoomStep::Failed: return;
    case RoomStep::Resolving:
        if (!ready(s.resolving)) return;
        s.stun_servers = s.resolving.get();
        s.room_step = RoomStep::Asking;
        s.step_at = now;
        [[fallthrough]];
    case RoomStep::Asking: {
        const bool waited = now - s.step_at > std::chrono::milliseconds(2500) || s.stun_servers.empty();
        if (!waited && !(s.public_endpoint && now - s.step_at > std::chrono::milliseconds(300))) {
            if (now - s.last_stun > std::chrono::milliseconds(300)) {
                const auto request = stun_request(s.stun_id);
                for (const Endpoint &server : s.stun_servers) send_to(s, server, request.data(), request.size());
                s.last_stun = now;
            }
            return;
        }
        const std::uint16_t port = bound_port(s);
        std::string endpoints;
        if (s.public_endpoint) endpoints = endpoint_text(*s.public_endpoint);
        if (const auto lan = local_address()) endpoints += (endpoints.empty() ? "" : ",") + endpoint_text({*lan, htons(port)});
        const std::string self = "eps=" + endpoints + "&port=" + std::to_string(port);
        // Its own "version": a mini games room is not a co-op one.
        const std::string who = "v=" + url_encode(std::string(OCEANCRAB_VERSION) + "+mini") + "&name=" + url_encode(s.name) + "&";
        const std::string path = s.mode == AdhocMode::Host ? "/host?" + who + self : "/join?code=" + s.code + "&" + who + self;
        s.request = std::async(std::launch::async, [path] { return room_request(path); });
        s.room_step = RoomStep::Registering;
        return;
    }
    case RoomStep::Registering: {
        if (!ready(s.request)) return;
        const RoomReply reply = s.request.get();
        if (const std::string why = reply.error(); !why.empty()) return room_failed(s, why);
        if (s.mode == AdhocMode::Host) {
            s.code = reply.get("code");
            s.token = reply.get("token");
            std::cerr << "[adhoc] room code " << s.code << "\n";
        } else {
            s.host_candidates = parse_endpoints(reply.get("host"));
            if (s.host_candidates.empty()) return room_failed(s, "The room server gave no address for the host.");
            std::cerr << "[adhoc] room: the host is at " << reply.get("host") << "\n";
        }
        s.room_step = RoomStep::Ready;
        s.last_poll = now;
        return;
    }
    case RoomStep::Ready:
        if (s.mode != AdhocMode::Host) return;
        if (ready(s.request)) {
            const RoomReply reply = s.request.get();
            if (reply.status == 404) {  // the code expired: get another
                s.code.clear();
                s.token.clear();
                s.room_step = RoomStep::Asking;
                s.step_at = now - std::chrono::seconds(3);
                return;
            }
            for (const auto &[key, value] : reply.lines) {
                if (key != "guest") continue;
                const std::size_t a = value.find(' '), b = value.find(' ', a + 1u);
                if (a == std::string::npos) continue;
                for (const Endpoint &endpoint : parse_endpoints(value.substr(a + 1u, b - a - 1u)))
                    if (std::find(s.guest_candidates.begin(), s.guest_candidates.end(), endpoint) == s.guest_candidates.end())
                        s.guest_candidates.push_back(endpoint);
            }
        }
        if (!s.request.valid() && now - s.last_poll > std::chrono::seconds(1)) {
            const std::string path = "/poll?code=" + s.code + "&token=" + s.token;
            s.request = std::async(std::launch::async, [path] { return room_request(path); });
            s.last_poll = now;
        }
        return;
    }
}

// --- beacons and datagrams ------------------------------------------------------------------------

Beacon make_beacon(const State &s) {
    Beacon beacon{};
    beacon.header = {kMagic, kVersion, 1u};
    beacon.mac = s.mac;
    beacon.group = s.group;
    beacon.connected = s.connected ? 1u : 0u;
    beacon.hosting = s.group_hosting ? 1u : 0u;
    std::snprintf(beacon.nickname, sizeof beacon.nickname, "%s", s.name.c_str());
    return beacon;
}

// Everything goes to the host, which passes it on; the host sends to the guests.
void send_out(State &s, const void *bytes, std::size_t size, const Mac *to = nullptr, const Endpoint *except = nullptr) {
    if (s.mode == AdhocMode::Join) {
        if (s.host_at) send_to(s, *s.host_at, bytes, size);
        else
            for (const Endpoint &candidate : s.host_candidates) send_to(s, candidate, bytes, size);
        return;
    }
    if (to != nullptr && !is_broadcast(*to)) {
        if (const auto found = s.guests.find(mac_key(*to)); found != s.guests.end()) send_to(s, found->second, bytes, size);
        return;
    }
    for (const auto &[key, at] : s.guests)
        if (except == nullptr || !(at == *except)) send_to(s, at, bytes, size);
}

void send_beacon(State &s) {
    const Beacon beacon = make_beacon(s);
    send_out(s, &beacon, sizeof beacon);
    // The host also knocks on the doors of guests that have not talked yet (opens their routers).
    if (s.mode == AdhocMode::Host)
        for (const Endpoint &candidate : s.guest_candidates) send_to(s, candidate, &beacon, sizeof beacon);
    s.last_beacon = Clock::now();
}

Peer *peer_of(State &s, const Mac &mac) {
    for (Peer &peer : s.peers)
        if (peer.mac == mac) return &peer;
    return nullptr;
}

void on_beacon(State &s, const Beacon &beacon, const Endpoint &from) {
    if (beacon.mac == s.mac) return;
    Peer *peer = peer_of(s, beacon.mac);
    if (peer == nullptr) {
        s.peers.push_back({});
        peer = &s.peers.back();
        peer->mac = beacon.mac;
        std::cerr << "[adhoc] " << std::string(beacon.nickname, strnlen(beacon.nickname, sizeof beacon.nickname)) << " is there ("
                  << mac_text(beacon.mac) << ", " << endpoint_text(from) << ")\n";
    }
    peer->group = beacon.group;
    peer->connected = beacon.connected != 0u;
    peer->hosting = beacon.hosting != 0u;
    peer->nickname.assign(beacon.nickname, strnlen(beacon.nickname, sizeof beacon.nickname));
    peer->via = from;
    peer->seen = Clock::now();
}

void deliver_datagram(State &s, const Datagram &datagram, const std::uint8_t *payload, std::size_t size) {
    for (auto &[id, socket] : s.sockets) {
        if (socket.port != datagram.destination_port) continue;
        Packet packet;
        packet.source = datagram.source;
        packet.port = datagram.source_port;
        packet.data.assign(payload, payload + size);
        if (socket.queue.size() < 256u) socket.queue.push_back(std::move(packet));
        ++s.received;
        return;
    }
}

void pump(State &s) {
    configure(s);
    if (s.socket == kNoSocket) return;
    room_poll(s);
    const auto now = Clock::now();
    if (now - s.last_beacon > std::chrono::milliseconds(200)) send_beacon(s);
    std::array<std::uint8_t, 2048> buffer{};
    for (;;) {
        sockaddr_in address{};
        socklen_t address_size = sizeof address;
        const auto got = recvfrom(s.socket, reinterpret_cast<char *>(buffer.data()), static_cast<int>(buffer.size()), 0,
                                  reinterpret_cast<sockaddr *>(&address), &address_size);
        if (got <= 0) break;
        const auto size = static_cast<std::size_t>(got);
        const Endpoint from = endpoint_of(address);
        Header header{};
        if (size >= sizeof header) std::memcpy(&header, buffer.data(), sizeof header);
        if (size < sizeof header || header.magic != kMagic) {
            if (const auto mine = stun_answer(buffer.data(), size, s.stun_id); mine && !s.public_endpoint) {
                s.public_endpoint = *mine;
                std::cerr << "[adhoc] room: the internet sees this computer at " << endpoint_text(*mine) << "\n";
            }
            continue;
        }
        if (header.version != kVersion) continue;
        if (s.mode == AdhocMode::Join && !s.host_at) {
            s.host_at = from;  // the first of the host's addresses to answer
            std::cerr << "[adhoc] the host answered from " << endpoint_text(from) << "\n";
        }
        if (s.mode == AdhocMode::Join && !(from == *s.host_at)) {
            // The host may answer from another of its addresses (its public one, its LAN one).
            if (std::find(s.host_candidates.begin(), s.host_candidates.end(), from) == s.host_candidates.end()) continue;
            s.host_at = from;
        }
        if (header.type == 1u && size >= sizeof(Beacon)) {
            Beacon beacon{};
            std::memcpy(&beacon, buffer.data(), sizeof beacon);
            if (s.mode == AdhocMode::Host && beacon.mac != s.mac) {
                if (s.guests.size() < 3u || s.guests.count(mac_key(beacon.mac)) != 0u) s.guests[mac_key(beacon.mac)] = from;
                send_out(s, buffer.data(), size, nullptr, &from);  // the other guests learn about this one
            }
            on_beacon(s, beacon, from);
        } else if (header.type == 2u && size >= sizeof(Datagram)) {
            Datagram datagram{};
            std::memcpy(&datagram, buffer.data(), sizeof datagram);
            if (s.mode == AdhocMode::Host && datagram.destination != s.mac) send_out(s, buffer.data(), size, &datagram.destination, &from);
            if (is_broadcast(datagram.destination) || datagram.destination == s.mac)
                deliver_datagram(s, datagram, buffer.data() + sizeof(Datagram), size - sizeof(Datagram));
        }
    }
    // Games that went quiet have left.
    for (auto it = s.peers.begin(); it != s.peers.end();) {
        if (now - it->seen > std::chrono::seconds(6)) {
            std::cerr << "[adhoc] " << it->nickname << " left\n";
            s.guests.erase(mac_key(it->mac));
            it = s.peers.erase(it);
        } else {
            ++it;
        }
    }
    if (s.scanning && now >= s.scan_done) {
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
            const Mac to = read_mac(r.memory(), ctx.gpr[5]);
            std::vector<std::uint8_t> bytes(sizeof(Datagram) + length);
            Datagram datagram{};
            datagram.header = {kMagic, kVersion, 2u};
            datagram.source = s.mac;
            datagram.destination = to;
            datagram.source_port = found->second.port;
            datagram.destination_port = static_cast<std::uint16_t>(ctx.gpr[6]);
            std::memcpy(bytes.data(), &datagram, sizeof datagram);
            if (length != 0u) r.memory().copy_out(ctx.gpr[7], std::span(bytes.data() + sizeof datagram, length));
            send_out(s, bytes.data(), bytes.size(), &to);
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
    // sceNetAdhocctlGetScanInfo(length*, buffer*): the networks in reach (the host's).
    reg(rt, "sceNetAdhocctl", 0x81AEE1BEu, "sceNetAdhocctlGetScanInfo",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            constexpr std::uint32_t kEntry = 0x1Cu;
            std::vector<const Peer *> found;
            for (const Peer &peer : s.peers)
                if (peer.hosting && peer.connected) found.push_back(&peer);
            if (ctx.gpr[4] == 0u) return ctx.set_gpr(2, 0x80410B12u);  // invalid argument
            if (ctx.gpr[5] == 0u) {
                mem.store32(ctx.gpr[4], static_cast<std::uint32_t>(found.size()) * kEntry);
                return ok(ctx);
            }
            const std::uint32_t room = mem.load32(ctx.gpr[4]) / kEntry;
            const std::uint32_t count = std::min<std::uint32_t>(room, static_cast<std::uint32_t>(found.size()));
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t at = ctx.gpr[5] + i * kEntry;
                mem.zero(at, kEntry);
                mem.store32(at + 0x00u, i + 1u < count ? at + kEntry : 0u);  // next
                mem.store32(at + 0x04u, 1u);                                 // channel
                for (std::size_t k = 0; k < 8u; ++k)
                    mem.store8(at + 0x08u + static_cast<std::uint32_t>(k), static_cast<std::uint8_t>(found[i]->group[k]));
                write_mac(mem, at + 0x10u, found[i]->mac);
                mem.store32(at + 0x18u, 1u);  // mode
            }
            mem.store32(ctx.gpr[4], count * kEntry);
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
    // sceNetAdhocctlGetPeerList(length*, buffer*): the other games in the same network.
    reg(rt, "sceNetAdhocctl", 0xE162CB14u, "sceNetAdhocctlGetPeerList",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            auto &mem = r.memory();
            constexpr std::uint32_t kEntry = 152u;
            std::vector<const Peer *> found;
            if (s.connected)
                for (const Peer &peer : s.peers)
                    if (peer.connected && peer.group == s.group) found.push_back(&peer);
            if (ctx.gpr[4] == 0u) return ctx.set_gpr(2, 0x80410B12u);
            if (ctx.gpr[5] == 0u) {
                mem.store32(ctx.gpr[4], static_cast<std::uint32_t>(found.size()) * kEntry);
                return ok(ctx);
            }
            const std::uint32_t room = mem.load32(ctx.gpr[4]) / kEntry;
            const std::uint32_t count = std::min<std::uint32_t>(room, static_cast<std::uint32_t>(found.size()));
            for (std::uint32_t i = 0; i < count; ++i) {
                const std::uint32_t at = ctx.gpr[5] + i * kEntry;
                mem.zero(at, kEntry);
                mem.store32(at, i + 1u < count ? at + kEntry : 0u);  // next
                const std::string &name = found[i]->nickname;
                for (std::size_t k = 0; k < name.size() && k < 127u; ++k)
                    mem.store8(at + 4u + static_cast<std::uint32_t>(k), static_cast<std::uint8_t>(name[k]));
                write_mac(mem, at + 132u, found[i]->mac);
                mem.store32(at + 140u, 0x400u);  // flags
            }
            mem.store32(ctx.gpr[4], count * kEntry);
            ok(ctx);
        });

    // sceUtilityGetSystemParamString(id, buffer*, length): the player's nickname
    // (id 1) is what the other game shows; the network menus spin forever on
    // whatever was in the buffer before.
    reg(rt, "sceUtility", 0x34B78343u, "sceUtilityGetSystemParamString",
        [](psprecomp::Runtime &r, psprecomp::AllegrexContext &ctx, State &s) {
            configure(s);
            const std::string text = ctx.gpr[4] == 1u ? s.name : "";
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
    configure(s);
    if (s.pending_local) {
        s.pending_local = false;
        lock.unlock();
        if (const std::string why = adhoc_start_local(); !why.empty()) std::cerr << "[adhoc] " << why << "\n";
        lock.lock();
    }
    if (s.socket == kNoSocket && s.configured) return;
    pump(s);
    deliver(rt, ctx, s, lock);
}

AdhocStatus adhoc_status() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    configure(s);
    AdhocStatus status;
    status.mode = s.mode;
    status.online = s.online;
    status.target = s.target;
    status.enabled = s.socket != kNoSocket;
    status.code = s.code;
    status.waiting_for_code = s.mode == AdhocMode::Host && s.online && s.code.empty() && s.room_step != RoomStep::Failed;
    status.error = s.error;
    status.host_found = s.mode == AdhocMode::Host || s.host_at.has_value();
    for (const Peer &peer : s.peers) status.players.push_back(peer.nickname);
    status.group = group_text(s.group);
    status.sent = s.sent;
    status.received = s.received;
    status.message = s.message;
    status.port = bound_port(s);
    return status;
}

// --- local mini games: the second copy ---------------------------------------------------------------

namespace {
std::vector<std::string> g_arguments;
int g_seat = -1;
#ifdef _WIN32
HANDLE g_second = nullptr;
#else
pid_t g_second = 0;
#endif

bool second_running() {
#ifdef _WIN32
    return g_second != nullptr && WaitForSingleObject(g_second, 0) == WAIT_TIMEOUT;
#else
    return g_second > 0 && waitpid(g_second, nullptr, WNOHANG) == 0;
#endif
}
}  // namespace

void adhoc_set_command_line(int argc, char **argv) {
    g_arguments.assign(argv, argv + argc);
}

int adhoc_seat() {
    if (g_seat < 0) {
        const char *text = std::getenv("PSPRECOMP_SEAT");
        g_seat = text != nullptr && std::atoi(text) == 2 ? 2 : 0;
    }
    if (g_seat == 1 && !second_running()) g_seat = 0;  // player 2 closed their window
    return g_seat;
}

std::string adhoc_start_local() {
    if (adhoc_seat() == 2) return "This is already player 2's window.";
    adhoc_stop_local();
    adhoc_set(AdhocMode::Host, "", false, kAdhocDefaultPort);
    const AdhocStatus status = adhoc_status();
    if (!status.enabled) return status.error.empty() ? "Could not open a network port." : status.error;
    // Player 2 plays on a copy of the memory stick: two games must not write one save.
    std::string stick = "off";
    if (const auto &root = memory_stick_root(); !root.empty()) {
        std::error_code ec;
        const std::filesystem::path copy = root.parent_path() / (root.filename().string() + "-player2");
        std::filesystem::remove_all(copy, ec);
        std::filesystem::copy(root, copy, std::filesystem::copy_options::recursive, ec);
        if (!ec) stick = copy.string();
    }
    std::vector<std::pair<std::string, std::string>> overrides = {
        {"PSPRECOMP_ADHOC", "join:127.0.0.1:" + std::to_string(status.port)},
        {"PSPRECOMP_SEAT", "2"},
        {"PSPRECOMP_MEMORY_STICK", stick},
        {"PSPRECOMP_DISCORD", "0"},
        {"PSPRECOMP_COOP", "off"},
    };
    // PSPRECOMP_SEAT2_<NAME>=value: PSPRECOMP_<NAME> for player 2's copy only (tests).
#ifdef _WIN32
    for (char **entry = _environ; entry != nullptr && *entry != nullptr; ++entry) {
#else
    for (char **entry = environ; *entry != nullptr; ++entry) {
#endif
        const std::string text = *entry;
        if (text.rfind("PSPRECOMP_SEAT2_", 0) != 0) continue;
        const auto equals = text.find('=');
        if (equals == std::string::npos) continue;
        overrides.emplace_back("PSPRECOMP_" + text.substr(16u, equals - 16u), text.substr(equals + 1u));
    }
#ifdef _WIN32
    std::string block;
    if (char *strings = GetEnvironmentStringsA()) {
        for (const char *entry = strings; *entry != '\0'; entry += std::strlen(entry) + 1u) {
            const std::string text = entry;
            bool replaced = false;
            for (const auto &[key, value] : overrides)
                if (_strnicmp(text.c_str(), (key + "=").c_str(), key.size() + 1u) == 0) replaced = true;
            if (!replaced) block += text + '\0';
        }
        FreeEnvironmentStringsA(strings);
    }
    for (const auto &[key, value] : overrides) block += key + "=" + value + '\0';
    block += '\0';
    STARTUPINFOA startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    std::string command = GetCommandLineA();
    if (!CreateProcessA(nullptr, command.data(), nullptr, nullptr, FALSE, 0, block.data(), nullptr, &startup, &process))
        return "Could not start player 2's window.";
    CloseHandle(process.hThread);
    g_second = process.hProcess;
#else
    std::vector<std::string> environment;
    for (char **entry = environ; *entry != nullptr; ++entry) {
        const std::string text = *entry;
        bool replaced = false;
        for (const auto &[key, value] : overrides)
            if (text.rfind(key + "=", 0) == 0) replaced = true;
        if (!replaced) environment.push_back(text);
    }
    for (const auto &[key, value] : overrides) environment.push_back(key + "=" + value);
    std::vector<char *> envp, argv;
    for (std::string &text : environment) envp.push_back(text.data());
    envp.push_back(nullptr);
    std::vector<std::string> arguments = g_arguments;
    if (arguments.empty()) arguments.push_back("SpongeBobNative");
    for (std::string &text : arguments) argv.push_back(text.data());
    argv.push_back(nullptr);
    pid_t pid = 0;
    if (posix_spawn(&pid, "/proc/self/exe", nullptr, nullptr, argv.data(), envp.data()) != 0)
        return "Could not start player 2's window.";
    g_second = pid;
#endif
    g_seat = 1;
    std::cerr << "[adhoc] local mini games: player 2's window started (joins port " << status.port << ")\n";
    return {};
}

void adhoc_stop_local() {
    if (second_running()) {
#ifdef _WIN32
        TerminateProcess(g_second, 0);
#else
        kill(g_second, SIGTERM);
#endif
    }
#ifdef _WIN32
    if (g_second != nullptr) CloseHandle(g_second);
    g_second = nullptr;
#else
    if (g_second > 0) (void)waitpid(g_second, nullptr, WNOHANG);
    g_second = 0;
#endif
    if (g_seat == 1) g_seat = 0;
}

void adhoc_shutdown() {
    adhoc_stop_local();
    State &s = state();
    std::lock_guard lock(s.mutex);
    leave_room(s);
    close_socket(s);
}

void adhoc_set(AdhocMode mode, const std::string &target, bool online, std::uint16_t port) {
    State &s = state();
    std::lock_guard lock(s.mutex);
    configure(s);
    leave_room(s);
    s.mode = mode;
    s.target = target;
    s.online = online;
    s.port = port != 0u ? port : kDefaultPort;
    s.name = spongebob_render_configuration().coop.name;
    start(s);
}

}  // namespace spongebob
