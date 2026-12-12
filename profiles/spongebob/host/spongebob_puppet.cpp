#include "spongebob_puppet.hpp"

#include "game/spongebob_player.hpp"
#include "spongebob_guest_call.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iostream>

namespace spongebob {
namespace {

namespace g = game;

// --- engine addresses (ULUS10478) -------------------------------------------
constexpr std::uint32_t kLoadEntityInstance = 0x0880D1BCu;  // (file, instance name, &out, 1)
constexpr std::uint32_t kSpongeBobEntFile = 0x08A604FCu;    // "sb01.ent"
constexpr std::uint32_t kPostLoadSlot = 5u;                 // CSpongeBobEnt::vfunc_05 (collision, ...)
constexpr std::uint32_t kDeleteSlot = 1u;                   // deleting destructor
constexpr std::uint32_t kRefCount = 4u;                     // entity reference count
// Player 2 comes back to player 1 past these (they share a screen).
constexpr float kLeashDistance = 12.0f;
constexpr float kLeashBelow = 5.0f;        // fell off something

PuppetStatus g_status;
std::uint32_t g_puppet = 0u;
std::uint32_t g_last_player = 0u;
PuppetTarget g_target;

float f32(const psprecomp::GuestMemory &mem, std::uint32_t address) {
    const std::uint32_t bits = mem.load32(address);
    float value;
    std::memcpy(&value, &bits, 4u);
    return value;
}

std::uint32_t bits(float value) {
    std::uint32_t b;
    std::memcpy(&b, &value, 4u);
    return b;
}

bool puppet_alive(const psprecomp::GuestMemory &mem, std::uint32_t player) {
    return g_puppet != 0u && g_puppet != player && mem.load32(g_puppet) == g::kSpongeBobEntVtable;
}

bool spawn(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::uint32_t player) {
    auto &mem = rt.memory();
    const std::uint32_t session = mem.load32(g::kGameSessionPtr);
    const std::uint32_t name = host_call_scratch(caller, 0u);
    static constexpr char kInstance[] = "sb01_002";
    for (std::uint32_t i = 0u; i < sizeof kInstance; ++i) mem.store8(name + i, static_cast<std::uint8_t>(kInstance[i]));
    const std::uint32_t out = host_call_scratch(caller, 0x20u);
    mem.store32(out, 0u);
    const GuestCallResult load = host_call_guest(rt, caller, kLoadEntityInstance, {kSpongeBobEntFile, name, out, 1u});
    const std::uint32_t entity = mem.load32(out);
    if (!load.ok || entity == 0u || mem.load32(entity) != g::kSpongeBobEntVtable) {
        std::cerr << "[puppet] could not load sb01.ent (ok=" << load.ok << " out=" << psprecomp::hex32(entity) << ")\n";
        return false;
    }
    const std::uint32_t post_load = mem.load32(mem.load32(entity) + kPostLoadSlot * 4u);
    const GuestCallResult ready = host_call_guest(rt, caller, post_load, {entity});
    mem.store32(session + g::kSessionPlayer, player);  // its constructor took over the session
    if (!ready.ok) {
        std::cerr << "[puppet] post-load failed\n";
        return false;
    }
    // Drop the reference the load handed us, as the game does after its own
    // loads (0x0880D50C): entity+4 counts references, and slot 1 deletes. The
    // level keeps its own and frees the puppet when it unloads; holding ours
    // leaked a whole CSpongeBobEnt (~230 KB) per level, until a long co-op
    // session ran the engine heap dry (a texture load got NULL and crashed).
    if (const std::uint32_t refs = mem.load32(entity + kRefCount); refs > 1u) {
        mem.store32(entity + kRefCount, refs - 1u);
    } else {
        std::cerr << "[puppet] the level did not keep player 2 (refs=" << refs << ")\n";
        mem.store32(entity + kRefCount, 0u);
        (void)host_call_guest(rt, caller, mem.load32(mem.load32(entity) + kDeleteSlot * 4u), {entity});
        return false;
    }
    g_puppet = entity;
    // Start beside the player (it is created at the origin).
    float start[3] = {f32(mem, player + g::player::kPosition) + 1.5f, f32(mem, player + g::player::kPosition + 4u),
                      f32(mem, player + g::player::kPosition + 8u)};
    set_entity_position(mem, entity, start);
    std::cerr << "[puppet] spawned CSpongeBobEnt 0x" << std::hex << entity << std::dec << " for player 2\n";
    return true;
}

}  // namespace

// Same copies the cheats' teleport writes (entity matrices, position copies,
// physics body), so physics does not snap it back.
void set_entity_position(psprecomp::GuestMemory &mem, std::uint32_t entity, const float xyz[3]) {
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        mem.store32(entity + g::player::kWorldMatrix + (12u + i) * 4u, bits(xyz[i]));
        mem.store32(entity + g::player::kRenderMatrix + (12u + i) * 4u, bits(xyz[i]));
        mem.store32(entity + g::player::kPositionCopy + i * 4u, bits(xyz[i]));
        mem.store32(entity + g::player::kPreviousPosition + i * 4u, bits(xyz[i]));
        mem.store32(entity + g::player::kVelocity + i * 4u, 0u);
    }
    if (const std::uint32_t body = mem.load32(entity + g::player::kRigidBody);
        body != 0u && mem.raw_pointer(body, 0x200u) != nullptr)
        for (const std::uint32_t copy : g::rigid_body::kPositionCopies)
            for (std::uint32_t i = 0u; i < 3u; ++i) mem.store32(body + copy + i * 4u, bits(xyz[i]));
}

