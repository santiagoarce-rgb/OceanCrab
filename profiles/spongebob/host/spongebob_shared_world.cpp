#include "spongebob_shared_world.hpp"

#include "game/spongebob_camera.hpp"
#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "ge_renderer.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_camera_stick.hpp"
#include "spongebob_fly.hpp"
#include "spongebob_puppet.hpp"
#include "spongebob_world.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <utility>
#include <vector>

namespace spongebob {
namespace {

namespace g = game;

constexpr std::uint32_t kUpdateSlot = 7u;        // CWEntity: Update(f12 = dt)
// Characters are also physics actions (second base, at +0x454); its slot 3
// runs vfunc_39: read the pad / think, then move.
constexpr std::uint32_t kActionInEntity = 0x454u;
constexpr std::uint32_t kActionSlot = 3u;
constexpr std::uint32_t kPlayerActionVtable = 0x08A74A38u;  // CSpongeBobEnt
constexpr std::uint32_t kEnemyActionVtable = 0x08A74B34u;   // CStdEnemyEnt
constexpr std::uint32_t kCameraUpdateSlot = 2u;  // CCameraStory::vfunc_02(f12 = dt)
constexpr std::uint32_t kCameraCommit = 0x08808628u;  // its last step: view from the eye and target
constexpr std::uint32_t kCameraFollowed = 0x184u;  // CCameraStory: entity it follows (ref-counted)
// How far behind (3.0) and above (0.9) its target the camera sits: .rodata
// floats of the orbit and follow modes, scaled to zoom out.
constexpr std::array<std::uint32_t, 4> kCameraDistances = {0x08A5C17Cu, 0x08A5C188u, 0x08A5C204u, 0x08A5C208u};
// When the camera gets squeezed this close (the midpoint is inside a wall:
// the players stand on both sides of it), follow player 1 alone for a while.
constexpr float kSqueezedDistance = 1.0f;
constexpr float kStuckDistance = 0.3f;
constexpr float kSoloSeconds = 3.0f;
constexpr float kZoomPerUnit = 0.27f;  // extra distance (x normal) per unit between the players
constexpr std::uint32_t kEntityPosition = 0x54u;   // CWEntity: float x,y,z

// Updates that look the player up through the session (the readers of
// session+0x124 are listed in NOTES.md, co-op). Bosses are left out for now.
// Which player such an update gets.
enum class Pick : std::uint8_t {
    Nearest,    // whichever is nearer the entity
    TakeTurns,  // long hazards (a laser beam): with both near, one call each in turn
    Bouncy,     // triggers: player 2 only for those that launch (a jump height above 0);
                // the others (death planes, level scripts) are player 1's alone
};
struct Hook {
    std::uint32_t vtable, slot;
    std::uint32_t offset = 0u;  // of the object inside its entity
    Pick pick = Pick::Nearest;
    std::uint32_t jump_height = 0u;  // Bouncy: the float Trig.SetJumpHeight writes
};
// Triggers embed a CTriggerInterface (its ctor 0x088309D8 clears +0x6C, the jump
// height lua_Trig::SetJumpHeight 0x08893C4C stores): at +0x17C in a CTriggerEnt
// (ctor 0x08831214), at +0x164 in a CTriggerStatic.
constexpr std::uint32_t kTriggerJumpHeight = 0x6Cu;
// Gadgets: the slot that reads session+0x124 (the vtable slot nearest below
// the read) and their per-frame update (slot 7), which may call it directly:
// static entities such as platforms update through slot 7 (counted with a probe).
constexpr std::array kHooks = {
    Hook{g::kSpongeBobEntVtable, kUpdateSlot},
    Hook{kPlayerActionVtable, kActionSlot, kActionInEntity},
    Hook{g::enemy::kEntVtable, kUpdateSlot},
    Hook{kEnemyActionVtable, kActionSlot, kActionInEntity},
    Hook{0x08A75F18u /* CPickupEnt */, kUpdateSlot},
    Hook{0x08A75FA8u /* CPickupEntCallBack */, kUpdateSlot},
    Hook{0x08A759B8u /* CTikiEnt */, kUpdateSlot},
    Hook{0x08A75A60u /* CTikiScript */, kUpdateSlot},
    Hook{0x08A75B38u /* CTrapEnt */, kUpdateSlot},
    Hook{0x08A75C18u /* CRubberBand */, kUpdateSlot},
    Hook{0x08A75590u /* CWaterJet: geysers */, kUpdateSlot},
    Hook{0x08A754D8u /* CVentEnt */, kUpdateSlot},
    Hook{0x08A754D8u /* CVentEnt */, 24u},
    Hook{0x08A75358u /* CSpinWheel */, kUpdateSlot},
    Hook{0x08A75358u /* CSpinWheel */, 24u},
    Hook{0x08A75400u /* CSpinWheelBuff */, kUpdateSlot},
    Hook{0x08A75400u /* CSpinWheelBuff */, 24u},
    Hook{0x08A74B80u /* CPlatformEnt */, kUpdateSlot},
    Hook{0x08A74B80u /* CPlatformEnt */, 22u},
    Hook{0x08A74B80u /* CPlatformEnt */, 24u},
    Hook{0x08A76AE8u /* CPuckWedge */, kUpdateSlot},
    Hook{0x08A76AE8u /* CPuckWedge */, 22u},
    Hook{0x08A76AE8u /* CPuckWedge */, 24u},
    Hook{0x08A75188u /* CButtonBungie */, kUpdateSlot},
    Hook{0x08A75188u /* CButtonBungie */, 24u},
    Hook{0x08A75700u /* CBungieEnt */, kUpdateSlot},
    Hook{0x08A75700u /* CBungieEnt */, 8u},
    Hook{0x08A75798u /* CBombEnt */, kUpdateSlot},
    Hook{0x08A758F0u /* CFluidGiveEnt */, kUpdateSlot},
    Hook{0x08A75850u /* CLaserEnt */, kUpdateSlot, 0u, Pick::TakeTurns},
    Hook{0x08A75850u /* CLaserEnt */, 22u, 0u, Pick::TakeTurns},
    Hook{0x08A75638u /* CElecArcEnt: electric arcs */, kUpdateSlot, 0u, Pick::TakeTurns},
    Hook{0x08A75638u /* CElecArcEnt: electric arcs */, 5u, 0u, Pick::TakeTurns},
    Hook{0x08A74C80u /* CTriggerEnt */, kUpdateSlot, 0u, Pick::Bouncy, 0x17Cu + kTriggerJumpHeight},
    Hook{0x08A74D78u /* CTriggerStatic */, kUpdateSlot, 0u, Pick::Bouncy, 0x164u + kTriggerJumpHeight}};
// TakeTurns only while both players are this close to the entity.
std::map<std::uint32_t, std::uint8_t> g_trampolines;  // logged: 1 seen, 2 used by player 2
constexpr float kTakeTurnsRange = 30.0f;

// Host scratch memory (CLAUDE.md).
constexpr std::uint32_t kUpdateTrampolines = 0x08B6F200u;  // one per hook, 4 bytes apart
static_assert(kHooks.size() * 4u <= 0x100u, "the update trampolines run into the camera's");
constexpr std::uint32_t kCameraTrampoline = 0x08B6F300u;
constexpr std::uint32_t kReturnTrampoline = 0x08B6F310u;

// Split screen: CCameraStory (0x210 bytes, ctor 0x0880B848) takes turns. One
// update draws player 1's view, the next player 2's, each from its own saved
// state. These words are not view state and are never swapped: the vtables of
// its embedded nodes (+0x04 +0x3C +0x80 +0xB8 +0xFC +0x118), the scene camera
// it commits to (+0x17C), +0x180, the entity it follows (+0x184) and a
// reference-counted pointer (+0x1DC).
// +0xEC IS view state: the target node (+0x80) in mode 3 (its +0x28, i.e.
// +0xA8) follows the eye node through it (0x08807C4C stores camera+0x04 there,
// 0x08807CE4 reads it and clears both when the move ends). Kept out of the swap,
// one view ending the move left the other in mode 3 with a null pointer: crash
// at 0x08807DE8 reading 0x54 (sbb1, online co-op, 2026-12-14). It only ever
// points into this same camera, so swapping it is safe.
constexpr std::uint32_t kCameraSize = 0x210u;
// 0 while it follows the player; 4 during a conversation (its own scripted
// shots). Anything else: one whole view, the game's.
constexpr std::uint32_t kCameraMode = 0x188u;
constexpr std::array<std::uint32_t, 11> kCameraNotState = {0x000u, 0x004u, 0x03Cu, 0x080u, 0x0B8u, 0x0FCu,
                                                           0x118u, 0x17Cu, 0x180u, 0x184u, 0x1DCu};
struct Split {
    bool enabled{};
    std::uint32_t own_view{};  // online: the view this computer shows (coop_own_view)
    std::uint32_t camera{};  // the CCameraStory the saved views belong to
    std::array<std::array<std::uint32_t, kCameraSize / 4u>, 2> views{};
    bool player2_saved{};    // views[1] holds player 2's view
    std::uint32_t next{};    // view of the next update: 0 player 1, 1 player 2
    bool player2_loaded{};   // the camera holds player 2's view until the next tick
    std::uint32_t drawn{};   // view of the camera update since the last tick + 1 (0 = none)
    std::uint32_t drawing{}; // the same, for the frame the game draws after this tick
    std::uint32_t flipping{};  // the same, for the frame drawn after the last tick
    std::uint32_t shown{};   // the same, for the frame being presented
};
Split g_split;

std::array<std::uint32_t, kHooks.size()> g_original_update{};
std::map<std::uint32_t, std::uint32_t> g_turns;  // Pick::TakeTurns: whose turn, per entity
std::uint32_t g_original_camera = 0u;
std::uint32_t g_puppet = 0u;
float g_camera_offset[3] = {};  // smoothed, from player 1 towards the midpoint
float g_solo_left = 0.0f;       // seconds left following player 1 alone
SharedWorldStatus g_status;

// CInputMgr (*kInputMgrPtr): the pad as the game sees it, filled by events. One
// word per button: 0 up, 1 just released, 2 just pressed, 3 held. CSpongeBobInput
// copies it during the entity update.
constexpr std::uint32_t kInputMgrPtr = 0x08A825C8u;
constexpr std::uint32_t kInputButtons = 0x80u;
constexpr std::uint32_t kInputStick = 0x110u;  // float x, y (y: +1 = up)
// PSP masks of the words at kInputButtons, in order (from CInputMgr::vfunc_05).
constexpr std::array<std::uint32_t, 12> kButtons = {0x80u,   0x20u,   0x10u,   0x40u,  0x4000u, 0x2000u,
                                                    0x8000u, 0x1000u, 0x100u, 0x200u, 0x1u,    0x8u};
std::uint32_t g_previous_held = 0u;

// What to undo when a hooked update returns.
struct InputState {
    std::array<std::uint32_t, 12> buttons{};  // kButtons
    std::uint32_t stick[2]{};
};
struct Pending {
    std::uint32_t return_address{};
    std::uint32_t stack{};
    std::uint32_t player{};        // session player to put back, 0 = not swapped
    std::uint32_t shifted{};       // entity whose position to put back, 0 = none
    std::uint32_t position[3]{};
    std::array<std::uint32_t, 4> camera{};  // kCameraDistances to put back (with `shifted`)
    std::uint32_t input_mgr{};     // CInputMgr to put back, 0 = not swapped
    InputState input{};
    std::uint32_t followed_camera{};  // camera whose followed entity to put back, 0 = none
    std::uint32_t followed{};
    bool player1_view{};           // split screen: put player 1's view back into the camera
};
std::vector<Pending> g_pending;

float f32(const psprecomp::GuestMemory &mem, std::uint32_t address) {
    const std::uint32_t bits = mem.load32(address);
    float value;
    std::memcpy(&value, &bits, 4u);
    return value;
}

void store_f32(psprecomp::GuestMemory &mem, std::uint32_t address, float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4u);
    mem.store32(address, bits);
}

float distance2(const psprecomp::GuestMemory &mem, std::uint32_t a, std::uint32_t b) {
    float sum = 0.0f;
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const float d = f32(mem, a + kEntityPosition + i * 4u) - f32(mem, b + kEntityPosition + i * 4u);
        sum += d * d;
    }
    return sum;
}

