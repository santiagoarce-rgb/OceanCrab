#pragma once
// Skeletons (.ahf) and animations (.ang) of the skinned models (docs/formats/models.md).
//
// .ahf: u32 0x01000000, u32 bone count, then 0x48 bytes per bone: u32 flags,
// float position[3] (where the bone sits in the bind pose, in the model's
// space), u16 index @0x10, u16 parent @0x12 (0xFFFF = none), u16 @0x14,
// u16 child count @0x16, u16 children[16] @0x18, name[0x10] @0x38. The bind
// pose has no rotations.
//
// .ang (read by the engine at 0x08975A74 and 0x08976ECC): u16 0x0B, u16 0x0100,
// u32 animation count, then name[0x10] + u32 offset per animation. Each one:
// u32 flags (bit 0: loops), u16 bone count, u16 shift, float keys per second,
// float 30, then one track per bone: u16 channels, u16 key count, and the keys
// of each channel in turn:
//   0x40  rotation, s16 x, y, z, w / 4096        (0x08: 4 bytes, 0x200: 16; unused)
//   0x80  scale, s16 x, y, z / 4096              (0x400: floats, 0x10: 3 bytes)
//   0x100 move, s16 x, y, z / 2^(15 - shift)     (0x800: floats, 0x20: 3 bytes)
// (bits 1, 2 and 4 say that a rotation, scale or move is there). The move is
// added to the bone's place relative to its parent; keys are evenly spaced and
// blended linearly (rotations along the shorter way).

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace oceancrab {

struct Bone {
    std::string name;
    int parent = -1;
    float position[3]{};  // bind pose, model space
};

struct Skeleton {
    std::vector<Bone> bones;  // parents come before their children
};

struct Animation {
    struct Track {
        std::vector<std::array<float, 4>> rotation;  // x, y, z, w
        std::vector<std::array<float, 3>> scale;
        std::vector<std::array<float, 3>> move;
    };
    std::string name;
    float rate = 30.f;  // keys per second
    std::uint32_t keys = 1u;
    bool loops = false;
    std::vector<Track> tracks;  // one per bone
    [[nodiscard]] float seconds() const { return keys > 1u ? static_cast<float>(keys - 1u) / rate : 0.f; }
};

// A bone's place: a 3x4 matrix, rows first (x' = m[0..3] . (x, y, z, 1)).
using Joint = std::array<float, 12>;

std::optional<Skeleton> decode_skeleton(const std::string &ahf);
std::vector<Animation> decode_animations(const std::string &ang, std::size_t bones);

// Where every bone is at `time` seconds of `animation` (null: the bind pose),
// as the matrix that takes a bind-pose point to its posed place.
void pose_skeleton(const Skeleton &skeleton, const Animation *animation, float time, std::vector<Joint> &skin);

// One key of one bone, relative to its parent: rotation (x, y, z, w), move
// (the bind offset included) and scale.
void bone_key(const Skeleton &skeleton, const Animation &animation, std::size_t bone, std::uint32_t key,
              float rotation[4], float move[3], float scale[3]);

}  // namespace oceancrab
