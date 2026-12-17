#include "spongebob_cut_levels.hpp"

#include "spongebob_level.hpp"
#include "spongebob_music.hpp"
#include "spongebob_subtitles.hpp"
#include "spongebob_pkg.hpp"
#include "../launcher/models.hpp"

#include <algorithm>
#include <atomic>
#include <array>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <unordered_map>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace spongebob {
namespace {

constexpr const char *kStartSpawn = "sb_spawn01";

// Collision meshes the cut levels' objects name but no package has; a shipped
// one of about the same shape stands in. Approximations, found by loading each.
struct MissingFile {
    const char *level;
    const char *name;
    const char *from_package;
    const char *from_name;
};
constexpr std::array kMissingFiles{
    MissingFile{"st01", "col_plat_4x4_1m.cmh", "sl06", "col_plat_mtl_4x4.cmh"},
    MissingFile{"level1", "col_plat_4x4_1m.cmh", "sl06", "col_plat_mtl_4x4.cmh"},
};

// The cut levels have no "sb_spawn01" spawn point. Instead an older SpongeBob
// stands in the level as an object ("sb01_001.ent", class SBGameType), and the
// new player code finds that one and never makes the real player (the session's
// player stays null: crash in sub_0880CEBC). In the copy of the level it becomes
// a SpawnPoint named sb_spawn01 at the same place.
// An .ent: 2 words, position, rotation (radians), scale, class[0x20], name[0x20]...
struct CutSpawn {
    const char *level;
    float x, y, z, yaw;
};
constexpr std::array kCutSpawns{
    CutSpawn{"st01", -0.24f, -1.95f, 14.93f, 0.0f},    CutSpawn{"level1", -0.24f, -1.95f, 14.93f, 0.0f},
    CutSpawn{"dkf1", -163.86f, 217.33f, -50.74f, 0.0f}, CutSpawn{"level2", -163.86f, 217.33f, -50.74f, 0.0f},
    CutSpawn{"dbb1", 72.7f, 2.74f, -1.72f, -1.57f},    CutSpawn{"level3", 72.7f, 2.74f, -1.72f, -1.57f},
};
constexpr const char *kOldPlayerEntity = "sb01_001.ent";

std::string spawn_point_entity(const CutSpawn &spawn) {
    std::string ent;
    put_le32(ent, 0u);
    put_le32(ent, 0u);
    for (const float value : {spawn.x, spawn.y, spawn.z, 0.0f, spawn.yaw, 0.0f, 1.0f, 1.0f, 1.0f}) put_float(ent, value);
    for (const std::string text : {std::string("SpawnPoint"), std::string(kStartSpawn)}) {
        std::string field = text;
        field.resize(0x20u, '\0');
        ent += field;
    }
    ent.resize(212u, '\0');
    return ent;
}

// --- world collision -------------------------------------------------------

struct Vec3 {
    float v[3];
};
struct Triangle {
    std::uint16_t index[3];
};
struct Box {
    float lo[3], hi[3];
};

// The old collision: "<level>_scene.cms" places "col_*.cmh" meshes.
//   .cms: u32 version (big-endian 1), name[0x10], u32 count, then 0xD8-byte
//   records: 1, 0, float position[3], 0x38 zero bytes (no mesh is rotated),
//   name[0x20], file[0x20], float box min[3], max[3] (world), zeros.
//   .cmh: 0x1C zero bytes, 8, index count, vertex count, zeros to 0x68, float
//   vertex[3] (local: the world one is vertex + position), u32 index (3 a face).
// Faces keep the octree's winding (floors face +y with v0 -> v1 -> v2).
bool old_collision(const std::vector<PkgFile> &files, std::vector<Vec3> &vertices, std::vector<Triangle> &triangles) {
    const auto find = [&](const std::string &name) -> std::optional<std::string> {
        for (const PkgFile &file : files)
            if (file.name == name) return pkg_unpack(file);
        return std::nullopt;
    };
    std::optional<std::string> cms;
    for (const PkgFile &file : files)
        if (file.name.ends_with("_scene.cms")) cms = pkg_unpack(file);
    if (!cms || cms->size() < 0x18u) return false;
    const std::uint32_t count = get_le32(*cms, 0x14u);
    if (cms->size() < 0x18u + static_cast<std::size_t>(count) * 0xD8u) return false;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::size_t record = 0x18u + static_cast<std::size_t>(i) * 0xD8u;
        const std::string file(cms->c_str() + record + 0x6Cu, ::strnlen(cms->c_str() + record + 0x6Cu, 0x20u));
        const std::optional<std::string> cmh = find(file);
        if (!cmh || cmh->size() < 0x68u) {
            std::cerr << "[level] collision mesh " << file << " is missing\n";
            continue;
        }
        const std::uint32_t indices = get_le32(*cmh, 0x20u), mesh_vertices = get_le32(*cmh, 0x24u);
        if (cmh->size() != 0x68u + mesh_vertices * 12u + indices * 4u || indices % 3u != 0u ||
            vertices.size() + mesh_vertices > 0xFFFFu) {
            std::cerr << "[level] collision mesh " << file << " is not as expected\n";
            continue;
        }
        const std::size_t base = vertices.size();
        for (std::uint32_t v = 0u; v < mesh_vertices; ++v) {
            Vec3 vertex{};
            for (int a = 0; a < 3; ++a)
                vertex.v[a] = get_float(*cmh, 0x68u + v * 12u + static_cast<std::uint32_t>(a) * 4u) +
                              get_float(*cms, record + 8u + static_cast<std::size_t>(a) * 4u);
            vertices.push_back(vertex);
        }
        const std::size_t first_index = 0x68u + mesh_vertices * 12u;
        for (std::uint32_t t = 0u; t < indices; t += 3u) {
            Triangle triangle{};
            bool ok = true;
            for (std::uint32_t k = 0u; k < 3u; ++k) {
                const std::uint32_t index = get_le32(*cmh, first_index + (t + k) * 4u);
                ok = ok && index < mesh_vertices;
                triangle.index[k] = static_cast<std::uint16_t>(base + index);
            }
            if (ok) triangles.push_back(triangle);
        }
    }
    return !triangles.empty() && triangles.size() <= 0xFFFFu;
}