bool puppet_valid(const psprecomp::GuestMemory &mem) {
    return g_puppet != 0u && mem.load32(g_puppet) == g::kSpongeBobEntVtable;
}

// Replace the game's input state with the puppet's; returns the manager (0 = none).
std::uint32_t swap_input(psprecomp::GuestMemory &mem, InputState &saved) {
    const std::uint32_t mgr = mem.load32(kInputMgrPtr);
    if (mgr == 0u || mem.raw_pointer(mgr, 0x118u) == nullptr) return 0u;
    const PuppetInput input = puppet_input();
    for (std::uint32_t i = 0u; i < kButtons.size(); ++i) {
        const std::uint32_t address = mgr + kInputButtons + i * 4u;
        saved.buttons[i] = mem.load32(address);
        const bool now = (input.held & kButtons[i]) != 0u, before = (g_previous_held & kButtons[i]) != 0u;
        mem.store32(address, now ? (before ? 3u : 2u) : (before ? 1u : 0u));
    }
    g_previous_held = input.held;
    for (std::uint32_t i = 0u; i < 2u; ++i) saved.stick[i] = mem.load32(mgr + kInputStick + i * 4u);
    store_f32(mem, mgr + kInputStick, input.stick_x);
    store_f32(mem, mgr + kInputStick + 4u, input.stick_y);
    return mgr;
}

