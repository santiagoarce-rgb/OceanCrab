#pragma once
// The PSP's ad hoc wireless (sceNet, sceNetAdhoc, sceNetAdhocctl), for the
// mini games' "Host a Game" / "Join a Game". Each game talks to one other game
// over UDP, as two PSPs would over the air: the game's own network code runs
// unchanged, on both sides.
//
//   PSPRECOMP_ADHOC = host[:port] | join:<address>[:port]   (default port 27313)
//   [Adhoc] Mode / Peer in the .ini (F1 > Co-op > Mini games)
//
// Two games on one computer (local two-player mini games) talk over 127.0.0.1;
// two computers over the internet through a room code (spongebob_rooms.hpp).
// Also the system's message box (sceUtilityMsgDialog), which the network menus
// use for their errors and questions.

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <string>

namespace spongebob {

void adhoc_install(psprecomp::Runtime &rt);
// Each frame (the VBlank wait): packets in, the game's network handlers called.
void adhoc_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx);

struct AdhocStatus {
    bool enabled{};
    bool hosting{};
    bool peer_seen{};      // a packet from the other game arrived
    std::string group;     // the game's network name, once it made or joined one
    std::uint64_t sent{}, received{};
    std::string message;   // the last message box the game showed
};
[[nodiscard]] AdhocStatus adhoc_status();

}  // namespace spongebob
