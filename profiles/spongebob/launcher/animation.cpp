#include "animation.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace oceancrab {

namespace {

template <typename T>
bool read(const std::string &bytes, std::size_t at, T &out) {
    if (at + sizeof(T) > bytes.size()) return false;
    std::memcpy(&out, bytes.data() + at, sizeof(T));
    return true;
}

Joint multiply(const Joint &a, const Joint &b) {
    Joint out{};
    for (int r = 0; r < 3; ++r) {
        for (int c = 0; c < 4; ++c)
            out[r * 4 + c] = a[r * 4] * b[c] + a[r * 4 + 1] * b[4 + c] + a[r * 4 + 2] * b[8 + c];
        out[r * 4 + 3] += a[r * 4 + 3];
    }
    return out;
}

// Rotation, then scale first, then move: T * R * S.
Joint compose(const float q[4], const float move[3], const float scale[3]) {
    float x = q[0], y = q[1], z = q[2], w = q[3];
    const float length = std::sqrt(x * x + y * y + z * z + w * w);
    if (length > 0.f) x /= length, y /= length, z /= length, w /= length;
    else w = 1.f;
    const float r[9] = {1.f - 2.f * (y * y + z * z), 2.f * (x * y - z * w),       2.f * (x * z + y * w),
                        2.f * (x * y + z * w),       1.f - 2.f * (x * x + z * z), 2.f * (y * z - x * w),
                        2.f * (x * z - y * w),       2.f * (y * z + x * w),       1.f - 2.f * (x * x + y * y)};
    Joint out{};
    for (int row = 0; row < 3; ++row) {
        for (int c = 0; c < 3; ++c) out[row * 4 + c] = r[row * 3 + c] * scale[c];
        out[row * 4 + 3] = move[row];
    }
    return out;
}

// Keys `key` and `key + 1` of a channel, blended by `t`.
template <std::size_t N>
std::array<float, N> blend(const std::vector<std::array<float, N>> &keys, std::uint32_t key, float t) {
    const std::array<float, N> &a = keys[std::min<std::size_t>(key, keys.size() - 1u)];
    std::array<float, N> b = keys[std::min<std::size_t>(key + 1u, keys.size() - 1u)];
    if constexpr (N == 4) {
        if (a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3] < 0.f)
            for (float &value : b) value = -value;
    }
    std::array<float, N> out{};
    for (std::size_t i = 0; i < N; ++i) out[i] = a[i] + (b[i] - a[i]) * t;
    return out;
}

}  // namespace

std::optional<Skeleton> decode_skeleton(const std::string &ahf) {
    std::uint32_t magic = 0u, count = 0u;
    if (!read(ahf, 0u, magic) || !read(ahf, 4u, count) || magic != 0x01000000u || count == 0u || count > 256u ||
        8u + count * 0x48u > ahf.size())
        return std::nullopt;
    Skeleton skeleton;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::size_t at = 8u + i * 0x48u;
        Bone bone;
        std::int16_t parent = -1;
        read(ahf, at + 4u, bone.position), read(ahf, at + 0x12u, parent);
        bone.parent = parent >= 0 && static_cast<std::uint32_t>(parent) < count && static_cast<std::uint32_t>(parent) != i
                          ? parent
                          : -1;
        bone.name.assign(ahf.c_str() + at + 0x38u, ::strnlen(ahf.c_str() + at + 0x38u, 0x10u));
        skeleton.bones.push_back(std::move(bone));
    }
    // A loop of parents would never end: cut it.
    for (std::size_t i = 0; i < skeleton.bones.size(); ++i) {
        int at = skeleton.bones[i].parent;
        for (std::size_t steps = 0; at >= 0; at = skeleton.bones[at].parent)
            if (++steps > skeleton.bones.size()) {
                skeleton.bones[i].parent = -1;
                break;
            }
    }
    return skeleton;
}