void save_view(const psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t view);
void load_view(psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t view);

// Tail-call `original`, coming back through the return trampoline.
void call_then_undo(psprecomp::AllegrexContext &ctx, std::uint32_t original, Pending pending) {
    pending.return_address = ctx.gpr[31];
    pending.stack = ctx.gpr[29];
    g_pending.push_back(pending);
    ctx.gpr[31] = kReturnTrampoline;
    ctx.pc = original;
}

void update_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    const std::size_t index = (ctx.pc - kUpdateTrampolines) / 4u;
    const std::uint32_t original = g_original_update.at(index);
    auto &mem = rt.memory();
    const std::uint32_t entity = ctx.gpr[4] - kHooks[index].offset;
    const std::uint32_t player = g::find_player(mem);
    // Fly: no walking, gravity or collision for player 1 (spongebob_fly.hpp).
    if (entity == player && player != 0u && kHooks[index].vtable == kPlayerActionVtable && fly_active()) {
        ctx.set_gpr(2, 0u);
        ctx.pc = ctx.gpr[31];
        return;
    }
    bool for_player2 = false;
    if (puppet_valid(mem) && player != 0u && player != g_puppet && entity != player) {
        const float to_player2 = distance2(mem, entity, g_puppet), to_player1 = distance2(mem, entity, player);
        constexpr float kRange2 = kTakeTurnsRange * kTakeTurnsRange;
        if (entity == g_puppet) for_player2 = true;
        else if (puppet_status().knocked_out) for_player2 = false;  // lying there: the world ignores it
        else if (kHooks[index].pick == Pick::Bouncy && !(f32(mem, entity + kHooks[index].jump_height) > 0.0f))
            for_player2 = false;
        else if (kHooks[index].pick == Pick::Bouncy) {
            for_player2 = to_player2 < to_player1;
            // Once per trampoline and level: seen, and first used by player 2.
            std::uint8_t &seen = g_trampolines[entity];
            if ((seen & 1u) == 0u)
                std::fprintf(stderr, "[coop] trampoline %08x (%s) jump height %.2f\n", entity,
                             kHooks[index].vtable == 0x08A74C80u ? "CTriggerEnt" : "CTriggerStatic",
                             f32(mem, entity + kHooks[index].jump_height));
            if (for_player2 && (seen & 2u) == 0u) std::fprintf(stderr, "[coop] trampoline %08x: player 2's turn\n", entity);
            seen |= for_player2 ? 3u : 1u;
        }
        else if (kHooks[index].pick == Pick::TakeTurns && to_player1 < kRange2 && to_player2 < kRange2)
            for_player2 = (g_turns[entity] ^= 1u) != 0u;
        else for_player2 = to_player2 < to_player1;
    }
    if (!for_player2) {
        ctx.pc = original;
        return;
    }
    ++g_status.swapped_updates;
    Pending pending;
    pending.player = player;
    if (entity == g_puppet && kHooks[index].vtable == kPlayerActionVtable) {
        pending.input_mgr = swap_input(mem, pending.input);
        // Split screen: the stick moves player 2 relative to their own camera.
        // The controller reads the story camera, so it holds player 2's view meanwhile.
        if (g_split.enabled && g_split.player2_saved && !g_split.player2_loaded &&
            mem.load32(g_split.camera) == g::camera::kStoryCameraVtable) {
            save_view(mem, g_split.camera, 0u);
            load_view(mem, g_split.camera, 1u);
            pending.player1_view = true;
        }
    }
    mem.store32(mem.load32(g::kGameSessionPtr) + g::kSessionPlayer, g_puppet);
    call_then_undo(ctx, original, pending);
}