PuppetInput puppet_input() {
    PuppetInput input;
    if (g_puppet == 0u || !g_target.active) return input;
    ++g_status.updates;
    input.held = g_target.held_buttons;
    input.stick_x = std::clamp(g_target.stick[0], -1.0f, 1.0f);
    input.stick_y = std::clamp(g_target.stick[1], -1.0f, 1.0f);
    return input;
}

void puppet_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, bool want_puppet, const PuppetTarget &target) {
    auto &mem = rt.memory();
    g_target = target;
    const std::uint32_t player = g::find_player(mem);
    if (!puppet_alive(mem, player)) g_puppet = 0u;
    // A new player entity means a level was just loaded: the only safe moment to
    // add the puppet (before the level's first checkpoint save).
    if (player != 0u && player != g_last_player) {
        g_last_player = player;
        g_puppet = 0u;
        if (want_puppet) (void)spawn(rt, caller, player);
    }
    if (player == 0u) g_last_player = 0u;
    g_status.entity = g_puppet;
    g_status.driving = g_puppet != 0u && target.active;
    if (g_puppet == 0u) return;
    // Never let the puppet die: its death could run the player's death logic.
    const std::uint32_t health_at = g_puppet + g::player::kController + g::controller::kHealth;
    if (const std::uint32_t health = mem.load32(health_at); health < 4u) g_status.hits += 4u - health;
    mem.store32(health_at, 4u);
    if (player == 0u) return;
    const float here[3] = {f32(mem, player + g::player::kPosition), f32(mem, player + g::player::kPosition + 4u),
                           f32(mem, player + g::player::kPosition + 8u)};
    const float dx = here[0] - f32(mem, g_puppet + g::player::kPosition);
    const float dy = here[1] - f32(mem, g_puppet + g::player::kPosition + 4u);
    const float dz = here[2] - f32(mem, g_puppet + g::player::kPosition + 8u);
    g_status.distance = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (g_status.distance > kLeashDistance || dy > kLeashBelow) {
        set_entity_position(mem, g_puppet, here);
        ++g_status.teleports;
    }
}

const PuppetStatus &puppet_status() { return g_status; }

}  // namespace spongebob
