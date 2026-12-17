#pragma once
// The model viewer: every mesh (.msh) on the player's disc, with its textures
// (.rtf), drawn by a small software rasterizer (NOTES.md, 2026-12-15 (3)).
//
// .msh: u16 0x4000, u16 flags; u32 @8 vertex count; u32 @0x10 size of the
// material block (from 0x84); u16 @0x14 vertex format; floats @0x1C bounding
// box, @0x38 the scale of the positions; u32 @0x7C material count. Materials
// are named parameters ("diffuseMap" = "<texture>.rtf"). Then one 0x3C-byte
// record per material, its 4-byte "<index> FF FF FF" at 0x8C + [@0x10] +
// i * 0x3C (name[0x14] before it): u16 first vertex, u16 vertex count (skinned:
// the number of its bone batches). Skinned meshes then list every batch (24
// bytes: u16 first vertex, count, bones, material; u16 bones[8]). The vertices
// follow, drawn as one triangle strip per record (or batch):
//   format 5: float u, v; u16 colour (4444); s16 x, y, z            16 bytes
//   format 2: float u, v; u32 colour (8888); s16 x, y, z; pad       20 bytes
//   format 6: u8 weights[5]; u8 u, v (/128); pad; u16; s16 x, y, z   16 bytes
// Positions are s16 / 32768 * scale; skinned ones are the bind pose.
// .rtf: u32 data size, u16 width, height, u16 kind (low nibble 7 = 8-bit
// indices, 8 = 4-bit, 5 = 16-bit 4444), u16 0, u16 palette bytes, u16 palette
// format (1 = 565, otherwise RGBA 8888); palette, then the texels, swizzled
// in 16-byte x 8-row blocks.

#include "animation.hpp"

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace spongebob {
struct PkgFile;
}

namespace oceancrab {

struct ModelEntry {
    std::string name;                   // "sb01.msh"
    std::vector<std::string> packages;  // where it is ("sl01.pkg"...)
    bool named = true;                  // some file on the disc names it
};

// A level: its scene (.bms) and the entities its manifest (.mnf) places.
// .bms: u32 0x01000000, name[0x10] @4, u32 count @0x14, then from 0x18 one
// 0xB4-byte record per piece: u32 flags, u32, float position[3] @8, name[0x20]
// @0x4C, mesh[0x20] @0x6C, world box (float[6]) @0x8C. Pieces are only moved,
// never turned or scaled. .ent: float position[3] @8, rotation[3] @0x14 (x,
// y, z radians), scale[3] @0x20, class[0x20] @0x2C ("StdEnemyEnt"...), name
// @0x4C, mesh @0x84 (a .msh, or an .ahf whose mesh has the same name).
struct LevelEntry {
    std::string name;        // "sl01", "st01 (cut)"...
    std::string scene_pkg;   // where the .bms is
    std::string scene_file;  // "sl01.bms", "st01_scene.bms"
    std::string entity_pkg;  // where the manifest is ("" = none)
    std::string manifest;    // "sl01.mnf"
    std::uint32_t pieces{};
};

struct ModelTexture {
    int width{};
    int height{};
    std::vector<std::uint32_t> rgba;  // R in the low byte
    std::string name;                 // "sb01.rtf"
};

struct Model {
    struct Vertex {
        float x, y, z, u, v;
        std::uint32_t colour;  // RGBA, R in the low byte
    };
    struct Strip {
        std::uint32_t first, count;
        int texture;  // into textures, -1 = none
        int group = 0;  // levels: 0 scenery, 1 objects, 2 enemies, 3 the stand, 4 sky
    };
    std::vector<Vertex> vertices;
    std::vector<Strip> strips;
    std::vector<ModelTexture> textures;
    std::vector<std::string> texture_names;  // per material, "" = none
    std::vector<std::string> missing;        // textures not on the disc
    float min[3]{}, max[3]{};
    bool skinned = false;
    // Skinned: each vertex's bones (into the skeleton) and weights (/128), and,
    // when the disc has them, the skeleton (<name>.ahf) and its animations
    // (<name>.ang, from every package that has one).
    struct Skin {
        std::uint8_t bones[5];
        std::uint8_t weights[5];
    };
    std::vector<Skin> skin;
    std::optional<Skeleton> skeleton;
    std::vector<Animation> animations;
    std::string package;
    // Levels: what went in.
    std::size_t pieces = 0, objects = 0, enemies = 0, skipped = 0;
};

// Every model on the disc, found on a thread of its own.
class ModelLibrary {
public:
    ModelLibrary(std::filesystem::path pkg_folder, std::filesystem::path eboot);
    ~ModelLibrary();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // Once ready: sorted by name.
    [[nodiscard]] const std::vector<ModelEntry> &entries() const { return entries_; }
    // From one of the entry's packages (the same name can be a different model in each).
    [[nodiscard]] std::optional<Model> load(const ModelEntry &entry, std::size_t package, std::string &error) const;
    // Once ready: every scene on the disc.
    [[nodiscard]] const std::vector<LevelEntry> &levels() const { return levels_; }
    // The whole level as one model, on a stand. Slow (seconds): call it off the UI thread.
    [[nodiscard]] std::optional<Model> load_level(const LevelEntry &level, std::string &error) const;

private:
    void scan();
    void load_rig(Model &model, const std::string &stem, const std::vector<spongebob::PkgFile> &own) const;

    std::filesystem::path folder_, eboot_;
    std::vector<ModelEntry> entries_;
    std::vector<LevelEntry> levels_;
    std::map<std::string, std::vector<std::string>> meshes_;  // .msh -> packages
    std::map<std::string, std::vector<std::string>> textures_;  // .rtf -> packages
    std::map<std::string, std::vector<std::string>> rigs_;      // .ahf / .ang -> packages
    std::atomic<bool> ready_{false};
    std::atomic<bool> stop_{false};
    std::atomic<float> progress_{0.f};
    std::thread thread_;
};

std::optional<Model> decode_model(const std::string &msh, std::string &error);
std::optional<ModelTexture> decode_texture(const std::string &rtf);

struct ModelView {
    float yaw = 0.6f, pitch = 0.3f;
    float zoom = 1.f;     // 1 = the whole model
    float pan[2]{};       // in model radii
    bool textured = true;
    bool lighting = true;
    bool wireframe = false;
    unsigned hidden = 0u;  // groups (Model::Strip::group) not drawn, one bit each
    bool stand = false;    // a level: the camera looks down on it, as on a model
    float cut = 1.f;       // levels: leave out what is above this share of the height (roofs)
};
// Draws `model` into `rgba` (width x height, RGBA bytes); `posed`: its vertices
// somewhere else than where the model has them (an animation).
void render_model(const Model &model, const ModelView &view, int width, int height, std::vector<std::uint8_t> &rgba,
                  const std::vector<Model::Vertex> *posed = nullptr);
// A skinned model's vertices with its bones at `skin` (pose_skeleton).
void pose_model(const Model &model, const std::vector<Joint> &skin, std::vector<Model::Vertex> &out);

}  // namespace oceancrab