bool camera_word_is_state(std::uint32_t offset) {
    return std::find(kCameraNotState.begin(), kCameraNotState.end(), offset) == kCameraNotState.end();
}

void save_view(const psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t view) {
    for (std::uint32_t at = 0u; at < kCameraSize; at += 4u)
        if (camera_word_is_state(at)) g_split.views[view][at / 4u] = mem.load32(camera + at);
}

void load_view(psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t view) {
    for (std::uint32_t at = 0u; at < kCameraSize; at += 4u)
        if (camera_word_is_state(at)) mem.store32(camera + at, g_split.views[view][at / 4u]);
}

// Split screen: this update draws one player's view. Player 2's is loaded into
// the camera for it and put away again at the next tick, after the frame was
// drawn, so between frames the camera always holds player 1's.
// Camera reset (F1 › Co-op, or F10): a level event can leave the story camera
// in a mode or a place that only made sense for one player. Each view, at its
// next update, goes back to following its player from behind (like the game's
// own L recentre: distance 3.0, height 0.9 above the target, which is the
// player + 1.3 in y) with the default elevation.
std::atomic<bool> g_reset_request{false};
std::array<bool, 2> g_reset_view{};

void take_reset_request() {
    if (g_reset_request.exchange(false)) g_reset_view = {true, true};
}