// The final game's collision: "<level>.ocd" is the vertices (float[3] each) and
// "<level>.ocs" the octree over the triangles (CSPPhysicsMgr::LoadCollisionScene),
// checked against hub.ocs and sl01.ocs:
//   header 0x44: 0, tag 0x9A2B5F66, nodes, 0, 0, vertices, 0, references,
//   triangles, zeros;
//   nodes of 0x30 in depth-first order: u16 first reference, u8 leaf, u8 octant
//   in the parent (bit 0 +x, bit 1 +y, bit 2 +z), u16 references, u16 parent,
//   u16 children[8] (0xFFFF none), float min[3], max[3]; a cube at the root,
//   halved at each level, only the octants that hold triangles; references only
//   in the leaves (at most 25 in the game's);
//   triangles of 8: u16 0xFACE, u16 vertex[3];
//   references: u16 triangle, a leaf's in a row.
// The scenery as collision. The old collision ("col_*.cmh") leaves out most of a
// cut level, the ground included, so every piece of its scene (.bms: 0xB4-byte
// records from 0x18, position @8, mesh @0x6C, world box @0x8C; pieces are only
// moved) adds its triangles, sky domes left out. World triangles, 9 floats each.
struct WorldTriangle {
    float p[3][3];
};
struct WorldPiece {
    std::vector<WorldTriangle> triangles;
    float extent{};  // its longest side
    bool solid{};    // a box standing in for it: its sides are walls too
    float floor{};   // the area of what faces up or down: what there is to stand on
    Box box{};       // from its vertices (some scenes, dbb1's, keep no box)
};

// A box's twelve triangles, for a small piece too detailed to keep (a clump of coral: thousands of triangles).
std::vector<WorldTriangle> box_triangles(const float lo[3], const float hi[3]) {
    const auto corner = [&](int i, float out[3]) {
        out[0] = (i & 1) != 0 ? hi[0] : lo[0];
        out[1] = (i & 2) != 0 ? hi[1] : lo[1];
        out[2] = (i & 4) != 0 ? hi[2] : lo[2];
    };
    static constexpr int kFaces[6][4] = {{0, 1, 3, 2}, {4, 6, 7, 5}, {0, 4, 5, 1}, {2, 3, 7, 6}, {0, 2, 6, 4}, {1, 5, 7, 3}};
    std::vector<WorldTriangle> out;
    for (const auto &face : kFaces) {
        const int order[2][3] = {{face[0], face[1], face[2]}, {face[0], face[2], face[3]}};
        for (const auto &t : order) {
            WorldTriangle triangle{};
            for (int c = 0; c < 3; ++c) corner(t[c], triangle.p[c]);
            out.push_back(triangle);
        }
    }
    return out;
}

std::string lower_name(std::string name) {
    std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
    return name;
}

// The meshes the level's *_scene.bms places (lower case): the scenery.
std::set<std::string> scene_mesh_names(const std::vector<PkgFile> &files) {
    std::set<std::string> names;
    const auto scene_file = std::find_if(files.begin(), files.end(),
                                         [](const PkgFile &entry) { return entry.name.ends_with("_scene.bms"); });
    if (scene_file == files.end()) return names;
    const std::optional<std::string> scene = pkg_unpack(*scene_file);
    if (!scene || scene->size() < 0x18u) return names;
    const std::uint32_t count = get_le32(*scene, 0x14u);
    if (0x18u + static_cast<std::size_t>(count) * 0xB4u > scene->size()) return names;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const char *mesh = scene->c_str() + 0x18u + static_cast<std::size_t>(i) * 0xB4u + 0x6Cu;
        if (*mesh != '\0') names.insert(lower_name(std::string(mesh, ::strnlen(mesh, 0x20u))));
    }
    return names;
}

// The shipped levels split their files in two packages: <level>_bms.pkg (the scene, its meshes
// and textures, the world collision), which the engine builds the scene from and removes, then
// <level>.pkg (entities, their meshes and textures). The cut levels keep everything in one; both
// of ours used to carry all of it, and the scene meshes the engine loaded twice it never freed:
// st01 left 2.6 MB behind for good, enough for the next level to run out of memory.
bool scenery_file(const std::set<std::string> &scene_meshes, const std::string &name) {
    const std::string lower = lower_name(name);
    return lower.ends_with(".rtf") || lower.ends_with(".bms") || scene_meshes.contains(lower);
}

// The scene meshes nothing else names (no entity places them): the level package goes without.
std::set<std::string> scene_only_meshes(const std::vector<PkgFile> &files, std::set<std::string> meshes) {
    for (const PkgFile &file : files) {
        const std::string lower = lower_name(file.name);
        if (lower.ends_with(".bms") || lower.ends_with(".msh") || lower.ends_with(".rtf")) continue;
        const std::optional<std::string> bytes = pkg_unpack(file);
        if (!bytes) continue;
        const std::string text = lower_name(*bytes);
        std::erase_if(meshes, [&](const std::string &mesh) {
            const std::string stem = mesh.substr(0u, mesh.rfind('.'));
            return text.find(stem) != std::string::npos;
        });
    }
    return meshes;
}

