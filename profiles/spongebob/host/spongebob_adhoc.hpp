#pragma once
// The PSP's ad hoc wireless (sceNet, sceNetAdhoc, sceNetAdhocctl), for the
// mini games' "Host a Game" / "Join a Game". Each game talks to one other game
// over UDP, as two PSPs would over the air: the game's own network code runs
// unchanged, on both sides.
//
//   PSPRECOMP_ADHOC = host[:port] | host-online | join:<address[:port] | room code>   (default port 27313)
//   [Adhoc] Mode / Peer in the .ini (F1 > Co-op > Mini games)
//
// Two games on one computer (local two-player mini games) talk over 127.0.0.1;
// two computers over the internet through a room code (spongebob_rooms.hpp).
// Also the system's message box (sceUtilityMsgDialog), which the network menus
// use for their errors and questions.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace spongebob {

void adhoc_install(psprecomp::Runtime &rt);
// Each frame (the VBlank wait): packets in, the game's network handlers called.
void adhoc_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx);

enum class AdhocMode { Off, Host, Join };

struct AdhocStatus {
    AdhocMode mode{AdhocMode::Off};
    bool online{};          // host: through a room code
    std::string target;     // join: an address or a room code
    bool enabled{};         // the network port is open
    std::string code;       // host online: the room code to give out
    bool waiting_for_code{};
    bool host_found{};      // join: the host answered
    std::string error;
    std::vector<std::string> players;  // the other games in reach (their nicknames)
    std::string group;      // the game's network, once it made or joined one
    std::uint64_t sent{}, received{};
    std::string message;    // the last message box the game showed
    std::uint16_t port{};
};
[[nodiscard]] AdhocStatus adhoc_status();

// Host (online: with a room code; else on `port`, for the same network or this
// computer) or join (`target` = address[:port] or a room code). Off closes it.
void adhoc_set(AdhocMode mode, const std::string &target, bool online, std::uint16_t port = 0u);

constexpr std::uint16_t kAdhocDefaultPort = 27313u;

// Local mini games: two copies of the game on this computer, a window and a
// controller each. This copy hosts; it starts the other (player 2), which
// joins it over 127.0.0.1 with the second controller, silent, on a copy of the
// memory stick. Returns "" or why it could not.
[[nodiscard]] std::string adhoc_start_local();
void adhoc_stop_local();
// 0: not a local pair; 1: the first window (player 1); 2: the second (PSPRECOMP_SEAT=2).
[[nodiscard]] int adhoc_seat();
// main(): to start the second copy the same way; at exit: close it too.
void adhoc_set_command_line(int argc, char **argv);
void adhoc_shutdown();

}  // namespace spongebob