void reset_view(psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t entity) {
    namespace cam = g::camera;
    mem.store32(camera + kCameraMode, 0u);
    store_f32(mem, camera + cam::kElevation, 0.0f);
    const float yaw = f32(mem, entity + g::player::kController + g::controller::kYaw);
    const float forward[3] = {std::sin(yaw), 0.0f, std::cos(yaw)};
    float target[3], eye[3];
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        target[i] = f32(mem, entity + g::player::kPosition + i * 4u) + (i == 1u ? 1.3f : 0.0f);
        eye[i] = target[i] - forward[i] * 3.0f + (i == 1u ? 0.9f : 0.0f);
    }
    for (const std::uint32_t at : {cam::kTarget, cam::kTargetSmoothed, cam::kTargetGoal, cam::kTargetCopy})
        for (std::uint32_t i = 0u; i < 3u; ++i) store_f32(mem, camera + at + i * 4u, target[i]);
    for (const std::uint32_t at : {cam::kEye, cam::kEyeSmoothed, cam::kEyeGoal, cam::kEyeCopy})
        for (std::uint32_t i = 0u; i < 3u; ++i) store_f32(mem, camera + at + i * 4u, eye[i]);
    std::fprintf(stderr, "[camera] reset behind %08x\n", entity);
}

void split_camera_update(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx, std::uint32_t player) {
    auto &mem = rt.memory();
    const std::uint32_t camera = ctx.gpr[4];
    if (camera != g_split.camera) {  // a new level: a new camera
        g_split.camera = camera;
        g_split.player2_saved = false;
        g_split.next = 0u;
    }
    const std::uint32_t view = g_split.next;
    g_split.next ^= 1u;
    g_split.drawn = view + 1u;

    // Each view moves every other frame: give it the time of two.
    const float dt = std::fmin(std::fmax(ctx.fpr[12], 0.0f), 0.1f) * 2.0f;
    ctx.fpr[12] = dt;
    ++g_status.camera_updates;
    if (view == 0u) {
        if (std::exchange(g_reset_view[0], false)) reset_view(mem, camera, player);
        camera_stick_turn(mem, camera, dt);
        ctx.pc = g_original_camera;
        return;
    }
    save_view(mem, camera, 0u);
    if (g_split.player2_saved) load_view(mem, camera, 1u);
    g_split.player2_loaded = true;
    if (std::exchange(g_reset_view[1], false)) reset_view(mem, camera, g_puppet);
    std::uint8_t rx = 128u, ry = 128u;
    puppet_camera_stick(rx, ry);
    camera_stick_turn(mem, camera, dt, rx, ry);
    // Follow player 2: the camera reads both its entity and the session's player.
    Pending pending;
    pending.player = player;
    mem.store32(mem.load32(g::kGameSessionPtr) + g::kSessionPlayer, g_puppet);
    pending.followed_camera = camera;
    pending.followed = mem.load32(camera + kCameraFollowed);
    mem.store32(camera + kCameraFollowed, g_puppet);
    call_then_undo(ctx, g_original_camera, pending);
}