std::vector<WorldPiece> scenery_triangles(const std::vector<PkgFile> &files) {
    std::vector<WorldPiece> out;
    std::map<std::string, const PkgFile *> by_name;
    for (const PkgFile &file : files) {
        std::string name = file.name;
        std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return std::tolower(c); });
        by_name[name] = &file;
    }
    const auto scene_file = std::find_if(files.begin(), files.end(),
                                         [](const PkgFile &entry) { return entry.name.ends_with("_scene.bms"); });
    if (scene_file == files.end()) return out;
    const std::optional<std::string> scene = pkg_unpack(*scene_file);
    if (!scene || scene->size() < 0x18u) return out;
    std::uint32_t count = get_le32(*scene, 0x14u);
    if (0x18u + static_cast<std::size_t>(count) * 0xB4u > scene->size()) return out;
    struct Piece {
        std::string mesh;
        float position[3];
    };
    std::vector<Piece> pieces;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::size_t at = 0x18u + static_cast<std::size_t>(i) * 0xB4u;
        Piece piece{};
        piece.mesh.assign(scene->c_str() + at + 0x6Cu, ::strnlen(scene->c_str() + at + 0x6Cu, 0x20u));
        std::transform(piece.mesh.begin(), piece.mesh.end(), piece.mesh.begin(),
                       [](unsigned char c) { return std::tolower(c); });
        for (int a = 0; a < 3; ++a) {
            piece.position[a] = get_float(*scene, at + 8u + static_cast<std::size_t>(a) * 4u);
        }
        pieces.push_back(std::move(piece));
    }
    std::map<std::string, std::optional<oceancrab::Model>> meshes;
    for (std::size_t i = 0u; i < pieces.size(); ++i) {
        const Piece &piece = pieces[i];
        if (piece.mesh.empty()) continue;
        auto [slot, fresh] = meshes.try_emplace(piece.mesh);
        if (fresh) {
            const auto file = by_name.find(piece.mesh);
            const std::optional<std::string> bytes = file != by_name.end() ? pkg_unpack(*file->second) : std::nullopt;
            std::string ignored;
            if (bytes) slot->second = oceancrab::decode_model(*bytes, ignored);
            if (slot->second && slot->second->skinned) slot->second.reset();  // nothing in a scene moves
        }
        if (!slot->second) continue;
        const oceancrab::Model &model = *slot->second;
        WorldPiece world;
        float lo[3]{1e30f, 1e30f, 1e30f}, hi[3]{-1e30f, -1e30f, -1e30f};
        for (const oceancrab::Model::Strip &strip : model.strips)
            for (std::uint32_t k = 2u; k < strip.count; ++k) {
                WorldTriangle triangle{};
                for (std::uint32_t c = 0u; c < 3u; ++c) {
                    const oceancrab::Model::Vertex &v = model.vertices[strip.first + k - 2u + c];
                    triangle.p[c][0] = v.x + piece.position[0];
                    triangle.p[c][1] = v.y + piece.position[1];
                    triangle.p[c][2] = v.z + piece.position[2];
                    for (int a = 0; a < 3; ++a)
                        lo[a] = std::min(lo[a], triangle.p[c][a]), hi[a] = std::max(hi[a], triangle.p[c][a]);
                }
                world.triangles.push_back(triangle);
            }
        if (world.triangles.empty()) continue;
        world.extent = std::max({hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2]});
        for (int a = 0; a < 3; ++a) world.box.lo[a] = lo[a], world.box.hi[a] = hi[a];
        for (const WorldTriangle &t : world.triangles) {
            const float e1[3]{t.p[1][0] - t.p[0][0], t.p[1][1] - t.p[0][1], t.p[1][2] - t.p[0][2]};
            const float e2[3]{t.p[2][0] - t.p[0][0], t.p[2][1] - t.p[0][1], t.p[2][2] - t.p[0][2]};
            const float ny = e1[2] * e2[0] - e1[0] * e2[2];
            const float nx = e1[1] * e2[2] - e1[2] * e2[1], nz = e1[0] * e2[1] - e1[1] * e2[0];
            const float length = std::sqrt(nx * nx + ny * ny + nz * nz);
            if (length > 0.0f && std::fabs(ny) > 0.35f * length) world.floor += 0.5f * length;
        }
        if (world.extent < 20.0f && world.triangles.size() > 1500u) {
            world.triangles = box_triangles(lo, hi);
            world.solid = true;
        }
        out.push_back(std::move(world));
    }
    // No sky domes: tall and round, holding the centre of at least half of the other pieces.
    std::vector<bool> dome(out.size(), false);
    for (std::size_t i = 0u; i < out.size(); ++i) {
        const Box &box = out[i].box;
        const float wide = std::max(box.hi[0] - box.lo[0], box.hi[2] - box.lo[2]), tall = box.hi[1] - box.lo[1];
        if (out.size() < 4u || wide <= 0.0f || tall < wide * 0.4f) continue;
        std::size_t inside = 0u;
        for (std::size_t j = 0u; j < out.size(); ++j) {
            if (j == i) continue;
            bool in = true;
            for (int a = 0; a < 3; ++a) {
                const float centre = (out[j].box.lo[a] + out[j].box.hi[a]) * 0.5f;
                in = in && centre >= box.lo[a] && centre <= box.hi[a];
            }
            inside += in ? 1u : 0u;
        }
        dome[i] = inside * 2u >= out.size() - 1u;
    }
    std::vector<WorldPiece> kept;
    for (std::size_t i = 0u; i < out.size(); ++i)
        if (!dome[i]) kept.push_back(std::move(out[i]));
    return kept;
}