std::vector<Animation> decode_animations(const std::string &ang, std::size_t bones) {
    std::vector<Animation> out;
    std::uint32_t version = 0u, count = 0u;
    if (!read(ang, 0u, version) || !read(ang, 4u, count) || (version & 0xFFFFu) != 0x0Bu || count > 1024u) return out;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::size_t entry = 8u + i * 0x14u;
        std::uint32_t at = 0u, flags = 0u;
        std::uint16_t tracks = 0u, shift = 0u;
        Animation animation;
        if (!read(ang, entry + 0x10u, at) || !read(ang, at, flags) || !read(ang, at + 4u, tracks) ||
            !read(ang, at + 6u, shift) || !read(ang, at + 8u, animation.rate))
            break;
        animation.name.assign(ang.c_str() + entry, ::strnlen(ang.c_str() + entry, 0x10u));
        animation.loops = (flags & 1u) != 0u;
        if (tracks != bones || !(animation.rate > 0.f) || shift > 15u) continue;
        const float move_unit = 1.f / static_cast<float>(1u << (15u - shift));
        std::size_t p = at + 16u;
        bool good = true;
        for (std::uint16_t b = 0u; b < tracks && good; ++b) {
            std::uint16_t channels = 0u, keys = 0u;
            if (!read(ang, p, channels) || !read(ang, p + 2u, keys) || keys == 0u) {
                good = false;
                break;
            }
            p += 4u;
            animation.keys = std::max<std::uint32_t>(animation.keys, keys);
            Animation::Track track;
            // Every channel the engine knows, in its order; the disc only uses the s16 ones.
            const struct {
                std::uint16_t bit;
                std::size_t size;
            } layout[] = {{0x200u, 16u}, {0x40u, 8u}, {0x08u, 4u}, {0x400u, 12u}, {0x80u, 6u},
                          {0x10u, 3u},   {0x800u, 12u}, {0x100u, 6u}, {0x20u, 3u}};
            for (const auto &channel : layout) {
                if ((channels & channel.bit) == 0u) continue;
                if (p + channel.size * keys > ang.size()) {
                    good = false;
                    break;
                }
                for (std::uint16_t k = 0u; k < keys; ++k) {
                    const std::size_t key = p + channel.size * k;
                    std::int16_t s[4]{};
                    if (channel.bit == 0x40u) {
                        read(ang, key, s);
                        track.rotation.push_back({s[0] / 4096.f, s[1] / 4096.f, s[2] / 4096.f, s[3] / 4096.f});
                    } else if (channel.bit == 0x80u) {
                        std::memcpy(s, ang.data() + key, 6u);
                        track.scale.push_back({s[0] / 4096.f, s[1] / 4096.f, s[2] / 4096.f});
                    } else if (channel.bit == 0x100u) {
                        std::memcpy(s, ang.data() + key, 6u);
                        track.move.push_back({s[0] * move_unit, s[1] * move_unit, s[2] * move_unit});
                    } else if (channel.bit == 0x400u || channel.bit == 0x800u) {
                        std::array<float, 3> value{};
                        std::memcpy(value.data(), ang.data() + key, 12u);
                        (channel.bit == 0x400u ? track.scale : track.move).push_back(value);
                    }
                }
                p += channel.size * keys;
            }
            animation.tracks.push_back(std::move(track));
        }
        if (good) out.push_back(std::move(animation));
    }
    return out;
}

void bone_key(const Skeleton &skeleton, const Animation &animation, std::size_t bone, std::uint32_t key,
              float rotation[4], float move[3], float scale[3]) {
    const Bone &b = skeleton.bones[bone];
    for (int a = 0; a < 3; ++a) move[a] = b.position[a] - (b.parent >= 0 ? skeleton.bones[b.parent].position[a] : 0.f);
    rotation[0] = rotation[1] = rotation[2] = 0.f, rotation[3] = 1.f;
    scale[0] = scale[1] = scale[2] = 1.f;
    if (bone >= animation.tracks.size()) return;
    const Animation::Track &track = animation.tracks[bone];
    if (!track.rotation.empty()) {
        const auto &q = track.rotation[std::min<std::size_t>(key, track.rotation.size() - 1u)];
        std::copy(q.begin(), q.end(), rotation);
    }
    if (!track.scale.empty()) {
        const auto &s = track.scale[std::min<std::size_t>(key, track.scale.size() - 1u)];
        std::copy(s.begin(), s.end(), scale);
    }
    if (!track.move.empty()) {
        const auto &m = track.move[std::min<std::size_t>(key, track.move.size() - 1u)];
        for (int a = 0; a < 3; ++a) move[a] += m[a];
    }
}

void pose_skeleton(const Skeleton &skeleton, const Animation *animation, float time, std::vector<Joint> &skin) {
    const std::size_t count = skeleton.bones.size();
    skin.assign(count, Joint{1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f, 0.f, 0.f, 0.f, 1.f, 0.f});
    if (animation == nullptr) return;
    float position = std::max(0.f, time) * animation->rate;
    if (animation->keys > 1u) {
        const float last = static_cast<float>(animation->keys - 1u);
        position = animation->loops ? std::fmod(position, last) : std::min(position, last);
    }
    const auto key = static_cast<std::uint32_t>(position);
    const float t = position - static_cast<float>(key);
    std::vector<Joint> world(count);
    std::vector<bool> done(count, false);
    const auto place = [&](auto &self, std::size_t i) -> const Joint & {
        if (done[i]) return world[i];
        const Bone &bone = skeleton.bones[i];
        float q[4] = {0.f, 0.f, 0.f, 1.f}, move[3], scale[3] = {1.f, 1.f, 1.f};
        for (int a = 0; a < 3; ++a) move[a] = bone.position[a] - (bone.parent >= 0 ? skeleton.bones[bone.parent].position[a] : 0.f);
        if (i < animation->tracks.size()) {
            const Animation::Track &track = animation->tracks[i];
            if (!track.rotation.empty()) {
                const auto r = blend(track.rotation, key, t);
                std::copy(r.begin(), r.end(), q);
            }
            if (!track.scale.empty()) {
                const auto s = blend(track.scale, key, t);
                std::copy(s.begin(), s.end(), scale);
            }
            if (!track.move.empty()) {
                const auto m = blend(track.move, key, t);
                for (int a = 0; a < 3; ++a) move[a] += m[a];
            }
        }
        const Joint local = compose(q, move, scale);
        world[i] = bone.parent >= 0 ? multiply(self(self, static_cast<std::size_t>(bone.parent)), local) : local;
        done[i] = true;
        return world[i];
    };
    for (std::size_t i = 0; i < count; ++i) {
        Joint joint = place(place, i);
        // The bind pose has no rotations: undoing it is moving back from the bone's place.
        const float *p = skeleton.bones[i].position;
        for (int r = 0; r < 3; ++r) joint[r * 4 + 3] -= joint[r * 4] * p[0] + joint[r * 4 + 1] * p[1] + joint[r * 4 + 2] * p[2];
        skin[i] = joint;
    }
}

}  // namespace oceancrab
