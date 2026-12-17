// The cheats of F1 > Cheats (spongebob_cheats.hpp), applied once per game frame,
// and the per-frame work of the modules that read the same game state:
// difficulty, the speedrun timer, achievements and gamepad rumble.
//
// Online, both computers run this at the same tick with both players' cheats
// (they travel with each player's controls), so anything that writes the
// game's memory here must depend only on those inputs: see the co-op notes in
// CLAUDE.md before adding to it.

#include "spongebob_cheats.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_achievements.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_difficulty.hpp"
#include "spongebob_gamepad.hpp"
#include "spongebob_level.hpp"
#include "spongebob_photo.hpp"
#include "spongebob_profile_internal.hpp"
#include "spongebob_puppet.hpp"
#include "spongebob_shared_world.hpp"
#include "spongebob_speedrun.hpp"
#include "spongebob_symbols.hpp"
#include "spongebob_world.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <utility>
#include <vector>

namespace spongebob {

void cheats_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx) {
    namespace g = spongebob::game;
    CheatState &c = cheats();
    auto &mem = rt.memory();
    const std::uint32_t player = g::find_player(mem);
    const bool online = coop_online();
    // PSPRECOMP_TURBO=<first>-<last>: hold Tab (turbo) over those frames (headless tests).
    static const auto turbo_frames = []() -> std::pair<std::uint64_t, std::uint64_t> {
        const char *text = std::getenv("PSPRECOMP_TURBO");
        if (text == nullptr) return {1u, 0u};
        const char *dash = std::strchr(text, '-');
        return {std::strtoull(text, nullptr, 10), dash != nullptr ? std::strtoull(dash + 1, nullptr, 10) : ~0ull};
    }();
    if (turbo_frames.first <= turbo_frames.second) {
        const std::uint64_t frame = profile_frame_count();
        c.turbo_held = frame >= turbo_frames.first && frame <= turbo_frames.second;
    }
    // PSPRECOMP_CHEAT_EVENT=<frame>:<what>[,...]: press a cheat at that frame
    // (headless runs, online too). what = save, load, p2top1, p1top2, camera,
    // lives=<n>, score=<n>, health, moon (the last two turn on), checkpoint,
    // level=<index in level_list()>.
    static const std::vector<std::pair<std::uint64_t, std::string>> scripted_events = [] {
        std::vector<std::pair<std::uint64_t, std::string>> out;
        const char *text = std::getenv("PSPRECOMP_CHEAT_EVENT");
        std::string all = text != nullptr ? text : "";
        for (std::size_t at = 0u; at < all.size();) {
            const std::size_t end = std::min(all.find(',', at), all.size());
            const std::string item = all.substr(at, end - at);
            if (const std::size_t colon = item.find(':'); colon != std::string::npos)
                out.emplace_back(std::strtoull(item.c_str(), nullptr, 0), item.substr(colon + 1u));
            at = end + 1u;
        }
        return out;
    }();
    for (const auto &[frame, what] : scripted_events) {
        if (frame != profile_frame_count()) continue;
        if (what == "save") c.save_position_request = true;
        else if (what == "load") c.load_position_request = true;
        else if (what == "p2top1") c.player2_to_player1_request = true;
        else if (what == "p1top2") c.player1_to_player2_request = true;
        else if (what == "camera") c.reset_camera_request = true;
        else if (what == "checkpoint") c.reset_checkpoint_request = true;
        else if (what.rfind("level=", 0u) == 0u) c.load_level_request = std::atoll(what.c_str() + 6u);
        else if (what == "health") c.infinite_health = true;
        else if (what == "moon") c.moon_jump_enabled = true;
        else if (what.rfind("lives=", 0u) == 0u) c.set_lives_request = std::atoll(what.c_str() + 6u);
        else if (what.rfind("score=", 0u) == 0u) c.set_score_request = std::atoll(what.c_str() + 6u);
    }
    // PSPRECOMP_MOON_JUMP=1: on from the start (headless runs).
    static const bool moon_jump_forced = std::getenv("PSPRECOMP_MOON_JUMP") != nullptr;
    if (moon_jump_forced) c.moon_jump_enabled = true;
    const auto f32 = [](std::uint32_t bits) { float f; std::memcpy(&f, &bits, 4u); return f; };
    const auto bits32 = [](float f) { std::uint32_t b; std::memcpy(&b, &f, 4u); return b; };
    if (player != 0u && !online) {
        // PSPRECOMP_CHEAT_TEST=1: scripted check for headless runs (save at frame 2500,
        // load at 2800, moon jump during 2900-2950; with a player 2, player 2 to player 1
        // at frame 1960 and player 1 to player 2 at 1990).
        static const bool scripted = std::getenv("PSPRECOMP_CHEAT_TEST") != nullptr;
        if (scripted) {
            if (profile_frame_count() == 1960u) c.player2_to_player1_request = true;
            if (profile_frame_count() == 1990u) c.player1_to_player2_request = true;
            if (const std::uint32_t player2 = puppet_status().entity; player2 != 0u && profile_frame_count() >= 1950u &&
                                                                        profile_frame_count() <= 2000u && profile_frame_count() % 10u == 5u)
                std::cerr << "[cheat-test] frame " << profile_frame_count() << " p1=("
                          << f32(mem.load32(player + g::player::kPosition)) << ", "
                          << f32(mem.load32(player + g::player::kPosition + 8u)) << ") p2=("
                          << f32(mem.load32(player2 + g::player::kPosition)) << ", "
                          << f32(mem.load32(player2 + g::player::kPosition + 8u)) << ")\n";
            if (profile_frame_count() == 2500u) c.save_position_request = true;
            if (profile_frame_count() == 2800u) c.load_position_request = true;
            c.moon_jump_enabled = profile_frame_count() >= 2900u && profile_frame_count() <= 2950u;
            // From frame 5100 (after PSPRECOMP_INPUT_REPLAY=hasta_nivel9.bin reaches level 9):
            // movement x2, one-hit kills, lives 42 / score 1234, and a status line every 300 frames.
            if (profile_frame_count() == 5100u) {
                const char *speed = std::getenv("PSPRECOMP_CHEAT_TEST_SPEED");
                c.move_speed_percent = speed != nullptr ? static_cast<std::uint32_t>(std::atoi(speed)) : 200u;
                c.one_hit_kills = true;
                c.set_lives_request = 42;
                c.set_score_request = 1234;
            }
            if (profile_frame_count() >= 5100u && profile_frame_count() % 300u == 0u) {
                const std::uint32_t progress = mem.load32(g::kPlayerProgressPtr);
                std::cerr << "[cheat-test] frame " << profile_frame_count() << " pos=("
                          << f32(mem.load32(player + g::player::kPosition)) << ", "
                          << f32(mem.load32(player + g::player::kPosition + 8u)) << ")"
                          << " lives=" << (progress ? mem.load32(progress + g::kProgressLives) : 0u)
                          << " score=" << (progress ? mem.load32(progress + g::kProgressScore) : 0u) << " enemies:";
                for (const EnemyRef &e : world_enemies())
                    std::cerr << " " << class_for_vtable(e.control_vtable) << "(hp="
                              << mem.load32(e.control + g::enemy::control::kHealth) << ")";
                std::cerr << "\n";
            }
        }
    }
    // Who sends what. Online each player's cheats come with their controls and
    // touch their own SpongeBob; on one computer the menu's are both players'.
    PlayerCheats sent[2];
    if (online) coop_cheats(sent[0], sent[1]);
    else sent[0] = sent[1] = take_local_cheats();
    if (!online) sent[1].event = CheatEvent::None;  // one request, applied once
    // Photo mode: either player's freeze stops the world, on both computers at once.
    const bool freeze = ((sent[0].flags | sent[1].flags) & kCheatFreeze) != 0u;
    static bool frozen = false;
    if (freeze || frozen) photo_set_world_frozen(rt, freeze, profile_find_application(mem));
    frozen = freeze;
    if (player == 0u) return;  // no level: requests are dropped (the same on both computers)

    const std::uint32_t player2 = puppet_status().entity;
    const bool has_player2 = player2 != 0u && mem.load32(player2) == g::kSpongeBobEntVtable;
    const std::array<std::uint32_t, 2> entity = {player, has_player2 ? player2 : 0u};
    const std::uint32_t progress = mem.load32(g::kPlayerProgressPtr);
    // Writes a position to every copy the engine keeps (entity matrices, position
    // copies, physics body), so physics does not snap it back. Keeps the velocity.
    const auto move_to = [&](std::uint32_t who, const std::array<std::uint32_t, 3> &xyz) {
        for (std::uint32_t i = 0u; i < 3u; ++i) {
            mem.store32(who + g::player::kWorldMatrix + (12u + i) * 4u, xyz[i]);
            mem.store32(who + g::player::kRenderMatrix + (12u + i) * 4u, xyz[i]);
            mem.store32(who + g::player::kPositionCopy + i * 4u, xyz[i]);
            mem.store32(who + g::player::kPreviousPosition + i * 4u, xyz[i]);
        }
        if (const std::uint32_t body = mem.load32(who + g::player::kRigidBody);
            body != 0u && mem.raw_pointer(body, 0x200u) != nullptr)
            for (const std::uint32_t copy : g::rigid_body::kPositionCopies)
                for (std::uint32_t i = 0u; i < 3u; ++i) mem.store32(body + copy + i * 4u, xyz[i]);
    };
    const auto stop = [&](std::uint32_t who) {
        for (std::uint32_t i = 0u; i < 3u; ++i) mem.store32(who + g::player::kVelocity + i * 4u, 0u);
    };
    const auto next_to = [&](std::uint32_t who) {
        return std::array<std::uint32_t, 3>{bits32(f32(mem.load32(who + g::player::kPosition)) + 1.0f),
                                            bits32(f32(mem.load32(who + g::player::kPosition + 4u)) + 0.2f),
                                            mem.load32(who + g::player::kPosition + 8u)};
    };

    // Each player's own SpongeBob: health, moon jump, speed, saved position.
    struct Saved {
        std::array<std::uint32_t, 16> matrix{};
        std::uint32_t yaw{};
        bool valid{};
    };
    static std::array<Saved, 2> saved{};
    static std::array<std::uint32_t, 2> last_entity{};
    static std::array<float, 2> last_x{}, last_z{};
    for (std::uint32_t who = 0u; who < 2u; ++who) {
        const std::uint32_t e = entity[who];
        if (e == 0u) {
            last_entity[who] = 0u;
            continue;
        }
        const PlayerCheats &mine = sent[who];
        const std::uint32_t controller = e + g::player::kController;
        if (mine.flags & kCheatInfiniteHealth) mem.store32(controller + g::controller::kHealth, 4u);
        // Moon jump: infinite jumps, as in Ship of Harkinian or Banjo's Lighthouse.
        // The controller allows one double jump per jump and marks it used in its
        // flags; clearing that mark every frame lets jump work again in mid-air,
        // with the game's own jump (animation, sound, height).
        if (mine.flags & kCheatMoonJump) {
            const std::uint32_t flags = controller + g::controller::kFlags;
            mem.store32(flags, mem.load32(flags) & ~g::controller::kFlagDoubleJumpUsed);
        }
        // Movement speed: the run speed comes from a constant shared with other code
        // (controller kMaxSpeed is rewritten every frame), so instead add (k - 1) x the
        // horizontal distance the game itself moved the player since the last tick.
        // Self-consistent at any frame rate; large jumps (teleports, level loads) are skipped.
        const float x = f32(mem.load32(e + g::player::kPosition));
        const float z = f32(mem.load32(e + g::player::kPosition + 8u));
        const float k = static_cast<float>(mine.speed_percent) / 100.0f;
        float new_x = x, new_z = z;
        if (last_entity[who] == e && k != 1.0f) {
            const float dx = x - last_x[who], dz = z - last_z[who];
            if (dx * dx + dz * dz < 1.0f) {
                new_x = x + dx * (k - 1.0f);
                new_z = z + dz * (k - 1.0f);
                move_to(e, {bits32(new_x), mem.load32(e + g::player::kPosition + 4u), bits32(new_z)});
            }
        }
        last_entity[who] = e;
        last_x[who] = new_x;
        last_z[who] = new_z;
        // Save / load position (and facing).
        Saved &slot = saved[who];
        if (mine.event == CheatEvent::SavePosition) {
            for (std::uint32_t i = 0u; i < 16u; ++i) slot.matrix[i] = mem.load32(e + g::player::kWorldMatrix + i * 4u);
            slot.yaw = mem.load32(e + g::player::kYaw);
            slot.valid = true;
            if (!online || who == (coop_status().role == CoopRole::Host ? 0u : 1u)) c.position_saved = true;  // ours
            std::cerr << "[cheats] player " << who + 1u << ": position saved\n";
        } else if (mine.event == CheatEvent::LoadPosition && slot.valid) {
            for (std::uint32_t i = 0u; i < 12u; ++i) {
                mem.store32(e + g::player::kWorldMatrix + i * 4u, slot.matrix[i]);
                mem.store32(e + g::player::kRenderMatrix + i * 4u, slot.matrix[i]);
            }
            move_to(e, {slot.matrix[12], slot.matrix[13], slot.matrix[14]});
            stop(e);
            mem.store32(e + g::player::kYaw, slot.yaw);
            mem.store32(controller + g::controller::kYaw, slot.yaw);
            mem.store32(controller + g::controller::kWantedYaw, slot.yaw);
            last_entity[who] = 0u;
            std::cerr << "[cheats] player " << who + 1u << ": position loaded\n";
        }
    }

    difficulty_tick(mem, entity, progress, online);
    speedrun_tick(mem);
    achievements_tick(mem, entity, progress);
    gamepad_tick(mem, entity);

    // The whole game: lives, enemies, the camera, one player to the other.
    const bool infinite_lives = ((sent[0].flags | sent[1].flags) & kCheatInfiniteLives) != 0u;
    if (infinite_lives && progress != 0u && mem.load32(progress + g::kProgressLives) < 9u)
        mem.store32(progress + g::kProgressLives, 9u);
    // One-hit kills: real enemies (not the hub's townsfolk) stay at 1 health,
    // so the next hit (2 -> 1 normally) defeats them.
    if (((sent[0].flags | sent[1].flags) & kCheatOneHitKills) != 0u) {
        for (const EnemyRef &enemy : world_enemies()) {
            if (enemy.npc) continue;
            const std::uint32_t health = mem.load32(enemy.control + g::enemy::control::kHealth);
            if (health > 1u && health < 100u) mem.store32(enemy.control + g::enemy::control::kHealth, 1u);
        }
    }
    for (const PlayerCheats &mine : sent) {
        switch (mine.event) {
        case CheatEvent::SetLives:  // clamped like SetLives / SetScore in the game
            if (progress != 0u) mem.store32(progress + g::kProgressLives, std::min(mine.value, 99u));
            break;
        case CheatEvent::SetScore:
            if (progress != 0u) mem.store32(progress + g::kProgressScore, std::min(mine.value, 999999u));
            break;
        case CheatEvent::Player2ToPlayer1:  // F8
            if (has_player2) {
                const std::array<std::uint32_t, 3> at = next_to(player);
                const float xyz[3] = {f32(at[0]), f32(at[1]), f32(at[2])};
                set_entity_position(mem, player2, xyz);
                last_entity[1] = 0u;
                std::cerr << "[cheats] player 2 to player 1\n";
            }
            break;
        case CheatEvent::Player1ToPlayer2:  // F9
            if (has_player2) {
                move_to(player, next_to(player2));
                stop(player);
                last_entity[0] = 0u;
                std::cerr << "[cheats] player 1 to player 2\n";
            }
            break;
        case CheatEvent::ResetCamera:  // F10
            shared_world_reset_camera();
            break;
        case CheatEvent::ResetCheckpoint:  // F3
            level_reset_checkpoint(mem);
            break;
        case CheatEvent::LoadLevel:  // F1 > Game > Level select (the mini games: not in co-op)
            if (const auto levels = level_list(); mine.value < levels.size() && levels[mine.value].number == kMiniGames &&
                                                  coop_status().phase == CoopPhase::Playing)
                std::cerr << "[level] the mini games are not available in co-op\n";
            else
                level_load(rt, ctx, mine.value);
            break;
        default:
            break;
        }
    }
    // Developer > Player / Entities: teleport player 1 (this computer only).
    if (c.teleport_request.exchange(false) && !online) {
        move_to(player, {c.teleport_x.load(), c.teleport_y.load(), c.teleport_z.load()});
        stop(player);
        last_entity[0] = 0u;
    }
}

}  // namespace spongebob