void split_log(const psprecomp::GuestMemory &mem, const char *when) {
    static const bool enabled = std::getenv("PSPRECOMP_SPLIT_LOG") != nullptr;
    if (!enabled || g_split.camera == 0u) return;
    const std::uint32_t c = g_split.camera;
    const std::uint32_t followed = mem.load32(c + kCameraFollowed);
    std::fprintf(stderr, "[split] %s mode=%u frame=%llu view=%u eye=(%.2f %.2f %.2f) target=(%.2f %.2f %.2f) orbit=%.2f followed=%08x at (%.2f %.2f %.2f)\n",
                 when, mem.load32(c + kCameraMode), static_cast<unsigned long long>(world_frame()), g_split.drawn, f32(mem, c + 8), f32(mem, c + 12), f32(mem, c + 16), f32(mem, c + 0x84),
                 f32(mem, c + 0x88), f32(mem, c + 0x8C), f32(mem, c + g::camera::kOrbitDistance), followed,
                 followed ? f32(mem, followed + kEntityPosition) : 0.0f, followed ? f32(mem, followed + kEntityPosition + 4) : 0.0f,
                 followed ? f32(mem, followed + kEntityPosition + 8) : 0.0f);
}

// At the tick, once the frame is drawn: put player 2's view away.
void split_tick(psprecomp::GuestMemory &mem) {
    split_log(mem, "tick");
    if (g_split.player2_loaded) {
        g_split.player2_loaded = false;
        if (mem.load32(g_split.camera) == g::camera::kStoryCameraVtable) {
            save_view(mem, g_split.camera, 1u);
            g_split.player2_saved = true;
            load_view(mem, g_split.camera, 0u);
        } else {
            g_split.camera = 0u;  // freed with its level
        }
    }
    // The game draws a frame after this tick, with the view its last camera
    // update committed, into the buffer it shows from the tick after the next
    // (it flips after its VBlank wait).
    g_split.shown = g_split.flipping;
    g_split.flipping = g_split.drawing;
    g_split.drawing = g_split.drawn;
    g_split.drawn = 0u;
    ge_renderer_set_split_hud(g_split.drawing != 0u && g_split.own_view == 0u);  // online: whole frames
}

