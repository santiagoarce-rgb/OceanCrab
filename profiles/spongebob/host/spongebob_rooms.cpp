#include "spongebob_rooms.hpp"

#include "spongebob_render_config.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cstring>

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
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
using socket_t = int;
constexpr socket_t kNoSocket = -1;
#endif

#ifndef OCEANCRAB_ROOM_SERVER
#define OCEANCRAB_ROOM_SERVER ""
#endif
#ifndef OCEANCRAB_VERSION
#define OCEANCRAB_VERSION "dev"
#endif

namespace spongebob {
namespace {

constexpr const char *kCodeLetters = "ABCDEFGHJKLMNPQRSTUVWXYZ";  // as server/rooms hands out
constexpr std::uint32_t kStunCookie = 0x2112A442u;
constexpr int kTimeoutMs = 6000;

bool sockets_ready() {
#ifdef _WIN32
    static const bool ready = [] { WSADATA data; return WSAStartup(MAKEWORD(2, 2), &data) == 0; }();
    return ready;
#else
    return true;
#endif
}

void close_socket(socket_t s) {
#ifdef _WIN32
    closesocket(s);
#else
    close(s);
#endif
}

void set_blocking(socket_t s, bool blocking) {
#ifdef _WIN32
    u_long nonblocking = blocking ? 0 : 1;
    ioctlsocket(s, FIONBIO, &nonblocking);
#else
    const int flags = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, blocking ? flags & ~O_NONBLOCK : flags | O_NONBLOCK);
#endif
}

// Waits until `s` can be written to (connected) or read from.
bool wait_for(socket_t s, bool write, int timeout_ms) {
#ifdef _WIN32
    WSAPOLLFD entry{};
    entry.fd = s;
    entry.events = write ? POLLWRNORM : POLLRDNORM;
    if (WSAPoll(&entry, 1, timeout_ms) != 1) return false;
    return !write || (entry.revents & (POLLERR | POLLHUP)) == 0;
#else
    pollfd entry{s, static_cast<short>(write ? POLLOUT : POLLIN), 0};
    if (poll(&entry, 1, timeout_ms) != 1) return false;
    if (write) {
        int error = 0;
        socklen_t size = sizeof error;
        getsockopt(s, SOL_SOCKET, SO_ERROR, &error, &size);
        return error == 0;
    }
    return true;
#endif
}

struct Url {
    std::string host;
    std::uint16_t port{80u};
};

std::optional<Url> parse_url(std::string text) {
    for (const char *scheme : {"http://", "https://"})  // https: workers.dev answers plain http too
        if (text.rfind(scheme, 0u) == 0u) text.erase(0u, std::strlen(scheme));
    text = text.substr(0u, text.find('/'));
    if (text.empty()) return std::nullopt;
    Url url;
    if (const std::size_t colon = text.rfind(':'); colon != std::string::npos) {
        url.port = static_cast<std::uint16_t>(std::atoi(text.c_str() + colon + 1u));
        text.resize(colon);
    }
    url.host = text;
    return url.port != 0u ? std::optional<Url>(url) : std::nullopt;
}

std::string trimmed(std::string text) {
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) text.pop_back();
    return text;
}

}  // namespace

std::string room_server() {
    if (const char *env = std::getenv("PSPRECOMP_COOP_ROOMS")) return env;
    if (const std::string &configured = spongebob_render_configuration().coop.room_server; !configured.empty())
        return configured == "off" ? std::string{} : configured;
    return OCEANCRAB_ROOM_SERVER;
}

bool looks_like_room_code(const std::string &text) {
    return text.size() == 6u && std::all_of(text.begin(), text.end(), [](char c) {
               return std::strchr(kCodeLetters, std::toupper(static_cast<unsigned char>(c))) != nullptr && c != '\0';
           });
}

std::string RoomReply::get(const std::string &key) const {
    for (const auto &[k, v] : lines)
        if (k == key) return v;
    return {};
}

std::string RoomReply::error() const {
    if (status == 0) return "Could not reach the room server. Check your internet connection.";
    if (status == 200) return {};
    const std::string message = get("error");
    return message.empty() ? "The room server answered " + std::to_string(status) + "." : message;
}

