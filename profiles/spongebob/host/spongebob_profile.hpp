#pragma once
// The SpongeBob profile: everything the recompiled game needs from its host.
// install_spongebob_profile() registers the HLE functions (the PSP's system
// calls), the hooks into the game's own functions and every feature module;
// spongebob_profile_tick() runs once per game frame (cheats, co-op, difficulty,
// achievements...). See docs/CODE_GUIDE.md.

namespace psprecomp { class Runtime; }

namespace spongebob {
    void install_spongebob_profile(psprecomp::Runtime &rt);
    void spongebob_profile_tick(psprecomp::Runtime &rt);
}
