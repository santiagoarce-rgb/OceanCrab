#pragma once
// Room codes for online co-op (server/rooms): what lets two players connect
// without typing addresses or opening ports.
//
//  1. Each game asks a public STUN server, from its own game socket, which
//     address the internet sees it at (stun_*).
//  2. The host gives that address (and its LAN ones) to the room server and
//     gets a six-letter code; the guest gives the code and gets the host's
//     addresses (room_request).
//  3. Both games send packets to the other's addresses at once, which opens
//     each router for the other (spongebob_coop.cpp). No game traffic goes
//     through the room server. Some networks (mobile data, some schools and
//     offices) never let this through: those players join by address over a
//     VPN such as Tailscale.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace spongebob {

// http://host[:port] of the room server; empty = there is none.
// [Coop] RoomServer, else PSPRECOMP_COOP_ROOMS, else the one built in.
[[nodiscard]] std::string room_server();

// Six letters, from the set the server hands out.
[[nodiscard]] bool looks_like_room_code(const std::string &text);

struct RoomReply {
    int status{};  // HTTP status; 0 = the server could not be reached
    std::vector<std::pair<std::string, std::string>> lines;  // "<key> <rest of line>"
    [[nodiscard]] std::string get(const std::string &key) const;
    [[nodiscard]] std::string error() const;  // a message for the player, "" if it worked
};
// GET <room server><path>, blocking (a few seconds at most): call it off the
// window's thread.
[[nodiscard]] RoomReply room_request(const std::string &path);
[[nodiscard]] std::string url_encode(const std::string &text);

// IPv4 "a.b.c.d:port" <-> socket addresses, in network byte order.
struct Endpoint {
    std::uint32_t address{};  // network order
    std::uint16_t port{};     // network order
    bool operator==(const Endpoint &) const = default;
};
[[nodiscard]] std::optional<Endpoint> parse_endpoint(const std::string &text);
[[nodiscard]] std::string endpoint_text(const Endpoint &endpoint);
[[nodiscard]] std::vector<Endpoint> parse_endpoints(const std::string &comma_separated);

// This computer's address on its network (no packet is sent to find it).
[[nodiscard]] std::optional<std::uint32_t> local_address();

// The public STUN servers, resolved (blocking: off the window's thread).
[[nodiscard]] std::vector<Endpoint> stun_servers();
// A Binding Request; `id` names it, to match the answer.
using StunId = std::array<std::uint8_t, 12>;
[[nodiscard]] std::array<std::uint8_t, 20> stun_request(const StunId &id);
// The address in a Binding Response to `id`; nullopt if it is not one.
[[nodiscard]] std::optional<Endpoint> stun_answer(const std::uint8_t *data, std::size_t size, const StunId &id);

}  // namespace spongebob
