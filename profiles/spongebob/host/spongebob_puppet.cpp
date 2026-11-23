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
constexpr std::uint32_t kSpongeBobControllerVtable = 0x08A77460u;
constexpr std::uint32_t kControllerSlots = 9u;
constexpr std::uint32_t kControllerUpdateSlot = 2u;         // vfunc_02: once per frame
constexpr std::uint32_t kPspControllerVtable = 0x08A7C518u; // CPSPController (the global pad)

// CPSPController pad state (mapped with scripted input, NOTES.md session 17).
namespace pad {
constexpr std::uint32_t kStick = 0x270u;      // float x, y (y: +1 = up/forward); +0x278 copy
constexpr std::uint32_t kPressed = 0x280u;    // buttons that went down this frame
constexpr std::uint32_t kHeld = 0x284u;       // buttons held (+0x288 a second copy)
constexpr std::uint32_t kRaw = 0x28Cu;        // stick bytes lx, ly, lx, ly (0x80 = centre)
constexpr std::uint32_t kSize = 0x20u;        // [kStick, kRaw + 4)
}  // namespace pad

// Host scratch memory [0x08B61000, 0x08B70000) (CLAUDE.md).
constexpr std::uint32_t kPuppetControllerVtable = 0x08B6F000u;
constexpr std::uint32_t kPuppetUpdateTrampoline = 0x08B6F100u;

constexpr float kStopDistance = 0.3f;      // closer than this: stand still
constexpr float kFullSpeedDistance = 1.5f; // stick fully tilted from here
constexpr float kTeleportDistance = 6.0f;  // too far behind: jump there

PuppetStatus g_status;
std::uint32_t g_puppet = 0u;
std::uint32_t g_last_player = 0u;
std::uint32_t g_original_update = 0u;
std::uint32_t g_pad = 0u;
std::uint32_t g_camera = 0u;
PuppetTarget g_target;
std::uint32_t g_previous_held = 0u;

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

bool puppet_alive(const psprecomp::GuestMemory &mem) {
    return g_puppet != 0u && mem.load32(g_puppet) == g::kSpongeBobEntVtable &&
           mem.load32(g_puppet + g::player::kController) == kPuppetControllerVtable;
}