void camera_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    auto &mem = rt.memory();
    const std::uint32_t player = g::find_player(mem);
    const bool follows_player = player != 0u && mem.load32(ctx.gpr[4] + kCameraFollowed) == player;
    if (follows_player && fly_camera(mem, ctx.gpr[4], player)) {
        ctx.pc = kCameraCommit;
        return;
    }
    const bool both = puppet_valid(mem) && follows_player;
    take_reset_request();
    if (follows_player && !(both && g_split.enabled) && std::exchange(g_reset_view[0], false)) {
        g_reset_view[1] = false;  // one camera: player 1's view (the shared camera then frames both)
        reset_view(mem, ctx.gpr[4], player);
    }
    if (both && g_split.enabled) {
        if (mem.load32(ctx.gpr[4] + kCameraMode) == 0u || g_reset_view[0] || g_reset_view[1]) {
            split_camera_update(rt, ctx, player);
            return;
        }
        g_split.next = 0u;  // a conversation: whole frames, the game's own shots
        ctx.pc = g_original_camera;
        return;
    }
    const float dt = std::fmin(std::fmax(ctx.fpr[12], 0.0f), 0.1f);
    // The right stick orbits the eye; the game's update then follows from there.
    if (follows_player) camera_stick_turn(mem, ctx.gpr[4], dt);
    // Ease the offset so a teleporting player does not jerk the camera.
    if (both && f32(mem, ctx.gpr[4] + g::camera::kOrbitDistance) < kSqueezedDistance) g_solo_left = kSoloSeconds;
    g_solo_left = std::fmax(g_solo_left - dt, 0.0f);
    // Squeezed all the way onto its target the camera has no direction left to
    // back out along, and stays there until player 1 walks: give it one.
    if (both && f32(mem, ctx.gpr[4] + g::camera::kOrbitDistance) < kStuckDistance) {
        constexpr float kBack[3] = {0.0f, 0.9f, 3.0f};
        for (std::uint32_t i = 0u; i < 3u; ++i)
            store_f32(mem, ctx.gpr[4] + g::camera::kEyeCopy + i * 4u,
                      f32(mem, ctx.gpr[4] + g::camera::kTargetCopy + i * 4u) + kBack[i]);
    }
    const float blend = 1.0f - std::exp(-6.0f * dt);
    float length2 = 0.0f;
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const float wanted = both && g_solo_left == 0.0f ? 0.5f * (f32(mem, g_puppet + kEntityPosition + i * 4u) -
                                            f32(mem, player + kEntityPosition + i * 4u))
                                  : 0.0f;
        g_camera_offset[i] += (wanted - g_camera_offset[i]) * blend;
        length2 += g_camera_offset[i] * g_camera_offset[i];
    }
    if (!both || length2 < 1e-6f) {
        ctx.pc = g_original_camera;
        return;
    }
    ++g_status.camera_updates;
    Pending pending;
    pending.shifted = player;
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const std::uint32_t address = player + kEntityPosition + i * 4u;
        pending.position[i] = mem.load32(address);
        store_f32(mem, address, f32(mem, address) + g_camera_offset[i]);
    }
    const float zoom = 1.0f + kZoomPerUnit * 2.0f * std::sqrt(length2);
    for (std::size_t i = 0u; i < kCameraDistances.size(); ++i) {
        pending.camera[i] = mem.load32(kCameraDistances[i]);
        store_f32(mem, kCameraDistances[i], f32(mem, kCameraDistances[i]) * zoom);
    }
    call_then_undo(ctx, g_original_camera, pending);
}

void undo(psprecomp::GuestMemory &mem, const Pending &pending) {
    if (pending.player != 0u) {
        // Unless the game replaced the player meanwhile (level change).
        const std::uint32_t slot = mem.load32(g::kGameSessionPtr) + g::kSessionPlayer;
        if (mem.load32(slot) == g_puppet) mem.store32(slot, pending.player);
    }
    if (pending.shifted != 0u) {
        for (std::uint32_t i = 0u; i < 3u; ++i)
            mem.store32(pending.shifted + kEntityPosition + i * 4u, pending.position[i]);
        for (std::size_t i = 0u; i < kCameraDistances.size(); ++i)
            mem.store32(kCameraDistances[i], pending.camera[i]);
    }
    if (pending.followed_camera != 0u && mem.load32(pending.followed_camera + kCameraFollowed) == g_puppet)
        mem.store32(pending.followed_camera + kCameraFollowed, pending.followed);
    if (pending.player1_view && mem.load32(g_split.camera) == g::camera::kStoryCameraVtable)
        load_view(mem, g_split.camera, 0u);
    if (pending.input_mgr != 0u) {
        for (std::uint32_t i = 0u; i < kButtons.size(); ++i)
            mem.store32(pending.input_mgr + kInputButtons + i * 4u, pending.input.buttons[i]);
        for (std::uint32_t i = 0u; i < 2u; ++i)
            mem.store32(pending.input_mgr + kInputStick + i * 4u, pending.input.stick[i]);
    }
}

void return_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    auto &mem = rt.memory();
    // Anything above our frame belongs to a call that never returned.
    while (!g_pending.empty() && g_pending.back().stack != ctx.gpr[29]) {
        undo(mem, g_pending.back());
        g_pending.pop_back();
    }
    if (g_pending.empty()) {
        rt.stop("shared world: lost the return address of a hooked update");
        return;
    }
    const Pending pending = g_pending.back();
    g_pending.pop_back();
    undo(mem, pending);
    ctx.pc = pending.return_address;
}

