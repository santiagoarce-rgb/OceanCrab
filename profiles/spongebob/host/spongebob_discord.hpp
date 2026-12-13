#pragma once

#include <cstdint>
#include <string>

// Discord Rich Presence: "Playing Ocean Crab — Meeting Sandy Cheeks! · Online co-op (2 of 2)".
//
// Talks to the Discord app on this computer over its local IPC (a Unix socket, or a named pipe on
// Windows): no SDK, nothing leaves the computer from here. A thread of its own does the talking, so
// the game never waits on Discord. It only reads the game (the level the session is on) and never
// writes to it, so online co-op's lockstep is untouched.
//
// [Discord] RichPresence = true|false (F1 › Ocean Crab), PSPRECOMP_DISCORD=0|1 (off by default in
// headless runs: PSPRECOMP_INPUT_*, SIMULATE_BUTTON), PSPRECOMP_DISCORD_IPC=<socket path> (tests),
// PSPRECOMP_DISCORD_LOG (print what is sent). CMake OCEANCRAB_DISCORD_APP_ID (off: none).

namespace psprecomp { class Runtime; }

namespace spongebob {

// Once per VBlank wait, on the game's thread.
void discord_tick(psprecomp::Runtime &rt, std::uint64_t frame);
// Turn it on or off (F1); off clears what Discord shows.
void discord_set_enabled(bool enabled);
[[nodiscard]] bool discord_enabled() noexcept;
// "Connected", "Discord is not running", ... for F1.
[[nodiscard]] std::string discord_status();
void discord_shutdown();

}  // namespace spongebob
