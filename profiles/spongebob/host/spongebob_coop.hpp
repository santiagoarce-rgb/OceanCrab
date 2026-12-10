#pragma once
// Online co-op, phase 4 (first milestone): two game instances exchange their
// player state over UDP, peer to peer, and each shows the other player as a
// "puppet" entity that copies the remote transform every frame.
//
// Roles: host (binds a port and waits), join (sends to host:port), loopback
// (talks to itself through a local socket with a delay and an offset, to test
// the whole path with one instance). Started from F1 > Co-op or with
// PSPRECOMP_COOP=host[:port] | join:<address>[:port] | loopback | local.
//
// Puppet: a second CSpongeBobEnt spawned at each level load while a session
// is on (spongebob_puppet.hpp), walked towards the remote player's position
// with the remote buttons.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>

#include "spongebob_puppet.hpp"

namespace spongebob {

// Local: two players on this computer; no network.
enum class CoopRole : std::uint8_t { Off, Host, Join, Loopback, Local };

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
    std::string local_level, remote_level;  // CPathMgr names ("sl07")
    bool same_level{};           // the puppet only follows within one level
};

// Start a session (closes any previous one). `address` is used by Join.
bool coop_start(CoopRole role, const std::string &address, std::uint16_t port, const std::string &name);
void coop_stop();

// Once per VBlank wait, on the game thread: send our state, receive the
// peer's, drive the puppet.
void coop_tick(psprecomp::Runtime &rt, std::uint64_t frame, std::uint32_t local_buttons);

[[nodiscard]] const CoopStatus &coop_status();

// What the puppet should follow this frame.
[[nodiscard]] PuppetTarget coop_puppet_target();

// Reads PSPRECOMP_COOP, else [Coop] Local (and the legacy PSPRECOMP_PUPPET_TEST = loopback).
void coop_start_from_environment();

[[nodiscard]] const char *coop_role_name(CoopRole role) noexcept;

}  // namespace spongebob