// PSPRECOMP_VTABLE_PROBE=<vtable>[,<vtable>...]: counts the calls to each slot of those
// vtables and prints them every 600 frames (which slot a class updates through).
constexpr std::uint32_t kProbeBase = 0x08B6F800u;
struct Probe { std::uint32_t vtable{}, slot{}, original{}; std::uint64_t calls{}; };
std::vector<Probe> g_probes;
void probe_trampoline(psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
    Probe &p = g_probes.at((ctx.pc - kProbeBase) / 4u);
    ++p.calls;
    ctx.pc = p.original;
}
void probe_install(psprecomp::Runtime &rt) {
    const char *text = std::getenv("PSPRECOMP_VTABLE_PROBE");
    static bool done = false;
    if (text == nullptr || done || g::find_player(rt.memory()) == 0u) return;
    done = true;
    auto &mem = rt.memory();
    for (const char *p = text; *p;) {
        char *end = nullptr;
        const std::uint32_t vt = static_cast<std::uint32_t>(std::strtoul(p, &end, 0));
        for (std::uint32_t slot = 0u; slot < 40u; ++slot) {
            const std::uint32_t f = mem.load32(vt + slot * 4u);
            if (f < 0x08804000u || f >= 0x08A60000u) break;
            const std::uint32_t at = kProbeBase + static_cast<std::uint32_t>(g_probes.size()) * 4u;
            g_probes.push_back({vt, slot, f, 0u});
            rt.register_function(at, &probe_trampoline, "probe");
            mem.store32(vt + slot * 4u, at);
        }
        p = *end == ',' ? end + 1 : end;
    }
}
void probe_report() {
    if (g_probes.empty() || world_frame() % 600u != 0u) return;
    std::fprintf(stderr, "[probe] frame %llu", (unsigned long long)world_frame());
    for (const Probe &p : g_probes)
        if (p.calls) std::fprintf(stderr, " %08x/%u:%llu", p.vtable, p.slot, (unsigned long long)p.calls);
    std::fprintf(stderr, "\n");
}

}  // namespace

void shared_world_install(psprecomp::Runtime &rt) {
    for (std::uint32_t i = 0u; i < kHooks.size(); ++i)
        rt.register_function(kUpdateTrampolines + i * 4u, &update_trampoline, "shared_world_update");
    rt.register_function(kCameraTrampoline, &camera_trampoline, "shared_world_camera");
    rt.register_function(kReturnTrampoline, &return_trampoline, "shared_world_return");
}

void shared_world_tick(psprecomp::Runtime &rt, std::uint32_t puppet, bool split_screen, std::uint32_t own_view) {
    auto &mem = rt.memory();
    split_tick(mem);
    probe_install(rt);
    probe_report();
    g_split.enabled = split_screen && puppet != 0u;
    g_split.own_view = own_view;
    // PSPRECOMP_CAMERA_RESET_AT=<frame>: press "Reset camera" then (headless tests).
    static const long reset_at = std::getenv("PSPRECOMP_CAMERA_RESET_AT") ? std::atol(std::getenv("PSPRECOMP_CAMERA_RESET_AT")) : -1;
    if (reset_at >= 0 && world_frame() == static_cast<std::uint64_t>(reset_at)) shared_world_reset_camera();
    if (puppet != g_puppet) {  // a new level
        g_turns.clear();
        g_trampolines.clear();
    }
    g_puppet = puppet;
    // The camera's slot also for the right stick (spongebob_camera_stick.hpp).
    if (puppet == 0u && !cheats().fly && !camera_stick_used()) return;
    const std::uint32_t camera_slot = g::camera::kStoryCameraVtable + kCameraUpdateSlot * 4u;
    if (const std::uint32_t current = mem.load32(camera_slot); current != kCameraTrampoline) {
        g_original_camera = current;
        mem.store32(camera_slot, kCameraTrampoline);
    }
    if (puppet == 0u && !cheats().fly) return;
    // Point the slots at the trampolines (they pass straight through when there
    // is no second player, so they can stay).
    for (std::uint32_t i = 0u; i < kHooks.size(); ++i) {
        const std::uint32_t slot = kHooks[i].vtable + kHooks[i].slot * 4u;
        const std::uint32_t trampoline = kUpdateTrampolines + i * 4u;
        const std::uint32_t current = mem.load32(slot);
        if (current == trampoline) continue;
        g_original_update[i] = current;
        mem.store32(slot, trampoline);
    }
}

const SharedWorldStatus &shared_world_status() { return g_status; }

void shared_world_reset_camera() { g_reset_request = true; }

std::uint32_t shared_world_split_view() { return g_split.shown; }

}  // namespace spongebob