std::string url_encode(const std::string &text) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out;
    for (const char c : text) {
        const auto byte = static_cast<unsigned char>(c);
        if (std::isalnum(byte) || c == '-' || c == '.' || c == '_' || c == '~') {
            out += c;
        } else {
            out += '%';
            out += kHex[byte >> 4];
            out += kHex[byte & 15u];
        }
    }
    return out;
}

RoomReply room_request(const std::string &path) {
    RoomReply reply;
    const std::optional<Url> url = parse_url(room_server());
    if (!url || !sockets_ready()) return reply;
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo *found = nullptr;
    if (getaddrinfo(url->host.c_str(), std::to_string(url->port).c_str(), &hints, &found) != 0 || found == nullptr)
        return reply;
    const socket_t s = socket(AF_INET, SOCK_STREAM, 0);
    bool connected = false;
    if (s != kNoSocket) {
        set_blocking(s, false);
        connect(s, found->ai_addr, static_cast<int>(found->ai_addrlen));
        connected = wait_for(s, true, kTimeoutMs);
        set_blocking(s, true);
    }
    freeaddrinfo(found);
    if (!connected) {
        if (s != kNoSocket) close_socket(s);
        return reply;
    }
    // HTTP/1.0: the answer is never chunked, and ends when the server closes.
    const std::string request = "GET " + path + " HTTP/1.0\r\nHost: " + url->host + "\r\nUser-Agent: OceanCrab/" +
                                OCEANCRAB_VERSION + "\r\nAccept: text/plain\r\n\r\n";
    std::string answer;
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(kTimeoutMs);
    if (send(s, request.data(), static_cast<int>(request.size()), 0) == static_cast<int>(request.size())) {
        char block[2048];
        while (answer.size() < 64u * 1024u) {
            const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - std::chrono::steady_clock::now());
            if (left.count() <= 0 || !wait_for(s, false, static_cast<int>(left.count()))) break;
            const auto got = recv(s, block, sizeof block, 0);
            if (got <= 0) break;
            answer.append(block, static_cast<std::size_t>(got));
        }
    }
    close_socket(s);
    // "HTTP/1.1 200 OK" ... blank line, then "<key> <value>" lines.
    if (answer.rfind("HTTP/", 0u) != 0u || answer.find(' ') == std::string::npos) return reply;
    const std::size_t body = answer.find("\r\n\r\n");
    if (body == std::string::npos) return reply;
    reply.status = std::atoi(answer.c_str() + answer.find(' ') + 1u);
    std::size_t at = body + 4u;
    while (at < answer.size()) {
        std::size_t end = answer.find('\n', at);
        if (end == std::string::npos) end = answer.size();
        const std::string line = trimmed(answer.substr(at, end - at));
        at = end + 1u;
        if (line.empty()) continue;
        const std::size_t space = line.find(' ');
        reply.lines.emplace_back(line.substr(0u, space), space == std::string::npos ? std::string{} : line.substr(space + 1u));
    }
    if (reply.status == 0) reply.status = 500;
    return reply;
}

std::optional<Endpoint> parse_endpoint(const std::string &text) {
    const std::size_t colon = text.rfind(':');
    if (colon == std::string::npos) return std::nullopt;
    in_addr address{};
    if (inet_pton(AF_INET, text.substr(0u, colon).c_str(), &address) != 1) return std::nullopt;
    const int port = std::atoi(text.c_str() + colon + 1u);
    if (port <= 0 || port > 65535) return std::nullopt;
    return Endpoint{address.s_addr, htons(static_cast<std::uint16_t>(port))};
}

std::string endpoint_text(const Endpoint &endpoint) {
    in_addr address{};
    address.s_addr = endpoint.address;
    char ip[INET_ADDRSTRLEN] = "?";
    inet_ntop(AF_INET, &address, ip, sizeof ip);
    return std::string(ip) + ":" + std::to_string(ntohs(endpoint.port));
}

