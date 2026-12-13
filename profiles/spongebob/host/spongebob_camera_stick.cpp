#include "spongebob_camera_stick.hpp"

#include "game/spongebob_camera.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>
#include <utility>

// Online co-op runs this on both computers and compares memory: no libm
// transcendental functions (they differ between C libraries), and the file is
// built with -ffp-contract=off (CMakeLists.txt) so no FMA changes a rounding.

namespace spongebob {
namespace {

namespace cam = game::camera;

constexpr float kYawRate = 6.2831853f;  // rad/s at full tilt: one turn a second
constexpr float kPitchRate = 1.2f;      // rad/s

// The elevation (cam::kElevation) is the angle R + stick changes in the game;
// every update eases it back towards 0 on its own.
constexpr float kMinElevation = -0.8f, kMaxElevation = 0.8f;  // ~10 deg up to ~60 deg down

std::uint8_t g_rx = 128u, g_ry = 128u;
bool g_used = false;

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

// Small angles only (|a| <= ~0.7 rad a frame): plain arithmetic, the same everywhere.
void sin_cos(float a, float &s, float &c) {
    const float a2 = a * a;
    s = a * (1.0f - a2 / 6.0f * (1.0f - a2 / 20.0f * (1.0f - a2 / 42.0f)));
    c = 1.0f - a2 / 2.0f * (1.0f - a2 / 12.0f * (1.0f - a2 / 30.0f));
}

}  // namespace

void camera_stick_set(std::uint8_t rx, std::uint8_t ry) {
    g_rx = rx;
    g_ry = ry;
    if (rx != 128u || ry != 128u) g_used = true;
}

bool camera_stick_used() { return g_used; }

// PSPRECOMP_CAMERA_LOG[=all]: the view's heading and elevation (degrees) every 30 updates (or every one).
void log_camera(const psprecomp::GuestMemory &mem, std::uint32_t camera) {
    static const bool enabled = std::getenv("PSPRECOMP_CAMERA_LOG") != nullptr;
    static std::uint64_t updates = 0u;
    static const bool every = enabled && std::string_view(std::getenv("PSPRECOMP_CAMERA_LOG")) == "all";
    if (!enabled || (updates++ % 30u != 0u && !every)) return;
    float d[3];
    for (std::uint32_t i = 0u; i < 3u; ++i)
        d[i] = f32(mem, camera + cam::kTarget + i * 4u) - f32(mem, camera + cam::kEye + i * 4u);
    constexpr float kDegrees = 57.29578f;
    std::fprintf(stderr, "[camera] update=%llu heading=%.1f elevation=%.1f distance=%.2f stick=%u,%u angle=%.3f\n",
                 static_cast<unsigned long long>(updates - 1u), std::atan2(d[0], d[2]) * kDegrees,
                 std::atan2(d[1], std::sqrt(d[0] * d[0] + d[2] * d[2])) * kDegrees,
                 std::sqrt(d[0] * d[0] + d[1] * d[1] + d[2] * d[2]), g_rx, g_ry, f32(mem, camera + cam::kElevation));
}

bool camera_stick_turn(psprecomp::GuestMemory &mem, std::uint32_t camera, float dt) {
    log_camera(mem, camera);
    return camera_stick_turn(mem, camera, dt, g_rx, g_ry);
}

bool camera_stick_turn(psprecomp::GuestMemory &mem, std::uint32_t camera, float dt, std::uint8_t rx, std::uint8_t ry) {
    if ((rx == 128u && ry == 128u) || !(dt > 0.0f)) return false;
    if (dt > 0.1f) dt = 0.1f;
    const float right = static_cast<float>(static_cast<int>(rx) - 128) / 127.0f;
    const float up = static_cast<float>(128 - static_cast<int>(ry)) / 127.0f;
    // Stick right turns the view right: its heading (atan2(x, z)) goes down.
    if (right != 0.0f) {
        float sy, cy;
        sin_cos(-right * kYawRate * dt, sy, cy);
        // The eye's copies, each about its own target (current / smoothed / goal / copy).
        constexpr std::array<std::pair<std::uint32_t, std::uint32_t>, 4> kPairs{{
            {cam::kEye, cam::kTarget},
            {cam::kEyeSmoothed, cam::kTargetSmoothed},
            {cam::kEyeGoal, cam::kTargetGoal},
            {cam::kEyeCopy, cam::kTargetCopy},
        }};
        for (const auto &[eye_at, target_at] : kPairs) {
            float target[3], d[3];
            for (std::uint32_t i = 0u; i < 3u; ++i) {
                target[i] = f32(mem, camera + target_at + i * 4u);
                d[i] = target[i] - f32(mem, camera + eye_at + i * 4u);
            }
            const float x = d[0] * cy + d[2] * sy;
            const float z = d[2] * cy - d[0] * sy;
            store_f32(mem, camera + eye_at, target[0] - x);
            store_f32(mem, camera + eye_at + 8u, target[2] - z);
        }
    }
    // Stick up looks up: the eye goes down (a lower angle).
    if (up != 0.0f) {
        const float elevation = f32(mem, camera + cam::kElevation);
        store_f32(mem, camera + cam::kElevation, std::clamp(elevation - up * kPitchRate * dt, kMinElevation, kMaxElevation));
    }
    return true;
}

}  // namespace spongebob
