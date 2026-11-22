#pragma once
// Online co-op, phase 4 (first milestone): two game instances exchange their
// player state over UDP, peer to peer, and each shows the other player as a
// "puppet" entity that copies the remote transform every frame.
//
// Roles: host (binds a port and waits), join (sends to host:port), loopback
// (talks to itself through a local socket with a delay and an offset, to test
// the whole path with one instance). Started from F1 > Co-op or with
// PSPRECOMP_COOP=host[:port] | join:<address>[:port] | loopback.
//
// Puppet (for now): the nearest hub-style townsfolk (CStdEnemyEnt driven by
// CDummyControl) is taken over and moved to the remote transform. It does not
// look like SpongeBob yet; a real second CSpongeBobEnt (or a cloned GE draw)
// is the next step. Touching it may open the townsfolk dialogue.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>

namespace spongebob {

enum class CoopRole : std::uint8_t { Off, Host, Join, Loopback };

inline constexpr std::uint16_t kCoopDefaultPort = 27450u;

struct CoopStatus {
    CoopRole role{CoopRole::Off};
    bool socket_open{};
    bool peer_connected{};       // packets received in the last 3 s
    std::string error;           // last socket error, if any
    std::string peer_address;    // "ip:port"
    std::string peer_name;
    double ping_ms{};            // round trip, from echoed timestamps
    std::uint64_t packets_sent{}, packets_received{}, packets_dropped{};
    bool remote_has_player{};    // the peer is in a level
    float remote_position[3]{};
    bool puppet_active{};        // an entity is showing the peer here
    std::uint32_t puppet_entity{};
};

// Start a session (closes any previous one). `address` is used by Join.
bool coop_start(CoopRole role, const std::string &address, std::uint16_t port, const std::string &name);
void coop_stop();

// Once per VBlank wait, on the game thread: send our state, receive the
// peer's, drive the puppet.
void coop_tick(psprecomp::Runtime &rt, std::uint64_t frame);

[[nodiscard]] const CoopStatus &coop_status();

// Reads PSPRECOMP_COOP (and the legacy PSPRECOMP_PUPPET_TEST = loopback).
void coop_start_from_environment();

[[nodiscard]] const char *coop_role_name(CoopRole role) noexcept;

}  // namespace spongebob
