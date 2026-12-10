#include "spongebob_puppet.hpp"

#include "game/spongebob_camera.hpp"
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
constexpr float kStopDistance = 0.3f;      // closer than this: stand still
constexpr float kFullSpeedDistance = 1.5f; // stick fully tilted from here
constexpr float kTeleportDistance = 6.0f;  // too far behind: jump there
// Local co-op: player 2 comes back to player 1 past these (they share a screen).
constexpr float kLeashDistance = 12.0f;
constexpr float kLeashBelow = 5.0f;        // fell off something

PuppetStatus g_status;
std::uint32_t g_puppet = 0u;
std::uint32_t g_last_player = 0u;
std::uint32_t g_camera = 0u;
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

std::uint32_t scan_for_vtable(const psprecomp::GuestMemory &mem, std::uint32_t vtable) {
    constexpr std::uint32_t kBegin = 0x08A7D200u, kEnd = 0x0A000000u;  // .data .. end of RAM
    const std::uint8_t *ram = mem.raw_pointer(kBegin, kEnd - kBegin);
    if (ram == nullptr) return 0u;
    for (std::uint32_t off = 0u; off + 4u <= kEnd - kBegin; off += 4u) {
        std::uint32_t word;
        std::memcpy(&word, ram + off, 4u);
        if (word == vtable) return kBegin + off;
    }
    return 0u;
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
    g_puppet = entity;
    // Start beside the player (it is created at the origin).
    float start[3] = {f32(mem, player + g::player::kPosition) + 1.5f, f32(mem, player + g::player::kPosition + 4u),
                      f32(mem, player + g::player::kPosition + 8u)};
    set_entity_position(mem, entity, start);
    std::cerr << "[puppet] spawned CSpongeBobEnt 0x" << std::hex << entity << std::dec << " for the remote player\n";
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

PuppetInput puppet_input(const psprecomp::GuestMemory &mem) {
    PuppetInput input;
    if (g_puppet == 0u || !g_target.active) return input;
    ++g_status.updates;
    input.held = g_target.held_buttons;
    if (g_target.local) {
        input.stick_x = std::clamp(g_target.stick[0], -1.0f, 1.0f);
        input.stick_y = std::clamp(g_target.stick[1], -1.0f, 1.0f);
        return input;
    }
    const float dx = g_target.position[0] - f32(mem, g_puppet + g::player::kPosition);
    const float dz = g_target.position[2] - f32(mem, g_puppet + g::player::kPosition + 8u);
    const float distance = std::sqrt(dx * dx + dz * dz);
    g_status.distance = distance;
    if (distance <= kStopDistance) return input;
    // Camera-relative: stick up walks along the camera's view direction.
    float fx = 0.0f, fz = 1.0f;
    if (g_camera != 0u) {
        fx = f32(mem, g_camera + g::camera::kTarget) - f32(mem, g_camera + g::camera::kEye);
        fz = f32(mem, g_camera + g::camera::kTarget + 8u) - f32(mem, g_camera + g::camera::kEye + 8u);
        const float length = std::sqrt(fx * fx + fz * fz);
        if (length > 1e-4f) { fx /= length; fz /= length; } else { fx = 0.0f; fz = 1.0f; }
    }
    const float tilt = std::clamp((distance - kStopDistance) / (kFullSpeedDistance - kStopDistance), 0.25f, 1.0f);
    const float ux = dx / distance, uz = dz / distance;
    // Right of the view direction (x, z) is (-z, x) in the game's handedness.
    input.stick_y = (ux * fx + uz * fz) * tilt;
    input.stick_x = (ux * -fz + uz * fx) * tilt;
    return input;
}

void puppet_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::uint64_t frame,
                 bool want_puppet, const PuppetTarget &target) {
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
    if ((g_camera == 0u || mem.load32(g_camera) != g::camera::kStoryCameraVtable) && frame % 30u == 0u)
        g_camera = scan_for_vtable(mem, g::camera::kStoryCameraVtable);
    // Never let the puppet die: its death could run the player's death logic.
    const std::uint32_t health_at = g_puppet + g::player::kController + g::controller::kHealth;
    if (const std::uint32_t health = mem.load32(health_at); health < 4u) g_status.hits += 4u - health;
    mem.store32(health_at, 4u);
    if (target.local) {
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
    } else if (target.active) {
        const float dx = target.position[0] - f32(mem, g_puppet + g::player::kPosition);
        const float dy = target.position[1] - f32(mem, g_puppet + g::player::kPosition + 4u);
        const float dz = target.position[2] - f32(mem, g_puppet + g::player::kPosition + 8u);
        if (dx * dx + dy * dy + dz * dz > kTeleportDistance * kTeleportDistance) {
            set_entity_position(mem, g_puppet, target.position);
            ++g_status.teleports;
        }
    }
}

const PuppetStatus &puppet_status() { return g_status; }

}  // namespace spongebob
