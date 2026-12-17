#include "export.hpp"

#include "spongebob_pkg.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <vector>

namespace oceancrab {
namespace {

std::uint32_t crc32(const std::uint8_t *data, std::size_t size, std::uint32_t crc = 0xFFFFFFFFu) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256u; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) != 0u ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
            t[i] = c;
        }
        return t;
    }();
    for (std::size_t i = 0; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8u);
    return crc;
}

void put_be32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}

std::string json_string(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\') out += '\\';
        if (static_cast<unsigned char>(c) < 0x20u) continue;
        out += c;
    }
    return out + "\"";
}

std::string number(float value) {
    if (!std::isfinite(value)) value = 0.f;
    std::ostringstream text;
    text.precision(9);
    text << value;
    return text.str();
}

}  // namespace

// A PNG of RGBA pixels (R in the low byte), compressed with the packages' own deflate.
std::vector<std::uint8_t> encode_png(const ModelTexture &texture) {
    const std::uint32_t width = static_cast<std::uint32_t>(texture.width), height = static_cast<std::uint32_t>(texture.height);
    std::vector<std::uint8_t> raw;
    raw.reserve((width * 4u + 1u) * height);
    for (std::uint32_t y = 0; y < height; ++y) {
        raw.push_back(0u);  // no filter
        for (std::uint32_t x = 0; x < width; ++x) {
            const std::uint32_t pixel = texture.rgba[y * width + x];
            for (int c = 0; c < 4; ++c) raw.push_back(static_cast<std::uint8_t>(pixel >> (8 * c)));
        }
    }
    std::vector<std::uint8_t> zlib{0x78, 0x01};
    const std::string packed = spongebob::deflate_fixed(std::string(raw.begin(), raw.end()));
    zlib.insert(zlib.end(), packed.begin(), packed.end());
    std::uint32_t a = 1u, b = 0u;
    for (const std::uint8_t byte : raw) {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }
    put_be32(zlib, (b << 16u) | a);

    std::vector<std::uint8_t> png{0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    const auto chunk = [&](const char *type, const std::vector<std::uint8_t> &data) {
        put_be32(png, static_cast<std::uint32_t>(data.size()));
        const std::size_t start = png.size();
        png.insert(png.end(), type, type + 4);
        png.insert(png.end(), data.begin(), data.end());
        put_be32(png, crc32(png.data() + start, png.size() - start) ^ 0xFFFFFFFFu);
    };
    std::vector<std::uint8_t> header;
    put_be32(header, width);
    put_be32(header, height);
    header.insert(header.end(), {8u, 6u, 0u, 0u, 0u});  // 8-bit RGBA
    chunk("IHDR", header);
    chunk("IDAT", zlib);
    chunk("IEND", {});
    return png;
}

std::string export_glb(const Model &model, const std::string &name, unsigned hidden, const std::filesystem::path &file) {
    // Triangles per texture (-1: none), from the strips.
    std::map<int, std::vector<std::uint32_t>> triangles;
    const auto &v = model.vertices;
    std::vector<bool> used(v.size(), false);
    for (const Model::Strip &strip : model.strips) {
        if (((hidden >> strip.group) & 1u) != 0u || strip.count < 3u) continue;
        if (strip.first + strip.count > v.size()) continue;
        std::vector<std::uint32_t> &list = triangles[strip.texture];
        for (std::uint32_t i = 2u; i < strip.count; ++i) {
            std::uint32_t a = strip.first + i - 2u, b = strip.first + i - 1u;
            const std::uint32_t c = strip.first + i;
            if ((i & 1u) != 0u) std::swap(a, b);  // strips flip every other triangle
            const auto same = [&](std::uint32_t p, std::uint32_t q) {
                return v[p].x == v[q].x && v[p].y == v[q].y && v[p].z == v[q].z;
            };
            if (same(a, b) || same(b, c) || same(a, c)) continue;  // the joins between strips
            list.insert(list.end(), {a, b, c});
            used[a] = used[b] = used[c] = true;
        }
    }
    std::erase_if(triangles, [](const auto &entry) { return entry.second.empty(); });
    if (triangles.empty()) return "Nothing to export.";

    // Only the vertices in use, renumbered.
    std::vector<std::uint32_t> remap(v.size(), 0u);
    std::vector<std::uint32_t> kept;
    for (std::size_t i = 0; i < v.size(); ++i)
        if (used[i]) {
            remap[i] = static_cast<std::uint32_t>(kept.size());
            kept.push_back(static_cast<std::uint32_t>(i));
        }

    std::vector<std::uint8_t> bin;
    const auto align = [&] { while (bin.size() % 4u != 0u) bin.push_back(0u); };
    const auto append = [&](const void *data, std::size_t size) {
        const auto *bytes = static_cast<const std::uint8_t *>(data);
        bin.insert(bin.end(), bytes, bytes + size);
    };
    std::string views, accessors;
    int view_count = 0, accessor_count = 0;
    const auto add_view = [&](std::size_t offset, std::size_t length, int target) {
        if (!views.empty()) views += ",";
        views += "{\"buffer\":0,\"byteOffset\":" + std::to_string(offset) + ",\"byteLength\":" + std::to_string(length) +
                 (target != 0 ? ",\"target\":" + std::to_string(target) : std::string()) + "}";
        return view_count++;
    };
    const auto add_accessor = [&](int view, int component, std::size_t count, const char *type, const std::string &extra) {
        if (!accessors.empty()) accessors += ",";
        accessors += "{\"bufferView\":" + std::to_string(view) + ",\"componentType\":" + std::to_string(component) +
                     ",\"count\":" + std::to_string(count) + ",\"type\":\"" + type + "\"" + extra + "}";
        return accessor_count++;
    };

    // Positions, texture coordinates, colours.
    float low[3] = {1e30f, 1e30f, 1e30f}, high[3] = {-1e30f, -1e30f, -1e30f};
    std::size_t offset = bin.size();
    for (const std::uint32_t i : kept) {
        const float p[3] = {v[i].x, v[i].y, v[i].z};
        for (int k = 0; k < 3; ++k) low[k] = std::min(low[k], p[k]), high[k] = std::max(high[k], p[k]);
        append(p, sizeof p);
    }
    const int position = add_accessor(add_view(offset, bin.size() - offset, 34962), 5126, kept.size(), "VEC3",
                                      ",\"min\":[" + number(low[0]) + "," + number(low[1]) + "," + number(low[2]) +
                                          "],\"max\":[" + number(high[0]) + "," + number(high[1]) + "," + number(high[2]) + "]");
    offset = bin.size();
    for (const std::uint32_t i : kept) {
        const float uv[2] = {v[i].u, v[i].v};
        append(uv, sizeof uv);
    }
    const int uv = add_accessor(add_view(offset, bin.size() - offset, 34962), 5126, kept.size(), "VEC2", "");
    offset = bin.size();
    for (const std::uint32_t i : kept) append(&v[i].colour, 4u);
    const int colour = add_accessor(add_view(offset, bin.size() - offset, 34962), 5121, kept.size(), "VEC4", ",\"normalized\":true");

    // Skinned with a skeleton: each vertex's four heaviest bones, then the bones
    // as nodes and every animation.
    const bool rigged = model.skeleton && !model.skeleton->bones.empty() && model.skin.size() == v.size();
    int joints = -1, weights = -1;
    if (rigged) {
        const std::size_t bone_count = model.skeleton->bones.size();
        offset = bin.size();
        std::vector<std::array<float, 4>> weight_list;
        for (const std::uint32_t i : kept) {
            const Model::Skin &skin = model.skin[i];
            int order[5] = {0, 1, 2, 3, 4};
            std::sort(order, order + 5, [&](int a, int b) { return skin.weights[a] > skin.weights[b]; });
            std::uint16_t bone[4]{};
            std::array<float, 4> weight{};
            float total = 0.f;
            for (int j = 0; j < 4; ++j) {
                const int k = order[j];
                if (skin.weights[k] == 0u || skin.bones[k] >= bone_count) continue;
                bone[j] = skin.bones[k];
                weight[j] = skin.weights[k];
                total += weight[j];
            }
            if (total <= 0.f) weight = {1.f, 0.f, 0.f, 0.f}, total = 1.f;
            for (float &w : weight) w /= total;
            append(bone, sizeof bone);
            weight_list.push_back(weight);
        }
        joints = add_accessor(add_view(offset, bin.size() - offset, 34962), 5123, kept.size(), "VEC4", "");
        offset = bin.size();
        for (const auto &weight : weight_list) append(weight.data(), sizeof(float) * 4u);
        weights = add_accessor(add_view(offset, bin.size() - offset, 34962), 5126, kept.size(), "VEC4", "");
    }

    // Textures: a PNG each; how its alpha is used.
    std::string images, textures, materials, primitives;
    std::map<int, int> material_of;
    int image_count = 0, material_count = 0;
    for (const auto &[texture, list] : triangles) {
        std::string material = "{\"name\":";
        const bool has_texture = texture >= 0 && static_cast<std::size_t>(texture) < model.textures.size() &&
                                 !model.textures[texture].rgba.empty();
        const std::string texture_name = has_texture ? model.textures[texture].name : std::string();
        if (has_texture) {
            const ModelTexture &picture = model.textures[texture];
            bool cut = false, blend = false;
            for (const std::uint32_t pixel : picture.rgba) {
                const std::uint32_t alpha = pixel >> 24u;
                if (alpha == 0u) cut = true;
                else if (alpha != 255u) blend = true;
            }
            align();
            const std::vector<std::uint8_t> png = encode_png(picture);
            const std::size_t at = bin.size();
            append(png.data(), png.size());
            const int view = add_view(at, png.size(), 0);
            if (!images.empty()) images += ",", textures += ",";
            images += "{\"bufferView\":" + std::to_string(view) + ",\"mimeType\":\"image/png\"" +
                      (texture_name.empty() ? std::string() : ",\"name\":" + json_string(texture_name)) + "}";
            textures += "{\"sampler\":0,\"source\":" + std::to_string(image_count) + "}";
            material += json_string(texture_name.empty() ? "texture " + std::to_string(texture) : texture_name) +
                        ",\"pbrMetallicRoughness\":{\"baseColorTexture\":{\"index\":" + std::to_string(image_count) +
                        "},\"metallicFactor\":0,\"roughnessFactor\":1}";
            if (blend) material += ",\"alphaMode\":\"BLEND\"";
            else if (cut) material += ",\"alphaMode\":\"MASK\",\"alphaCutoff\":0.5";
            ++image_count;
        } else {
            material += "\"untextured\",\"pbrMetallicRoughness\":{\"metallicFactor\":0,\"roughnessFactor\":1}";
        }
        material += ",\"doubleSided\":true}";
        if (!materials.empty()) materials += ",";
        materials += material;

        align();
        const std::size_t at = bin.size();
        for (const std::uint32_t index : list) {
            const std::uint32_t renumbered = remap[index];
            append(&renumbered, 4u);
        }
        const int indices = add_accessor(add_view(at, bin.size() - at, 34963), 5125, list.size(), "SCALAR", "");
        if (!primitives.empty()) primitives += ",";
        primitives += "{\"attributes\":{\"POSITION\":" + std::to_string(position) + ",\"TEXCOORD_0\":" + std::to_string(uv) +
                      ",\"COLOR_0\":" + std::to_string(colour) +
                      (rigged ? ",\"JOINTS_0\":" + std::to_string(joints) + ",\"WEIGHTS_0\":" + std::to_string(weights) : std::string()) +
                      "},\"indices\":" + std::to_string(indices) +
                      ",\"material\":" + std::to_string(material_count++) + "}";
    }
    align();

    // The bones: node 1 + i, placed relative to their parents; the bind pose has no rotations.
    std::string nodes = "{\"name\":" + json_string(name) + ",\"mesh\":0" + (rigged ? ",\"skin\":0" : "") + "}";
    std::string scene_nodes = "0", skins, animations;
    if (rigged) {
        const Skeleton &skeleton = *model.skeleton;
        const std::size_t count = skeleton.bones.size();
        std::vector<std::vector<std::size_t>> children(count);
        std::string joint_list;
        for (std::size_t i = 0; i < count; ++i) {
            if (skeleton.bones[i].parent >= 0) children[skeleton.bones[i].parent].push_back(i);
            else scene_nodes += "," + std::to_string(1u + i);
            joint_list += (i != 0u ? "," : "") + std::to_string(1u + i);
        }
        offset = bin.size();
        for (std::size_t i = 0; i < count; ++i) {
            const Bone &bone = skeleton.bones[i];
            const float *p = bone.position;
            const float matrix[16] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, -p[0], -p[1], -p[2], 1};  // columns first
            append(matrix, sizeof matrix);
            float local[3];
            for (int a = 0; a < 3; ++a) local[a] = p[a] - (bone.parent >= 0 ? skeleton.bones[bone.parent].position[a] : 0.f);
            nodes += ",{\"name\":" + json_string(bone.name.empty() ? "bone " + std::to_string(i) : bone.name) +
                     ",\"translation\":[" + number(local[0]) + "," + number(local[1]) + "," + number(local[2]) + "]";
            if (!children[i].empty()) {
                nodes += ",\"children\":[";
                for (std::size_t c = 0; c < children[i].size(); ++c) nodes += (c != 0u ? "," : "") + std::to_string(1u + children[i][c]);
                nodes += "]";
            }
            nodes += "}";
        }
        const int inverse = add_accessor(add_view(offset, bin.size() - offset, 0), 5126, count, "MAT4", "");
        skins = "\"skins\":[{\"name\":\"skeleton\",\"inverseBindMatrices\":" + std::to_string(inverse) + ",\"joints\":[" +
                joint_list + "]}],";
        // Every animation: its keys as they are on the disc, blended linearly.
        for (const Animation &animation : model.animations) {
            std::map<std::uint32_t, int> times;  // key count -> accessor
            std::string channels, samplers;
            int sampler_count = 0;
            const auto time_accessor = [&](std::uint32_t keys) {
                if (const auto known = times.find(keys); known != times.end()) return known->second;
                const std::size_t at = bin.size();
                for (std::uint32_t k = 0; k < keys; ++k) {
                    const float t = static_cast<float>(k) / animation.rate;
                    append(&t, 4u);
                }
                const float last = static_cast<float>(keys - 1u) / animation.rate;
                return times[keys] = add_accessor(add_view(at, bin.size() - at, 0), 5126, keys, "SCALAR",
                                                  ",\"min\":[0],\"max\":[" + number(last) + "]");
            };
            const auto channel = [&](std::size_t bone, const char *path, std::uint32_t keys, int components, auto &&value) {
                const int input = time_accessor(keys);
                const std::size_t at = bin.size();
                for (std::uint32_t k = 0; k < keys; ++k) {
                    float out[4];
                    value(k, out);
                    append(out, sizeof(float) * components);
                }
                const int output = add_accessor(add_view(at, bin.size() - at, 0), 5126, keys, components == 4 ? "VEC4" : "VEC3", "");
                if (!samplers.empty()) samplers += ",", channels += ",";
                samplers += "{\"input\":" + std::to_string(input) + ",\"output\":" + std::to_string(output) +
                            ",\"interpolation\":\"LINEAR\"}";
                channels += "{\"sampler\":" + std::to_string(sampler_count++) + ",\"target\":{\"node\":" +
                            std::to_string(1u + bone) + ",\"path\":\"" + path + "\"}}";
            };
            for (std::size_t b = 0; b < count && b < animation.tracks.size(); ++b) {
                const Animation::Track &track = animation.tracks[b];
                float previous[4] = {0.f, 0.f, 0.f, 1.f};
                if (!track.rotation.empty())
                    channel(b, "rotation", static_cast<std::uint32_t>(track.rotation.size()), 4, [&](std::uint32_t k, float *out) {
                        float move[3], scale[3];
                        bone_key(skeleton, animation, b, k, out, move, scale);
                        float length = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2] + out[3] * out[3]);
                        if (length <= 0.f) out[3] = length = 1.f;
                        // Keep each key on the same side as the one before (the shorter way).
                        const float side = out[0] * previous[0] + out[1] * previous[1] + out[2] * previous[2] + out[3] * previous[3];
                        for (int c = 0; c < 4; ++c) out[c] = out[c] / length * (side < 0.f ? -1.f : 1.f), previous[c] = out[c];
                    });
                if (!track.move.empty())
                    channel(b, "translation", static_cast<std::uint32_t>(track.move.size()), 3, [&](std::uint32_t k, float *out) {
                        float rotation[4], scale[3];
                        bone_key(skeleton, animation, b, k, rotation, out, scale);
                    });
                if (!track.scale.empty())
                    channel(b, "scale", static_cast<std::uint32_t>(track.scale.size()), 3, [&](std::uint32_t k, float *out) {
                        float rotation[4], move[3];
                        bone_key(skeleton, animation, b, k, rotation, move, out);
                    });
            }
            if (channels.empty()) continue;
            if (!animations.empty()) animations += ",";
            animations += "{\"name\":" + json_string(animation.name) + ",\"channels\":[" + channels + "],\"samplers\":[" + samplers + "]}";
        }
    }

    std::string json = "{\"asset\":{\"version\":\"2.0\",\"generator\":\"Ocean Crab model viewer\"},\"scene\":0,"
                       "\"scenes\":[{\"nodes\":[" + scene_nodes + "]}],\"nodes\":[" + nodes + "],"
                       "\"meshes\":[{\"name\":" + json_string(name) + ",\"primitives\":[" + primitives + "]}],"
                       "\"materials\":[" + materials + "]," + skins +
                       (animations.empty() ? std::string() : "\"animations\":[" + animations + "],");
    if (image_count > 0)
        json += "\"images\":[" + images + "],\"textures\":[" + textures + "],\"samplers\":[{\"magFilter\":9729,"
                "\"minFilter\":9987,\"wrapS\":10497,\"wrapT\":10497}],";
    json += "\"accessors\":[" + accessors + "],\"bufferViews\":[" + views + "],\"buffers\":[{\"byteLength\":" +
            std::to_string(bin.size()) + "}]}";
    while (json.size() % 4u != 0u) json += ' ';

    std::vector<std::uint8_t> glb;
    const auto put32 = [&](std::uint32_t value) {
        for (int shift = 0; shift < 32; shift += 8) glb.push_back(static_cast<std::uint8_t>(value >> shift));
    };
    put32(0x46546C67u);  // "glTF"
    put32(2u);
    put32(static_cast<std::uint32_t>(12u + 8u + json.size() + 8u + bin.size()));
    put32(static_cast<std::uint32_t>(json.size()));
    put32(0x4E4F534Au);  // "JSON"
    glb.insert(glb.end(), json.begin(), json.end());
    put32(static_cast<std::uint32_t>(bin.size()));
    put32(0x004E4942u);  // "BIN"
    glb.insert(glb.end(), bin.begin(), bin.end());

    std::error_code error;
    std::filesystem::create_directories(file.parent_path(), error);
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char *>(glb.data()), static_cast<std::streamsize>(glb.size()));
    if (!out) return "Cannot write " + file.string() + ".";
    return {};
}

}  // namespace oceancrab
