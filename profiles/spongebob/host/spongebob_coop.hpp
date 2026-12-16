#pragma once
// Two-player co-op. Both players share one world: player 2 is a second
// CSpongeBobEnt (spongebob_puppet.hpp) and the engine is made to cope with it
// in spongebob_shared_world.hpp. Player 2's controls come from:
//  * Local: a second controller on this computer.
//  * Host / Join (online): lockstep. Both computers run the same game from
//    boot and only exchange controls; the game is deterministic, so enemies,
//    pickups and progress match without being sent. Each VBlank wait is a
//    tick; what a player presses on tick t is used on tick t + delay, and no
//    computer runs a tick before it has both players' controls for it.
//
// Started from F1 > Co-op, which restarts the game (a session has to begin at
// boot), or with PSPRECOMP_COOP=host[:port] | join:<address or room code>[:port] | local[@<frame>].
// A host also gets a room code when there is a room server (spongebob_rooms.hpp).
//
// The guest plays with a copy of the host's save and never touches its own.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>

#include "display_window.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_puppet.hpp"

namespace spongebob {

enum class CoopRole : std::uint8_t { Off, Host, Join, Local };
enum class CoopPhase : std::uint8_t { Off, Connecting, Playing, Ended };

inline constexpr std::uint16_t kCoopDefaultPort = 27450u;

struct CoopStatus {
    CoopRole role{CoopRole::Off};
    CoopPhase phase{CoopPhase::Off};
    std::string error;         // why the session could not start, or ended
    std::string peer_address;  // "ip:port"
    std::string peer_name;
    std::string room_code;     // the host's, to give out ("" = none yet)
    std::string room_note;     // why the host has no room code
    double ping_ms{};
    std::uint32_t delay{};     // input delay, in ticks
    bool stalled{};            // waiting for the other computer right now
    bool desynced{};           // the two games no longer match
    std::uint64_t ticks{};
    std::uint64_t packets_sent{}, packets_received{};
};
[[nodiscard]] const CoopStatus &coop_status();
[[nodiscard]] const char *coop_role_name(CoopRole role) noexcept;

// Reads PSPRECOMP_COOP, else [Coop] Local. Before the game boots.
void coop_start_from_environment();
// Online: waits (pumping the window) for the other player. Before the game boots.
void coop_connect();

void coop_start_local();
void coop_stop();
void coop_shutdown();  // at exit

// Online sessions begin at boot: ask for the program to be started again
// (main.cpp does it once the game has stopped).
void coop_request_session(CoopRole role, const std::string &address, std::uint16_t port);
[[nodiscard]] bool coop_restart_requested() noexcept;

// Once per VBlank wait, on the game thread.
void coop_tick(psprecomp::Runtime &rt, std::uint64_t frame);

// Online from boot on, also after it ended: nothing on this computer alone
// (cheats, pause, settings) may change the game.
[[nodiscard]] bool coop_online() noexcept;
// The controls player 1 uses on this tick. Only when coop_online().
[[nodiscard]] HostInputState coop_player1_input();
// Each player's cheats on this tick (they travel with the controls). Only when coop_online().
void coop_cheats(PlayerCheats &player1, PlayerCheats &player2);
[[nodiscard]] PuppetTarget coop_puppet_target();
[[nodiscard]] bool coop_wants_player2(std::uint64_t frame);
// A camera per player ([Coop] Camera, PSPRECOMP_COOP_CAMERA=split|shared):
// locally each on half the screen; online the host decides for both.
[[nodiscard]] bool coop_split_screen();
// Online with a camera per player: the view this computer shows on the whole
// screen (1 = player 1's, the host; 2 = player 2's, the guest). 0 otherwise.
[[nodiscard]] std::uint32_t coop_own_view();

// The host's settings that change the simulation; only when coop_online().
[[nodiscard]] std::uint32_t coop_frame_rate() noexcept;
[[nodiscard]] std::uint32_t coop_draw_distance() noexcept;
[[nodiscard]] std::uint32_t coop_object_distance() noexcept;

// Something to tell the player over the game ("" = nothing).
[[nodiscard]] std::string coop_message();

}  // namespace spongebob