// Into the octree's form, vertices `cell` apart merged (the scenery is far
// denser than collision needs). Floors and slopes face up (cross(v1 - v0,
// v2 - v0).y > 0, as in the shipped .ocs files); walls get both faces, as the
// strips' winding says nothing of which side is outside. False when the
// result has more than the format's 65535 vertices or triangles.
bool merge_collision(const std::vector<WorldPiece> &pieces, float detail, float min_floor,
                     std::vector<Vec3> &vertices, std::vector<Triangle> &triangles) {
    struct Key {
        std::int32_t x, y, z;
        bool operator==(const Key &o) const { return x == o.x && y == o.y && z == o.z; }
    };
    struct KeyHash {
        std::size_t operator()(const Key &k) const {
            return (static_cast<std::size_t>(k.x) * 73856093u) ^ (static_cast<std::size_t>(k.y) * 19349663u) ^
                   (static_cast<std::size_t>(k.z) * 83492791u);
        }
    };
    std::unordered_map<Key, std::uint32_t, KeyHash> index;
    std::vector<std::array<double, 4>> sums;  // the merged vertices' average
    std::set<std::array<std::uint32_t, 3>> seen;
    std::vector<std::array<std::uint32_t, 3>> faces;
    std::vector<bool> face_solid;
    for (const WorldPiece &piece : pieces) {
      if (piece.floor < min_floor && !piece.solid) continue;
      // Each piece on a grid of its own, `detail` cells along its longest side (at least 0.3 apart):
      // a big slope keeps its shape, a small rock becomes a few faces.
      index.clear();
      const float cell = std::max(0.3f, piece.extent / detail);
      for (const WorldTriangle &triangle : piece.triangles) {
        std::array<std::uint32_t, 3> face{};
        for (int c = 0; c < 3; ++c) {
            const Key key{static_cast<std::int32_t>(std::floor(triangle.p[c][0] / cell)),
                          static_cast<std::int32_t>(std::floor(triangle.p[c][1] / cell)),
                          static_cast<std::int32_t>(std::floor(triangle.p[c][2] / cell))};
            auto [it, fresh] = index.try_emplace(key, static_cast<std::uint32_t>(sums.size()));
            if (fresh) sums.push_back({0.0, 0.0, 0.0, 0.0});
            auto &sum = sums[it->second];
            for (int a = 0; a < 3; ++a) sum[a] += triangle.p[c][a];
            sum[3] += 1.0;
            face[c] = it->second;
        }
        if (face[0] == face[1] || face[1] == face[2] || face[0] == face[2]) continue;
        faces.push_back(face);
        face_solid.push_back(piece.solid);
      }
    }
    std::vector<Vec3> merged(sums.size());
    for (std::size_t i = 0u; i < sums.size(); ++i)
        for (int a = 0; a < 3; ++a) merged[i].v[a] = static_cast<float>(sums[i][a] / sums[i][3]);
    std::vector<std::uint32_t> remap(merged.size(), 0xFFFFFFFFu);
    const auto vertex = [&](std::uint32_t i) {
        if (remap[i] == 0xFFFFFFFFu) {
            remap[i] = static_cast<std::uint32_t>(vertices.size());
            vertices.push_back(merged[i]);
        }
        return remap[i];
    };
    const auto emit = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c) {
        // The same three corners once per winding: turned to start at the smallest, the order is kept.
        std::array<std::uint32_t, 3> key{a, b, c};
        while (key[0] > key[1] || key[0] > key[2]) key = {key[1], key[2], key[0]};
        if (!seen.insert(key).second) return;
        const std::uint32_t i = vertex(a), j = vertex(b), k = vertex(c);
        if (i > 0xFFFFu || j > 0xFFFFu || k > 0xFFFFu) return;
        triangles.push_back(Triangle{{static_cast<std::uint16_t>(i), static_cast<std::uint16_t>(j),
                                      static_cast<std::uint16_t>(k)}});
    };
    for (std::size_t f = 0u; f < faces.size(); ++f) {
        const auto &face = faces[f];
        const float *p0 = merged[face[0]].v, *p1 = merged[face[1]].v, *p2 = merged[face[2]].v;
        const float e1[3]{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const float e2[3]{p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const float n[3]{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
        const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
        if (length < 1e-6f) continue;
        // What to stand on, facing up whichever way the strip wound it (the old collision has the walls).
        const float up = n[1] / length;
        if (up > 0.35f) {
            emit(face[0], face[1], face[2]);
        } else if (up < -0.35f) {
            emit(face[0], face[2], face[1]);
        } else if (face_solid[f]) {
            emit(face[0], face[1], face[2]);
            emit(face[0], face[2], face[1]);
        }
    }
    return vertices.size() <= 0xFFFFu && triangles.size() <= 0xFFFFu;
}

class OctreeBuilder {
public:
    OctreeBuilder(const std::vector<Vec3> &vertices, const std::vector<Triangle> &triangles)
        : vertices_(vertices), triangles_(triangles) {
        for (const Triangle &triangle : triangles) {
            Box box{};
            for (int a = 0; a < 3; ++a) {
                box.lo[a] = box.hi[a] = vertices[triangle.index[0]].v[a];
                for (int k = 1; k < 3; ++k) {
                    box.lo[a] = std::min(box.lo[a], vertices[triangle.index[k]].v[a]);
                    box.hi[a] = std::max(box.hi[a], vertices[triangle.index[k]].v[a]);
                }
            }
            boxes_.push_back(box);
        }
    }

    // False when the tree would not fit the format's 16-bit fields.
    bool build(std::string &ocs, std::string &ocd) {
        Box root{};
        float size = 0.0f;
        for (int a = 0; a < 3; ++a) {
            root.lo[a] = root.hi[a] = vertices_[0].v[a];
            for (const Vec3 &vertex : vertices_) {
                root.lo[a] = std::min(root.lo[a], vertex.v[a]);
                root.hi[a] = std::max(root.hi[a], vertex.v[a]);
            }
            size = std::max(size, root.hi[a] - root.lo[a]);
        }
        size += 0.02f;
        for (int a = 0; a < 3; ++a) {
            root.lo[a] -= 0.01f;
            root.hi[a] = root.lo[a] + size;
        }
        std::vector<std::uint16_t> all(triangles_.size());
        for (std::size_t i = 0; i < all.size(); ++i) all[i] = static_cast<std::uint16_t>(i);
        add(root, all, 0, 0u, 0u);
        if (nodes_.size() > 0xFFFFu || references_.size() > 0xFFFFu) return false;

        ocs.clear();
        for (const std::uint32_t value : {0u, 0x9A2B5F66u, static_cast<std::uint32_t>(nodes_.size()), 0u, 0u,
                                          static_cast<std::uint32_t>(vertices_.size()), 0u,
                                          static_cast<std::uint32_t>(references_.size()),
                                          static_cast<std::uint32_t>(triangles_.size())})
            put_le32(ocs, value);
        ocs.resize(0x44u, '\0');
        for (const Node &node : nodes_) {
            put_le16(ocs, node.first);
            ocs.push_back(static_cast<char>(node.leaf ? 1 : 0));
            ocs.push_back(static_cast<char>(node.octant));
            put_le16(ocs, node.count);
            put_le16(ocs, node.parent);
            for (const std::uint16_t child : node.children) put_le16(ocs, child);
            for (int a = 0; a < 3; ++a) put_float(ocs, node.box.lo[a]);
            for (int a = 0; a < 3; ++a) put_float(ocs, node.box.hi[a]);
        }
        for (const Triangle &triangle : triangles_) {
            put_le16(ocs, 0xFACEu);
            for (const std::uint16_t index : triangle.index) put_le16(ocs, index);
        }
        for (const std::uint16_t reference : references_) put_le16(ocs, reference);
        ocd.clear();
        for (const Vec3 &vertex : vertices_)
            for (const float value : vertex.v) put_float(ocd, value);
        return true;
    }

    [[nodiscard]] std::size_t nodes() const { return nodes_.size(); }
    [[nodiscard]] std::size_t references() const { return references_.size(); }

private:
    static constexpr std::size_t kLeafTriangles = 24u;
    static constexpr int kMaxDepth = 10;
    static constexpr float kMinCell = 1.0f;  // a smaller one cannot part what is left: it only repeats references

    struct Node {
        std::uint16_t first = 0u, count = 0u, parent = 0u;
        bool leaf = false;
        std::uint8_t octant = 0u;
        std::array<std::uint16_t, 8> children{};
        Box box{};
    };

    static bool touches(const Box &a, const Box &b) {
        for (int i = 0; i < 3; ++i)
            if (a.hi[i] < b.lo[i] || a.lo[i] > b.hi[i]) return false;
        return true;
    }

    // Whether the triangle itself reaches into `box` (separating axes, Akenine-Moller), a little
    // grown so that one lying on a face counts on both sides. Its bounding box alone would put a
    // long slope in every leaf under it.
    bool triangle_touches(std::uint16_t triangle, const Box &box) const {
        if (!touches(boxes_[triangle], box)) return false;
        float centre[3], half[3], v[3][3];
        for (int a = 0; a < 3; ++a) {
            centre[a] = (box.lo[a] + box.hi[a]) * 0.5f;
            half[a] = (box.hi[a] - box.lo[a]) * 0.5f + 1e-3f;
        }
        for (int k = 0; k < 3; ++k)
            for (int a = 0; a < 3; ++a) v[k][a] = vertices_[triangles_[triangle].index[k]].v[a] - centre[a];
        const float edges[3][3]{{v[1][0] - v[0][0], v[1][1] - v[0][1], v[1][2] - v[0][2]},
                                {v[2][0] - v[1][0], v[2][1] - v[1][1], v[2][2] - v[1][2]},
                                {v[0][0] - v[2][0], v[0][1] - v[2][1], v[0][2] - v[2][2]}};
        const auto separated = [&](const float axis[3]) {
            float lo = 1e30f, hi = -1e30f;
            for (int k = 0; k < 3; ++k) {
                const float d = v[k][0] * axis[0] + v[k][1] * axis[1] + v[k][2] * axis[2];
                lo = std::min(lo, d), hi = std::max(hi, d);
            }
            const float r = half[0] * std::fabs(axis[0]) + half[1] * std::fabs(axis[1]) + half[2] * std::fabs(axis[2]);
            return lo > r || hi < -r;
        };
        for (const auto &e : edges)
            for (int a = 0; a < 3; ++a) {
                float axis[3]{0.0f, 0.0f, 0.0f}, unit[3]{0.0f, 0.0f, 0.0f};
                unit[a] = 1.0f;
                axis[0] = unit[1] * e[2] - unit[2] * e[1];
                axis[1] = unit[2] * e[0] - unit[0] * e[2];
                axis[2] = unit[0] * e[1] - unit[1] * e[0];
                if (separated(axis)) return false;
            }
        const float normal[3]{edges[0][1] * edges[1][2] - edges[0][2] * edges[1][1],
                              edges[0][2] * edges[1][0] - edges[0][0] * edges[1][2],
                              edges[0][0] * edges[1][1] - edges[0][1] * edges[1][0]};
        return !separated(normal);
    }

    std::size_t add(const Box &box, const std::vector<std::uint16_t> &inside, int depth, std::size_t parent,
                    std::uint8_t octant) {
        const std::size_t index = nodes_.size();
        nodes_.push_back(Node{});
        nodes_[index].box = box;
        nodes_[index].parent = static_cast<std::uint16_t>(parent);
        nodes_[index].octant = octant;
        nodes_[index].children.fill(0xFFFFu);
        if (inside.size() <= kLeafTriangles || depth >= kMaxDepth || box.hi[0] - box.lo[0] < kMinCell) {
            nodes_[index].leaf = true;
            nodes_[index].first = static_cast<std::uint16_t>(references_.size());
            nodes_[index].count = static_cast<std::uint16_t>(inside.size());
            references_.insert(references_.end(), inside.begin(), inside.end());
            return index;
        }
        for (std::uint8_t child = 0u; child < 8u; ++child) {
            Box part{};
            for (int a = 0; a < 3; ++a) {
                const float middle = (box.lo[a] + box.hi[a]) * 0.5f;
                const bool upper = ((child >> a) & 1u) != 0u;
                part.lo[a] = upper ? middle : box.lo[a];
                part.hi[a] = upper ? box.hi[a] : middle;
            }
            std::vector<std::uint16_t> held;
            for (const std::uint16_t triangle : inside)
                if (triangle_touches(triangle, part)) held.push_back(triangle);
            if (held.empty()) continue;
            const std::size_t made = add(part, held, depth + 1, index, child);
            nodes_[index].children[child] = static_cast<std::uint16_t>(made);
        }
        return index;
    }

    const std::vector<Vec3> &vertices_;
    const std::vector<Triangle> &triangles_;
    std::vector<Box> boxes_;
    std::vector<Node> nodes_;
    std::vector<std::uint16_t> references_;
};

// An octree with no triangles (one empty leaf, one vertex), for a level whose
// old collision cannot be read: it loads, but nothing stops SpongeBob falling.
void empty_octree(std::string &ocs, std::string &ocd) {
    ocs.clear();
    for (const std::uint32_t value : {0u, 0x9A2B5F66u, 1u, 0u, 0u, 1u, 0u, 0u, 0u}) put_le32(ocs, value);
    ocs.resize(0x44u, '\0');
    put_le16(ocs, 0u);
    ocs.push_back('\1');  // a leaf
    ocs.push_back('\0');
    put_le16(ocs, 0u);
    put_le16(ocs, 0u);
    ocs.append(16u, '\xFF');
    ocs.append(24u, '\0');
    ocd.assign(12u, '\0');
}

// --- files -------------------------------------------------------------------

std::filesystem::path cache_folder() {
    std::error_code error;
    return std::filesystem::temp_directory_path(error) / "oceancrab-cut-levels";
}

std::filesystem::path write_file(const std::string &file_name, const std::string &contents) {
    std::error_code error;
    const std::filesystem::path path = cache_folder() / file_name;
    std::filesystem::create_directories(path.parent_path(), error);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    if (!out) {
        std::cerr << "[level] could not write " << path.string() << "\n";
        return {};
    }
    return path;
}

std::string scenery_package(const std::string &code, std::vector<PkgFile> files) {
    const auto scene = std::find_if(files.begin(), files.end(),
                                    [](const PkgFile &entry) { return entry.name.ends_with("_scene.bms"); });
    if (scene == files.end()) {
        std::cerr << "[level] " << code << ".pkg has no *_scene.bms: the cut level cannot load\n";
        return {};
    }
    PkgFile bms = *scene;
    bms.name = code + ".bms";

    std::vector<Vec3> old_vertices;
    std::vector<Triangle> old_triangles;
    std::string ocs, ocd;
    const bool has_old = old_collision(files, old_vertices, old_triangles);
    // The old collision, then the scenery merged ever more coarsely until the octree fits its 16-bit fields.
    // PSPRECOMP_CUT_COLLISION_OLD=1: only the collision the level shipped with (to compare).
    const std::vector<WorldPiece> scenery =
        std::getenv("PSPRECOMP_CUT_COLLISION_OLD") != nullptr ? std::vector<WorldPiece>{} : scenery_triangles(files);
    std::size_t scenery_count = 0u;
    for (const WorldPiece &piece : scenery) scenery_count += piece.triangles.size();
    // First the least there is to stand on goes (leaves, plants), then detail.
    const float detail = 48.0f;
    for (float min_floor = 0.0f; !scenery.empty() && min_floor < 400.0f && ocs.empty();
         min_floor = min_floor == 0.0f ? 0.5f : min_floor * 1.5f) {
        const float cell = min_floor;
        std::vector<Vec3> vertices = has_old ? old_vertices : std::vector<Vec3>{};
        std::vector<Triangle> triangles = has_old ? old_triangles : std::vector<Triangle>{};
        const bool merged = merge_collision(scenery, detail, min_floor, vertices, triangles);
        if (std::getenv("PSPRECOMP_CUT_COLLISION_LOG") != nullptr)
            std::cerr << "[level] " << code << " collision try: floor at least " << cell << ", " << triangles.size()
                      << " triangles, " << vertices.size() << " vertices" << (merged ? "" : " (too many)") << "\n";
        if (!merged || triangles.size() > 24000u) continue;
        OctreeBuilder octree(vertices, triangles);
        if (octree.build(ocs, ocd))
            std::cerr << "[level] " << code << " collision: " << triangles.size() << " triangles ("
                      << old_triangles.size() << " old, the rest from " << scenery_count
                      << " of the scenery's: pieces with at least " << cell << " to stand on), " << vertices.size()
                      << " vertices, octree of " << octree.nodes() << " nodes and " << octree.references()
                      << " references\n";
        else {
            if (std::getenv("PSPRECOMP_CUT_COLLISION_LOG") != nullptr)
                std::cerr << "[level] " << code << " collision try: octree of " << octree.nodes() << " nodes, "
                          << octree.references() << " references does not fit\n";
            ocs.clear();
        }
    }
    if (ocs.empty() && has_old) {
        OctreeBuilder octree(old_vertices, old_triangles);
        if (octree.build(ocs, ocd))
            std::cerr << "[level] " << code << " collision: only the old one, " << old_triangles.size()
                      << " triangles\n";
        else
            ocs.clear();
    }
    if (ocs.empty()) {
        std::cerr << "[level] " << code << ": no world collision (the old one could not be read)\n";
        empty_octree(ocs, ocd);
    }
    // Everything the level has: the .bms names meshes and textures that the
    // shipped levels keep in the _bms package, and this one in its own.
    const std::set<std::string> scene_meshes = scene_mesh_names(files);
    std::vector<PkgFile> scenery_files;
    for (PkgFile &file : files)
        if (scenery_file(scene_meshes, file.name) && !file.name.ends_with("_scene.bms")) scenery_files.push_back(std::move(file));
    scenery_files.push_back(std::move(bms));
    scenery_files.push_back(pkg_pack(code + ".ocs", ocs));
    scenery_files.push_back(pkg_pack(code + ".ocd", ocd));
    return pkg_build(std::move(scenery_files));
}

std::string level_package(const psprecomp::Runtime &rt, const std::string &folder, const std::string &code,
                          std::vector<PkgFile> files) {
    // The scene's own meshes (and the scene) stay out of this one; textures stay in both.
    const std::set<std::string> scene_only = scene_only_meshes(files, scene_mesh_names(files));
    const std::size_t before = files.size();
    std::erase_if(files, [&](const PkgFile &file) {
        const std::string lower = lower_name(file.name);
        return lower.ends_with(".bms") || scene_only.contains(lower);
    });
    std::cerr << "[level] " << code << ".pkg without the " << before - files.size() << " scene files\n";
    // The engine reads <level>.mnf; level1-3 are other builds of st01, dkf1 and dbb1 and keep theirs (dkf1.mnf).
    const std::string manifest = code + ".mnf";
    if (std::none_of(files.begin(), files.end(), [&](const PkgFile &file) { return lower_name(file.name) == manifest; }))
        for (PkgFile &file : files)
            if (lower_name(file.name).ends_with(".mnf")) {
                std::cerr << "[level] " << file.name << " becomes " << manifest << "\n";
                file.name = manifest;
                break;
            }
    // The cut levels' manifest still names the scene (st01.mnf: st01_scene.bms), so the level
    // package loaded it a second time; the shipped manifests name entities only.
    for (PkgFile &file : files) {
        if (!lower_name(file.name).ends_with(".mnf")) continue;
        const std::optional<std::string> text = pkg_unpack(file);
        if (!text) continue;
        std::string out;
        std::size_t at = 0u;
        while (at < text->size()) {
            std::size_t end = text->find('\n', at);
            if (end == std::string::npos) end = text->size(); else ++end;
            std::string line = text->substr(at, end - at);
            std::string bare = lower_name(line);
            while (!bare.empty() && (bare.back() == '\n' || bare.back() == '\r' || bare.back() == ' ')) bare.pop_back();
            if (!bare.empty() && bare.front() != '#' && bare.ends_with(".bms")) line = "#" + line;
            out += line;
            at = end;
        }
        file = pkg_pack(file.name, out);
    }
    for (const CutSpawn &spawn : kCutSpawns) {
        if (code != spawn.level) continue;
        for (PkgFile &entry : files)
            if (entry.name == kOldPlayerEntity) entry = pkg_pack(entry.name, spawn_point_entity(spawn));
    }
    for (const MissingFile &missing : kMissingFiles) {
        if (code != missing.level) continue;
        for (PkgFile entry : pkg_read(rt.translate_path(folder + missing.from_package + ".pkg"))) {
            if (entry.name != missing.from_name) continue;
            entry.name = missing.name;
            files.push_back(std::move(entry));
            std::cerr << "[level] " << missing.name << " is missing: " << missing.from_package << "/"
                      << missing.from_name << " stands in\n";
            break;
        }
    }
    return pkg_build(std::move(files));
}

std::string level_script(const std::string &code) {
    return "-- " + code + " was cut from the game and has no script of its own (OceanCrab).\n"
           "function Setup()\n"
           "  Print(\"OceanCrab: cut level " + code + "\")\n"
           "end\n";
}

// "<...>/<name>" with `name` the whole last part of the path.
bool path_names(const std::string &lower_path, const std::string &name) {
    if (!lower_path.ends_with(name)) return false;
    const std::size_t before = lower_path.size() - name.size();
    return before == 0u || lower_path[before - 1u] == '/' || lower_path[before - 1u] == ':';
}


// Incoming!!'s prototype terrain (NOTES.md, 2026-12-15 (2)): warnp.pkg keeps
// test.rtf, the grey rock of the "test_terrain" scene, 1024x512 like the
// terrains the mode plays on. Each terrain is a pair: ter_<ext|int>_<h|m|p>0N.rtf
// (drawn) and .bmp (the destructible mask, magenta = empty). Both become the
// prototype's. test.rtf: u32 data size, u16 width, height, u16, u16, u8 0,
// u8 2 (565 palette), u16 1, 256 colours, then swizzled 8-bit indices
// (16-byte x 8-row blocks) stored bottom-up, as a BMP's rows are.
std::string prototype_terrain_bmp(const std::string &rtf) {
    constexpr std::uint32_t kWidth = 1024u, kHeight = 512u, kHeader = 16u, kPalette = 512u;
    if (rtf.size() != kHeader + kPalette + kWidth * kHeight || get_le32(rtf, 0u) != kWidth * kHeight) return {};
    std::string bmp = "BM";
    const std::uint32_t data_at = 14u + 40u + 1024u;
    put_le32(bmp, data_at + kWidth * kHeight);
    put_le32(bmp, 0u);
    put_le32(bmp, data_at);
    for (const std::uint32_t value : {40u, kWidth, kHeight}) put_le32(bmp, value);
    put_le16(bmp, 1u);
    put_le16(bmp, 8u);
    for (const std::uint32_t value : {0u, kWidth * kHeight, 2835u, 2835u, 256u, 0u}) put_le32(bmp, value);
    for (std::uint32_t i = 0u; i < 256u; ++i) {
        const std::uint32_t v = static_cast<std::uint8_t>(rtf[kHeader + i * 2u]) |
                                (static_cast<std::uint32_t>(static_cast<std::uint8_t>(rtf[kHeader + i * 2u + 1u])) << 8);
        const bool key = v == 0xF81Fu;  // magenta: no terrain
        bmp.push_back(static_cast<char>(key ? 255u : (v >> 11 & 31u) * 255u / 31u));  // B
        bmp.push_back(static_cast<char>(key ? 0u : (v >> 5 & 63u) * 255u / 63u));     // G
        bmp.push_back(static_cast<char>(key ? 255u : (v & 31u) * 255u / 31u));        // R
        bmp.push_back('\0');
    }
    const std::size_t pixels = bmp.size();
    bmp.resize(pixels + kWidth * kHeight);
    std::size_t from = kHeader + kPalette;
    for (std::uint32_t by = 0u; by < kHeight / 8u; ++by)
        for (std::uint32_t bx = 0u; bx < kWidth / 16u; ++bx)
            for (std::uint32_t row = 0u; row < 8u; ++row, from += 16u)
                std::memcpy(bmp.data() + pixels + (by * 8u + row) * kWidth + bx * 16u, rtf.data() + from, 16u);
    return bmp;
}

std::string prototype_incoming_package(std::vector<PkgFile> files) {
    std::optional<std::string> rtf;
    for (const PkgFile &file : files)
        if (file.name == "test.rtf") rtf = pkg_unpack(file);
    if (!rtf) return {};
    const std::string bmp = prototype_terrain_bmp(*rtf);
    if (bmp.empty()) return {};
    int replaced = 0;
    for (PkgFile &file : files) {
        if (!file.name.starts_with("ter_ext_") && !file.name.starts_with("ter_int_")) continue;
        if (file.name.ends_with(".rtf")) file = pkg_pack(file.name, *rtf);
        else if (file.name.ends_with(".bmp")) file = pkg_pack(file.name, bmp);
        else continue;
        ++replaced;
    }
    return replaced > 0 ? pkg_build(std::move(files)) : std::string{};
}

std::atomic<bool> g_incoming_prototype{[] {
    const char *value = std::getenv("PSPRECOMP_INCOMING_PROTOTYPE");
    return value != nullptr && *value == '1';
}()};

std::mutex g_beta_mutex;
std::string g_beta_level;  // set_beta_scenery

}  // namespace

std::filesystem::path cut_level_file(const psprecomp::Runtime &rt, const std::string &guest_path) {
    std::string lower = guest_path;
    for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // PSPRECOMP_FILE_OVERRIDE=<folder>: a file there with the same name (e.g. a
    // repacked warnp.pkg) is read instead of the disc's. For experiments.
    static const char *override_folder = std::getenv("PSPRECOMP_FILE_OVERRIDE");
    if (override_folder != nullptr && *override_folder != '\0') {
        std::error_code error;
        const std::filesystem::path path =
            std::filesystem::path(override_folder) / lower.substr(lower.find_last_of("/:") + 1u);
        if (std::filesystem::is_regular_file(path, error)) return path;
    }
    subtitles_file_opened(rt, guest_path);
    if (std::filesystem::path music = level_music_file(rt, guest_path); !music.empty()) return music;
    if (!lower.ends_with(".pkg") && !lower.ends_with(".lua")) return {};

    static std::mutex mutex;
    static std::vector<std::pair<std::string, std::filesystem::path>> made;  // this run's files
    const std::lock_guard lock(mutex);
    if (lower.ends_with("_bms.pkg")) {
        const std::lock_guard beta_lock(g_beta_mutex);
        if (!g_beta_level.empty()) {
            const std::string final_name = "pkg/" + g_beta_level + "_bms.pkg";
            if (path_names(lower, final_name)) {
                const std::filesystem::path beta =
                    rt.translate_path(guest_path.substr(0u, guest_path.size() - final_name.size()) + "pkg/" + g_beta_level + "bms.pkg");
                std::error_code error;
                if (std::filesystem::is_regular_file(beta, error)) {
                    std::cerr << "[level] " << g_beta_level << " with its beta scenery: " << beta.string() << "\n";
                    return beta;
                }
            } else {
                g_beta_level.clear();  // another level: back to the final sceneries
            }
        }
    }
    if (g_incoming_prototype && path_names(lower, "pkg/warnp.pkg")) {
        static std::filesystem::path prototype;
        if (prototype.empty()) {
            const std::string contents = prototype_incoming_package(pkg_read(rt.translate_path(guest_path)));
            if (!contents.empty()) prototype = write_file("warnp.pkg", contents);
            if (!prototype.empty()) std::cerr << "[minigame] Incoming!! with the prototype terrain: " << prototype.string() << "\n";
        }
        return prototype;
    }
    for (const LevelInfo &level : level_list()) {
        if (level.number != kUnusedLevel) continue;
        const std::string code = level.code;
        const std::string script = "level_" + code + ".lua", scenery = "pkg/" + code + "_bms.pkg",
                          own = "pkg/" + code + ".pkg";
        std::string name;
        for (const std::string *candidate : {&script, &scenery, &own})
            if (path_names(lower, *candidate)) name = *candidate;
        if (name.empty()) continue;

        const std::string file_name = name.substr(name.rfind('/') + 1u);
        for (const auto &[made_name, path] : made)
            if (made_name == file_name) return path;
        std::string contents;
        if (name == script) {
            contents = level_script(code);
        } else {
            const std::string folder = guest_path.substr(0u, guest_path.size() - name.size()) + "pkg/";
            std::vector<PkgFile> files = pkg_read(rt.translate_path(folder + code + ".pkg"));
            if (files.empty()) return {};
            contents = name == scenery ? scenery_package(code, std::move(files))
                                       : level_package(rt, folder, code, std::move(files));
        }
        if (contents.empty()) return {};
        const std::filesystem::path path = write_file(file_name, contents);
        if (path.empty()) return {};
        std::cerr << "[level] made " << path.string() << " for the cut level " << code << "\n";
        made.emplace_back(file_name, path);
        return path;
    }
    return {};
}

bool incoming_prototype_terrain() noexcept { return g_incoming_prototype; }
void set_incoming_prototype_terrain(bool on) noexcept { g_incoming_prototype = on; }

void set_beta_scenery(const std::string &level) {
    const std::lock_guard lock(g_beta_mutex);
    g_beta_level = level;
}

}  // namespace spongebob