// Same copies the cheats' teleport writes (entity matrices, position copies,
// physics body), so physics does not snap it back.
void set_position(psprecomp::GuestMemory &mem, std::uint32_t entity, const float xyz[3]) {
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

// The puppet's controller update: run the original with the pad swapped for
// the remote player's virtual input.
void puppet_update_trampoline(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    auto &mem = rt.memory();
    const bool ours = g_puppet != 0u && ctx.gpr[4] == g_puppet + g::player::kController;
    std::uint8_t saved[pad::kSize];
    std::uint8_t *pad_state = g_pad != 0u ? mem.raw_pointer(g_pad + pad::kStick, pad::kSize) : nullptr;
    if (ours && pad_state != nullptr) {
        std::memcpy(saved, pad_state, pad::kSize);
        float stick_x = 0.0f, stick_y = 0.0f;
        std::uint32_t held = 0u;
        if (g_target.active) {
            const float dx = g_target.position[0] - f32(mem, g_puppet + g::player::kPosition);
            const float dz = g_target.position[2] - f32(mem, g_puppet + g::player::kPosition + 8u);
            const float distance = std::sqrt(dx * dx + dz * dz);
            g_status.distance = distance;
            held = g_target.held_buttons;
            // Camera-relative: stick up walks along the camera's view direction.
            float fx = 0.0f, fz = 1.0f;
            if (g_camera != 0u) {
                fx = f32(mem, g_camera + g::camera::kTarget) - f32(mem, g_camera + g::camera::kEye);
                fz = f32(mem, g_camera + g::camera::kTarget + 8u) - f32(mem, g_camera + g::camera::kEye + 8u);
                const float length = std::sqrt(fx * fx + fz * fz);
                if (length > 1e-4f) { fx /= length; fz /= length; } else { fx = 0.0f; fz = 1.0f; }
            }
            if (distance > kStopDistance) {
                const float tilt = std::clamp((distance - kStopDistance) / (kFullSpeedDistance - kStopDistance), 0.25f, 1.0f);
                const float ux = dx / distance, uz = dz / distance;
                // Right of the view direction (x, z) is (-z, x) in the game's handedness (checked in loopback).
                stick_y = (ux * fx + uz * fz) * tilt;
                stick_x = (ux * -fz + uz * fx) * tilt;
            }
        }
        const std::uint32_t pressed = held & ~g_previous_held;
        g_previous_held = held;
        const auto to_byte = [](float v) {
            return static_cast<std::uint32_t>(std::clamp(static_cast<int>(std::lround(128.0f + v * 127.0f)), 0, 255));
        };
        const std::uint32_t lx = to_byte(stick_x), ly = to_byte(-stick_y);
        mem.store32(g_pad + pad::kStick, bits(stick_x));
        mem.store32(g_pad + pad::kStick + 4u, bits(stick_y));
        mem.store32(g_pad + pad::kStick + 8u, bits(stick_x));
        mem.store32(g_pad + pad::kStick + 12u, bits(stick_y));
        mem.store32(g_pad + pad::kPressed, pressed);
        mem.store32(g_pad + pad::kHeld, held);
        mem.store32(g_pad + pad::kHeld + 4u, held);
        mem.store32(g_pad + pad::kRaw, lx | (ly << 8u) | (lx << 16u) | (ly << 24u));
        ++g_status.updates;
    }
    (void)host_call_guest_ctx(rt, ctx, g_original_update);
    if (ours && pad_state != nullptr) std::memcpy(mem.raw_pointer(g_pad + pad::kStick, pad::kSize), saved, pad::kSize);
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
    // Private controller vtable: same methods, but the update goes through the trampoline.
    for (std::uint32_t i = 0u; i < kControllerSlots; ++i)
        mem.store32(kPuppetControllerVtable + i * 4u, mem.load32(kSpongeBobControllerVtable + i * 4u));
    g_original_update = mem.load32(kSpongeBobControllerVtable + kControllerUpdateSlot * 4u);
    mem.store32(kPuppetControllerVtable + kControllerUpdateSlot * 4u, kPuppetUpdateTrampoline);
    mem.store32(entity + g::player::kController, kPuppetControllerVtable);
    g_puppet = entity;
    g_previous_held = 0u;
    // Start beside the player (it is created at the origin).
    float start[3] = {f32(mem, player + g::player::kPosition) + 1.5f, f32(mem, player + g::player::kPosition + 4u),
                      f32(mem, player + g::player::kPosition + 8u)};
    set_position(mem, entity, start);
    std::cerr << "[puppet] spawned CSpongeBobEnt 0x" << std::hex << entity << std::dec << " for the remote player\n";
    return true;
}

}  // namespace

void puppet_install(psprecomp::Runtime &rt) {
    rt.register_function(kPuppetUpdateTrampoline, &puppet_update_trampoline, "puppet_controller_update");
}

void puppet_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::uint64_t frame,
                 bool want_puppet, const PuppetTarget &target) {
    auto &mem = rt.memory();
    g_target = target;
    const std::uint32_t player = g::find_player(mem);
    if (!puppet_alive(mem)) g_puppet = 0u;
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
    if (g_pad == 0u || mem.load32(g_pad) != kPspControllerVtable) g_pad = scan_for_vtable(mem, kPspControllerVtable);
    if ((g_camera == 0u || mem.load32(g_camera) != g::camera::kStoryCameraVtable) && frame % 30u == 0u)
        g_camera = scan_for_vtable(mem, g::camera::kStoryCameraVtable);
    // Never let the puppet die: its death could run the player's death logic.
    mem.store32(g_puppet + g::player::kController + g::controller::kHealth, 4u);
    if (target.active) {
        const float dx = target.position[0] - f32(mem, g_puppet + g::player::kPosition);
        const float dy = target.position[1] - f32(mem, g_puppet + g::player::kPosition + 4u);
        const float dz = target.position[2] - f32(mem, g_puppet + g::player::kPosition + 8u);
        if (dx * dx + dy * dy + dz * dz > kTeleportDistance * kTeleportDistance) {
            set_position(mem, g_puppet, target.position);
            ++g_status.teleports;
        }
    }
}

const PuppetStatus &puppet_status() { return g_status; }

}  // namespace spongebob
