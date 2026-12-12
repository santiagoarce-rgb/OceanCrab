#include "spongebob_shared_world.hpp"

#include "game/spongebob_camera.hpp"
#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_camera_stick.hpp"
#include "spongebob_fly.hpp"
#include "spongebob_puppet.hpp"

#include <array>
#include <cmath>
#include <cstring>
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
struct Hook {
    std::uint32_t vtable, slot;
    std::uint32_t offset = 0u;  // of the object inside its entity
};
constexpr std::array kHooks = {
    Hook{g::kSpongeBobEntVtable, kUpdateSlot},
    Hook{kPlayerActionVtable, kActionSlot, kActionInEntity},
    Hook{g::enemy::kEntVtable, kUpdateSlot},
    Hook{kEnemyActionVtable, kActionSlot, kActionInEntity},
    Hook{0x08A75F18u /* CPickupEnt */, kUpdateSlot},
    Hook{0x08A75FA8u /* CPickupEntCallBack */, kUpdateSlot},
    Hook{0x08A759B8u /* CTikiEnt */, kUpdateSlot},
    Hook{0x08A75A60u /* CTikiScript */, kUpdateSlot},
    Hook{0x08A75B38u /* CTrapEnt */, kUpdateSlot}};

// Host scratch memory (CLAUDE.md).
constexpr std::uint32_t kUpdateTrampolines = 0x08B6F200u;  // one per hook, 16 bytes apart
constexpr std::uint32_t kCameraTrampoline = 0x08B6F300u;
constexpr std::uint32_t kReturnTrampoline = 0x08B6F310u;

std::array<std::uint32_t, kHooks.size()> g_original_update{};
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

// Tail-call `original`, coming back through the return trampoline.
void call_then_undo(psprecomp::AllegrexContext &ctx, std::uint32_t original, Pending pending) {
    pending.return_address = ctx.gpr[31];
    pending.stack = ctx.gpr[29];
    g_pending.push_back(pending);
    ctx.gpr[31] = kReturnTrampoline;
    ctx.pc = original;
}

void update_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    const std::size_t index = (ctx.pc - kUpdateTrampolines) / 16u;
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
    const bool for_player2 =
        puppet_valid(mem) && player != 0u && player != g_puppet && entity != player &&
        (entity == g_puppet || distance2(mem, entity, g_puppet) < distance2(mem, entity, player));
    if (!for_player2) {
        ctx.pc = original;
        return;
    }
    ++g_status.swapped_updates;
    Pending pending;
    pending.player = player;
    if (entity == g_puppet && kHooks[index].vtable == kPlayerActionVtable) pending.input_mgr = swap_input(mem, pending.input);
    mem.store32(mem.load32(g::kGameSessionPtr) + g::kSessionPlayer, g_puppet);
    call_then_undo(ctx, original, pending);
}

void camera_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    auto &mem = rt.memory();
    const std::uint32_t player = g::find_player(mem);
    const bool follows_player = player != 0u && mem.load32(ctx.gpr[4] + kCameraFollowed) == player;
    if (follows_player && fly_camera(mem, ctx.gpr[4], player)) {
        ctx.pc = kCameraCommit;
        return;
    }
    const float dt = std::fmin(std::fmax(ctx.fpr[12], 0.0f), 0.1f);
    // The right stick orbits the eye; the game's update then follows from there.
    if (follows_player) camera_stick_turn(mem, ctx.gpr[4], dt);
    const bool both = puppet_valid(mem) && follows_player;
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

}  // namespace

void shared_world_install(psprecomp::Runtime &rt) {
    for (std::uint32_t i = 0u; i < kHooks.size(); ++i)
        rt.register_function(kUpdateTrampolines + i * 16u, &update_trampoline, "shared_world_update");
    rt.register_function(kCameraTrampoline, &camera_trampoline, "shared_world_camera");
    rt.register_function(kReturnTrampoline, &return_trampoline, "shared_world_return");
}

void shared_world_tick(psprecomp::Runtime &rt, std::uint32_t puppet) {
    auto &mem = rt.memory();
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
        const std::uint32_t trampoline = kUpdateTrampolines + i * 16u;
        const std::uint32_t current = mem.load32(slot);
        if (current == trampoline) continue;
        g_original_update[i] = current;
        mem.store32(slot, trampoline);
    }
}

const SharedWorldStatus &shared_world_status() { return g_status; }

}  // namespace spongebob
