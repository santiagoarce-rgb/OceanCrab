#pragma once
// CCameraStory: the gameplay camera in story mode (phase 2 reverse engineering).
//
// Class chain (GCC RTTI): CCameraStory -> CCameraBase. Ctor 0x0880B848. Alive
// while a level/hub is playable; CWStandardCamera (vtable 0x08A73EE8) exists
// from boot and is the platform view, not the gameplay rig.
//
// Mapped with PSPRECOMP_OBJECT_RECORD + tools/symbolize/player_record.py in the
// hub and level 1: the eye orbits the target at a fixed distance (+0x1D0,
// ~3.11), the target is the player position + 1.3 in y, and L recentres the
// eye behind the player. Holding R turns the stick into a free orbit: x spins
// the azimuth (~4.5 deg/frame at full tilt), y the elevation (clamped near
// -4.4 deg at the bottom), and the player stops walking (speed 0.20 vs 3.57).
// The heading is not stored: the eye position itself is rotated about the target
// each frame. The elevation is an angle (+0x1C0): the update (0x0880A51C..)
// takes its sine and cosine with the distance 3.0 (0x08A5C17C) and height 0.9
// (0x08A5C188), eases it back to 0 at 0.4 rad/s (0x08A5C180) and keeps it
// above -0.8 (0x08A5C184). 0 is the default view, ~15 deg down; 0.8 ~60 deg down.

#include <cstdint>

namespace spongebob::game::camera {

inline constexpr std::uint32_t kStoryCameraVtable = 0x08A741D0u;

// Each vector has three copies; during the L recentre the second one lags the
// others, so they look like current / smoothed / goal.
inline constexpr std::uint32_t kEye = 0x008u;            // float x,y,z  (confirmed)
inline constexpr std::uint32_t kEyeSmoothed = 0x014u;    // float x,y,z  (likely)
inline constexpr std::uint32_t kEyeGoal = 0x020u;        // float x,y,z  (likely)
inline constexpr std::uint32_t kTarget = 0x084u;         // float x,y,z = player + (0, 1.3, 0) (confirmed)
inline constexpr std::uint32_t kTargetSmoothed = 0x090u; // float x,y,z  (likely)
inline constexpr std::uint32_t kTargetGoal = 0x09Cu;     // float x,y,z  (likely)
inline constexpr std::uint32_t kEyeCopy = 0x190u;        // float x,y,z  (likely)
inline constexpr std::uint32_t kTargetCopy = 0x1A8u;     // float x,y,z  (likely)
inline constexpr std::uint32_t kElevation = 0x1C0u;      // float radians, 0 = default (confirmed)
inline constexpr std::uint32_t kOrbitDistance = 0x1D0u;  // float ~3.11  (confirmed)

}  // namespace spongebob::game::camera