std::vector<Endpoint> parse_endpoints(const std::string &comma_separated) {
    std::vector<Endpoint> out;
    std::size_t at = 0u;
    while (at <= comma_separated.size() && out.size() < 8u) {
        std::size_t end = comma_separated.find(',', at);
        if (end == std::string::npos) end = comma_separated.size();
        if (const auto endpoint = parse_endpoint(comma_separated.substr(at, end - at));
            endpoint && std::find(out.begin(), out.end(), *endpoint) == out.end())
            out.push_back(*endpoint);
        at = end + 1u;
    }
    return out;
}

std::optional<std::uint32_t> local_address() {
    if (!sockets_ready()) return std::nullopt;
    // Connecting a UDP socket picks the outgoing interface without sending anything.
    const socket_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == kNoSocket) return std::nullopt;
    sockaddr_in remote{};
    remote.sin_family = AF_INET;
    remote.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &remote.sin_addr);  // TEST-NET-1: any routable address would do
    std::optional<std::uint32_t> found;
    sockaddr_in local{};
    socklen_t size = sizeof local;
    if (connect(s, reinterpret_cast<const sockaddr *>(&remote), sizeof remote) == 0 &&
        getsockname(s, reinterpret_cast<sockaddr *>(&local), &size) == 0 && local.sin_addr.s_addr != 0u &&
        (ntohl(local.sin_addr.s_addr) >> 24) != 127u)
        found = local.sin_addr.s_addr;
    close_socket(s);
    return found;
}

std::vector<Endpoint> stun_servers() {
    std::vector<Endpoint> out;
    if (!sockets_ready()) return out;
    for (const auto &[host, port] : {std::pair{"stun.l.google.com", "19302"}, std::pair{"stun.cloudflare.com", "3478"}}) {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        addrinfo *found = nullptr;
        if (getaddrinfo(host, port, &hints, &found) != 0 || found == nullptr) continue;
        sockaddr_in address{};
        std::memcpy(&address, found->ai_addr, sizeof address);
        freeaddrinfo(found);
        out.push_back({address.sin_addr.s_addr, address.sin_port});
    }
    return out;
}

std::array<std::uint8_t, 20> stun_request(const StunId &id) {
    std::array<std::uint8_t, 20> packet{0x00, 0x01, 0x00, 0x00,  // Binding Request, no attributes
                                        0x21, 0x12, 0xA4, 0x42};  // magic cookie
    std::copy(id.begin(), id.end(), packet.begin() + 8);
    return packet;
}

std::optional<Endpoint> stun_answer(const std::uint8_t *data, std::size_t size, const StunId &id) {
    const auto u16 = [&](std::size_t at) { return static_cast<std::uint16_t>(data[at] << 8 | data[at + 1u]); };
    if (size < 20u || u16(0u) != 0x0101u || !std::equal(id.begin(), id.end(), data + 8)) return std::nullopt;
    const std::size_t end = std::min<std::size_t>(size, 20u + u16(2u));
    std::optional<Endpoint> plain;
    for (std::size_t at = 20u; at + 4u <= end;) {
        const std::uint16_t type = u16(at), length = u16(at + 2u);
        const std::size_t value = at + 4u;
        if (value + length > end) break;
        // XOR-MAPPED-ADDRESS (0x0020), else MAPPED-ADDRESS (0x0001); IPv4 only.
        if ((type == 0x0020u || type == 0x0001u) && length >= 8u && data[value + 1u] == 0x01u) {
            std::uint16_t port = u16(value + 2u);
            std::uint32_t ip = static_cast<std::uint32_t>(data[value + 4u]) << 24 | data[value + 5u] << 16 |
                               data[value + 6u] << 8 | data[value + 7u];
            if (type == 0x0020u) {
                port ^= static_cast<std::uint16_t>(kStunCookie >> 16);
                ip ^= kStunCookie;
                return Endpoint{htonl(ip), htons(port)};
            }
            plain = Endpoint{htonl(ip), htons(port)};
        }
        at = value + ((length + 3u) & ~3u);
    }
    return plain;
}

}  // namespace spongebob
