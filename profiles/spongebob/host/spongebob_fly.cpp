#include "spongebob_fly.hpp"

#include "game/spongebob_camera.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_controls.hpp"
#include "spongebob_mouse.hpp"
#include "spongebob_puppet.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace spongebob {
namespace {

namespace g = game;

constexpr std::uint32_t kUp = 0x10u, kRight = 0x20u, kDown = 0x40u, kLeft = 0x80u, kR = 0x200u, kCircle = 0x2000u,
                        kCross = 0x4000u, kSquare = 0x8000u;
constexpr float kLookSpeed = 2.0f;   // radians/s
constexpr float kMaxPitch = 1.45f;
constexpr float kTeleported = 2.0f;
constexpr float kFast = 4.0f;        // Circle
constexpr float kEyeDistance = 3.1f, kTargetHeight = 1.3f;  // as the game's own camera

bool g_active = false;
bool g_aimed = false;  // yaw / pitch taken over from the game's camera
float g_yaw = 0.0f, g_pitch = 0.0f;
std::uint32_t g_player = 0u;
float g_start[3] = {};
bool g_started = false;
float g_position[3] = {};  // ours: the physics body keeps falling a little every frame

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

float stick(std::uint8_t raw) {
    const float v = (static_cast<float>(raw) - 127.5f) / 127.5f;
    return std::fabs(v) < 0.2f ? 0.0f : v;
}

}  // namespace

bool fly_active() { return g_active; }

const float *fly_start() { return g_started ? g_start : nullptr; }

void fly_tick(psprecomp::GuestMemory &mem, std::uint32_t buttons, std::uint8_t stick_x, std::uint8_t stick_y,
              float dt) {
    const std::uint32_t player = g::find_player(mem);
    g_active = cheats().fly && player != 0u;
    if (!g_active) {
        g_aimed = false;
        g_player = 0u;
        return;
    }
    if (!g_aimed) return;  // until the camera has run once
    float x = stick(stick_x), y = -stick(stick_y);  // right, forward
    float look_x = 0.0f, look_y = 0.0f;             // right, up
    if ((buttons & kR) != 0u) {
        look_x = x;
        look_y = y;
        x = y = 0.0f;
    }
    if ((buttons & kRight) != 0u) look_x += 1.0f;
    if ((buttons & kLeft) != 0u) look_x -= 1.0f;
    if ((buttons & kUp) != 0u) look_y += 1.0f;
    if ((buttons & kDown) != 0u) look_y -= 1.0f;
    look_x += static_cast<float>(spongebob_camera_axis_x()) / 127.0f;
    look_y += static_cast<float>(spongebob_camera_axis_y()) / 127.0f;
    // Returns the mouse's angle while the mouse moves, or else the one given.
    g_yaw += spongebob_mouse_camera_turn_angle(-look_x * kLookSpeed * dt);
    g_pitch += spongebob_mouse_camera_pitch_angle(look_y * kLookSpeed * dt);
    g_pitch = std::clamp(g_pitch, -kMaxPitch, kMaxPitch);

    const float sy = std::sin(g_yaw), cy = std::cos(g_yaw), sp = std::sin(g_pitch), cp = std::cos(g_pitch);
    const float step = static_cast<float>(cheats().fly_speed.load()) * ((buttons & kCircle) != 0u ? kFast : 1.0f) * dt;
    const float lift = ((buttons & kCross) != 0u ? 1.0f : 0.0f) - ((buttons & kSquare) != 0u ? 1.0f : 0.0f);
    // Right of the view direction (x, z) is (-z, x).
    // A cheat or the level moved the player far away: go on from there.
    float here[3], moved = 0.0f;
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        here[i] = f32(mem, player + g::player::kPosition + i * 4u);
        moved = std::max(moved, std::fabs(here[i] - g_position[i]));
    }
    if (g_player != player || moved > kTeleported) std::copy(here, here + 3, g_position);
    if (g_player == 0u) {
        std::copy(here, here + 3, g_start);
        g_started = true;
    }
    g_player = player;
    g_position[0] += (sy * cp * y - cy * x) * step;
    g_position[1] += (sp * y + lift) * step;
    g_position[2] += (cy * cp * y + sy * x) * step;
    set_entity_position(mem, player, g_position);
}

bool fly_camera(psprecomp::GuestMemory &mem, std::uint32_t camera, std::uint32_t player) {
    if (!g_active || player == 0u) return false;
    if (!g_aimed) {
        float d[3];
        for (std::uint32_t i = 0u; i < 3u; ++i)
            d[i] = f32(mem, camera + g::camera::kTarget + i * 4u) - f32(mem, camera + g::camera::kEye + i * 4u);
        g_yaw = std::atan2(d[0], d[2]);
        g_pitch = std::clamp(std::atan2(d[1], std::hypot(d[0], d[2])), -kMaxPitch, kMaxPitch);
        g_aimed = true;
    }
    const float forward[3] = {std::sin(g_yaw) * std::cos(g_pitch), std::sin(g_pitch),
                              std::cos(g_yaw) * std::cos(g_pitch)};
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const float target = (g_player == player ? g_position[i] : f32(mem, player + g::player::kPosition + i * 4u)) + (i == 1u ? kTargetHeight : 0.0f);
        const float eye = target - forward[i] * kEyeDistance;
        for (const std::uint32_t at : {g::camera::kEye, g::camera::kEyeSmoothed, g::camera::kEyeGoal, g::camera::kEyeCopy})
            store_f32(mem, camera + at + i * 4u, eye);
        for (const std::uint32_t at :
             {g::camera::kTarget, g::camera::kTargetSmoothed, g::camera::kTargetGoal, g::camera::kTargetCopy})
            store_f32(mem, camera + at + i * 4u, target);
    }
    return true;
}

}  // namespace spongebob
