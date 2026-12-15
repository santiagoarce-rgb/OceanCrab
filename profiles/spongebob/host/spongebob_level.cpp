#include "spongebob_level.hpp"

#include "game/spongebob_player.hpp"
#include "spongebob_cut_levels.hpp"
#include "spongebob_guest_call.hpp"

#include <array>
#include <cstring>
#include <iostream>

namespace spongebob {
namespace {

constexpr std::array kLevels{
    LevelInfo{"hub", "Home Sweet Home!", 0},
    LevelInfo{"sl01", "Fun times jellyfishing with Patrick", 1},
    LevelInfo{"sl02", "Meeting Sandy Cheeks!", 2},
    LevelInfo{"sl03", "Bikini Bottom", 3},
    LevelInfo{"sbb1", "Pretending to be tuff with Patrick", 4},
    LevelInfo{"sl04", "Becoming a FRY COOK!!!", 5},
    LevelInfo{"sl05", "Santa! Santa!! SANTA!!!", 6},
    LevelInfo{"sl06", "Meeting Mermaidman and Barnacleboy!", 7},
    LevelInfo{"sbb2", "Squidward's first yummy Krabby Patty", 8},
    LevelInfo{"sl07", "24 hours of Fun at the Krusty Krab with Squidward", 9},
    LevelInfo{"sl08", "Kara-TAY with Sandy!", 10},
    LevelInfo{"sl09", "Krusty Krab", 11},
    LevelInfo{"sbb3", "Hey that's not your formula, Plankton!", 12},
    // Unused levels on the disc (NOTES.md, 2026-12-15): no level_<code>.lua
    // loads them and the EBOOT never names them. level1/2/3 are other builds of
    // st01/dkf1/dbb1 (same scene, a few entities more or fewer).
    LevelInfo{"st01", "st01: grass and bubbles (test level)", kUnusedLevel},
    LevelInfo{"dkf1", "dkf1: kelp forest", kUnusedLevel},
    LevelInfo{"dbb1", "dbb1: city streets", kUnusedLevel},
    LevelInfo{"level1", "level1: other build of st01", kUnusedLevel},
    LevelInfo{"level2", "level2: other build of dkf1", kUnusedLevel},
    LevelInfo{"level3", "level3: other build of dbb1", kUnusedLevel},
    // Rock Bottom (level 9) with sl07bms.pkg, an older build of its scenery that
    // nothing loads: the game asks for "<level>_bms.pkg" (NOTES.md, 2026-12-15 (4)).
    LevelInfo{"sl07", "Rock Bottom, beta scenery (sl07bms)", kBetaScenery},
    // The main menu's Mini Games (Check Please!, Collide & Conch-er, Incoming!!).
    LevelInfo{"minigames", "Mini games menu", kMiniGames},
};

constexpr std::uint32_t kModeManagerPtr = 0x08A825D4u;
constexpr std::uint32_t kManagerFirstMode = 0x10u;
constexpr std::uint32_t kModeNext = 0x08u;
constexpr std::uint32_t kModeId = 0x14u;
constexpr std::uint32_t kMainGameId = 7u;
constexpr std::uint32_t kMiniGamesId = 5u;    // Mini::CModeOptions (the mode factory, 0x08888260)
constexpr std::uint32_t kMainGameVtable = 0x08A77BC0u;
constexpr std::uint32_t kLeaveSlot = 4u;              // vfunc_04: fade out, leave
constexpr std::uint32_t kMainGameDeath = 0x344u;      // 0 playing, 1 dying, 2 reloading the checkpoint
constexpr std::uint32_t kMainGameNextMode = 0x358u;    // the mode after this one leaves (7 while playing)
constexpr std::uint32_t kLayerStatus = 0x10u;          // CLayerBase: 128 = leaving (vfunc_04)
constexpr std::uint32_t kLayerLeaving = 128u;
constexpr std::uint32_t kSessionSpawn = 0x06Cu;       // Game.SetNextLevelSpawn
constexpr const char *kStartSpawn = "sb_spawn01";
constexpr std::uint32_t kSessionBusy = 0x110u;        // byte: the death handling waits while set

bool readable(psprecomp::GuestMemory &mem, std::uint32_t address, std::uint32_t size) {
    return address != 0u && mem.raw_pointer(address, size) != nullptr;
}

}  // namespace

std::span<const LevelInfo> level_list() noexcept { return kLevels; }

const LevelInfo *level_info(const std::string &code) noexcept {
    for (const LevelInfo &level : kLevels)
        if (code == level.code) return &level;
    return nullptr;
}

std::uint32_t level_main_game(psprecomp::GuestMemory &mem) noexcept {
    const std::uint32_t manager = mem.load32(kModeManagerPtr);
    if (!readable(mem, manager, 0x30u)) return 0u;
    std::uint32_t mode = mem.load32(manager + kManagerFirstMode);
    for (int guard = 0; readable(mem, mode, 0x400u) && guard < 64; ++guard, mode = mem.load32(mode + kModeNext))
        if (mem.load32(mode + kModeId) == kMainGameId)
            return mem.load32(mode) == kMainGameVtable ? mode : 0u;
    return 0u;
}

bool level_can_change(psprecomp::GuestMemory &mem) noexcept {
    const std::uint32_t mode = level_main_game(mem);
    const std::uint32_t session = mem.load32(game::kGameSessionPtr);
    return mode != 0u && readable(mem, session, 0x200u) && game::find_player(mem) != 0u &&
           mem.load32(mode + kMainGameDeath) == 0u && mem.load32(mode + kLayerStatus) != kLayerLeaving;
}

bool level_reset_checkpoint(psprecomp::GuestMemory &mem) {
    if (!level_can_change(mem)) {
        std::cerr << "[level] checkpoint: not now (no level, dying or loading)\n";
        return false;
    }
    const std::uint32_t mode = level_main_game(mem);
    // Straight to the reload step: no death timer, no life taken.
    mem.store32(mode + kMainGameDeath, 2u);
    std::cerr << "[level] back to the last checkpoint"
              << (mem.load8(mem.load32(game::kGameSessionPtr) + kSessionBusy) != 0u ? " (after the cutscene)" : "")
              << "\n";
    return true;
}

bool level_load(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::size_t index) {
    auto &mem = rt.memory();
    if (index >= kLevels.size() || !level_can_change(mem)) {
        std::cerr << "[level] load: not now (no level, dying or loading)\n";
        return false;
    }
    const std::uint32_t mode = level_main_game(mem);
    const std::uint32_t session = mem.load32(game::kGameSessionPtr);
    const bool mini_games = kLevels[index].number == kMiniGames;
    // Every level starts at "sb_spawn01" (the session holds it in the hub and in
    // level 1 after New Game); an empty name finds no spawn point and crashes.
    char name[32]{}, spawn[32]{};
    std::strncpy(name, kLevels[index].code, sizeof(name) - 1u);
    std::strncpy(spawn, kStartSpawn, sizeof(spawn) - 1u);
    for (std::uint32_t i = 0u; !mini_games && i < sizeof(name); ++i) {
        mem.store8(session + game::kSessionLevelName + i, static_cast<std::uint8_t>(name[i]));
        mem.store8(session + kSessionSpawn + i, static_cast<std::uint8_t>(spawn[i]));
    }
    // Every load decides it: both computers do the same at the same tick online.
    set_beta_scenery(kLevels[index].number == kBetaScenery ? kLevels[index].code : "");
    const GuestCallResult leave = host_call_guest(rt, caller, mem.load32(mem.load32(mode) + kLeaveSlot * 4u), {mode});
    if (!leave.ok) std::cerr << "[level] load: the fade out did not run\n";
    mem.store32(mode + kMainGameNextMode, mini_games ? kMiniGamesId : kMainGameId);
    std::cerr << "[level] loading " << kLevels[index].code << " (" << kLevels[index].title << ")\n";
    return true;
}

}  // namespace spongebob
