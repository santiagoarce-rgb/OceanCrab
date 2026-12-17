#include "models.hpp"

#include "spongebob_pkg.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <set>
#include <unordered_set>

namespace oceancrab {
namespace fs = std::filesystem;
using spongebob::PkgFile;

namespace {

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

template <typename T>
bool read(const std::string &bytes, std::size_t at, T &value) {
    if (at + sizeof(T) > bytes.size()) return false;
    std::memcpy(&value, bytes.data() + at, sizeof(T));
    return true;
}

// Words of [a-z0-9_-.] (3 or more), lower case: the names a file mentions.
void collect_words(const std::string &bytes, std::unordered_set<std::string> &words) {
    std::string word;
    for (const char raw : bytes) {
        const char c = static_cast<char>(std::tolower(static_cast<unsigned char>(raw)));
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.') {
            word.push_back(c);
            continue;
        }
        if (word.size() >= 3u) words.insert(word);
        word.clear();
    }
    if (word.size() >= 3u) words.insert(word);
}

// Package names only, without reading the data.
std::vector<std::string> package_names(const fs::path &pkg) {
    std::ifstream in(pkg, std::ios::binary);
    char header[0x30];
    std::vector<std::string> names;
    if (!in.read(header, sizeof(header)) || std::memcmp(header, "pkg\0", 4) != 0) return names;
    std::uint32_t count = 0u;
    std::memcpy(&count, header + 8, 4);
    std::string table(count * 0x34u, '\0');
    if (!in.read(table.data(), static_cast<std::streamsize>(table.size()))) return names;
    for (std::uint32_t i = 0u; i < count; ++i) names.emplace_back(table.c_str() + i * 0x34u, ::strnlen(table.c_str() + i * 0x34u, 0x20u));
    return names;
}

std::optional<std::string> file_in(const fs::path &pkg, const std::string &name) {
    for (const PkgFile &file : spongebob::pkg_read(pkg))
        if (lower(file.name) == name) return spongebob::pkg_unpack(file);
    return std::nullopt;
}

std::uint32_t colour_4444(std::uint16_t v) {
    const auto c = [](std::uint32_t n) { return n * 17u; };
    return c(v & 15u) | c((v >> 4) & 15u) << 8 | c((v >> 8) & 15u) << 16 | c(v >> 12) << 24;
}
std::uint32_t colour_565(std::uint16_t v) {
    return ((v & 31u) * 255u / 31u) | ((v >> 5 & 63u) * 255u / 63u) << 8 | ((v >> 11 & 31u) * 255u / 31u) << 16 | 0xFF000000u;
}

}  // namespace

std::optional<ModelTexture> decode_texture(const std::string &rtf) {
    std::uint32_t size = 0u;
    std::uint16_t width = 0u, height = 0u, kind = 0u, palette_bytes = 0u, palette_format = 0u;
    if (!read(rtf, 0u, size) || !read(rtf, 4u, width) || !read(rtf, 6u, height) || !read(rtf, 8u, kind) ||
        !read(rtf, 12u, palette_bytes) || !read(rtf, 14u, palette_format) || width == 0u || height == 0u ||
        width > 1024u || height > 1024u)
        return std::nullopt;
    const unsigned type = kind & 0xFu;
    const unsigned bits = type == 7u ? 8u : type == 8u ? 4u : type == 5u ? 16u : 0u;
    if (bits == 0u) return std::nullopt;
    std::vector<std::uint32_t> palette;
    std::size_t at = 16u;
    if (bits <= 8u) {
        const std::size_t entry = palette_format == 1u ? 2u : 4u;
        for (std::size_t i = 0u; i + entry <= palette_bytes; i += entry) {
            if (entry == 2u) {
                std::uint16_t v = 0u;
                read(rtf, at + i, v);
                palette.push_back(colour_565(v));
            } else {
                std::uint32_t v = 0u;
                read(rtf, at + i, v);
                palette.push_back(v);
            }
        }
        at += palette_bytes;
    }
    const std::size_t pitch = width * bits / 8u;
    if (at + pitch * height > rtf.size()) return std::nullopt;
    // Swizzled: 16-byte x 8-row blocks, left to right, then down.
    std::string linear(pitch * height, '\0');
    if (pitch >= 16u) {
        std::size_t from = at;
        for (std::size_t by = 0u; by < (height + 7u) / 8u; ++by)
            for (std::size_t bx = 0u; bx < pitch / 16u; ++bx)
                for (std::size_t row = 0u; row < 8u; ++row, from += 16u) {
                    const std::size_t y = by * 8u + row;
                    if (y < height && from + 16u <= rtf.size()) std::memcpy(linear.data() + y * pitch + bx * 16u, rtf.data() + from, 16u);
                }
    } else {
        std::memcpy(linear.data(), rtf.data() + at, linear.size());
    }
    ModelTexture texture{width, height, std::vector<std::uint32_t>(static_cast<std::size_t>(width) * height)};
    const auto colour = [&](unsigned index) { return index < palette.size() ? palette[index] : 0u; };
    for (std::size_t y = 0u; y < height; ++y)
        for (std::size_t x = 0u; x < width; ++x) {
            const std::uint8_t *row = reinterpret_cast<const std::uint8_t *>(linear.data()) + y * pitch;
            std::uint32_t &out = texture.rgba[y * width + x];
            if (bits == 8u) out = colour(row[x]);
            else if (bits == 4u) out = colour((x & 1u) != 0u ? row[x / 2u] >> 4 : row[x / 2u] & 15u);
            else out = colour_4444(static_cast<std::uint16_t>(row[x * 2u] | row[x * 2u + 1u] << 8));
        }
    return texture;
}

std::optional<Model> decode_model(const std::string &msh, std::string &error) {
    std::uint32_t vertex_count = 0u, block = 0u, materials = 0u;
    std::uint16_t format = 0u;
    float scale[3]{};
    if (!read(msh, 8u, vertex_count) || !read(msh, 0x10u, block) || !read(msh, 0x14u, format) ||
        !read(msh, 0x7Cu, materials) || !read(msh, 0x38u, scale) || materials == 0u || materials > 64u) {
        error = "not a mesh this viewer knows";
        return std::nullopt;
    }
    Model model;
    model.skinned = format == 6u;
    // Materials from 0x84: shader name[0x20], u32 parameter count, then at +0x4C
    // the parameters (0x68 bytes: u32 type, name[0x24], value[0x40]); the next
    // material follows the last one. The texture is "diffuseMap".
    std::size_t base = 0x84u;
    for (std::uint32_t i = 0u; i < materials; ++i) {
        std::uint32_t parameters = 0u;
        std::string texture;
        if (read(msh, base + 0x20u, parameters) && parameters < 64u) {
            for (std::uint32_t j = 0u; j < parameters; ++j) {
                const std::size_t at = base + 0x4Cu + j * 0x68u;
                if (at + 0x68u > msh.size()) break;
                if (std::strncmp(msh.c_str() + at + 4u, "diffuseMap", 0x20u) == 0)
                    texture = lower(std::string(msh.c_str() + at + 0x28u, ::strnlen(msh.c_str() + at + 0x28u, 0x40u)));
            }
            base += 0x4Cu + parameters * 0x68u;
        }
        model.texture_names.push_back(texture);
    }
    const std::size_t records = 0x8Cu + block;
    struct Record {
        std::uint16_t first, count;
    };
    std::vector<Record> list;
    for (std::uint32_t i = 0u; i < materials; ++i) {
        const std::size_t at = records + i * 0x3Cu;
        Record record{};
        if (at + 8u > msh.size() || static_cast<std::uint8_t>(msh[at]) != i || msh.compare(at + 1u, 3u, "\xFF\xFF\xFF") != 0 ||
            !read(msh, at + 4u, record.first) || !read(msh, at + 6u, record.count)) {
            error = "unknown layout (material records)";
            return std::nullopt;
        }
        list.push_back(record);
    }
    std::size_t vertices = records + (materials - 1u) * 0x3Cu + 0x28u;
    std::uint32_t stride = 0u;
    struct Batch {
        std::uint16_t first, count, bones[8];
    };
    std::vector<Batch> batches;
    if (model.skinned) {
        // Each record's batches, in order: strips of their own, their vertices
        // weighted between up to 8 bones (the GE's bone matrices).
        for (std::uint32_t i = 0u; i < materials; ++i)
            for (std::uint16_t b = 0u; b < list[i].count; ++b, vertices += 24u) {
                Batch batch{};
                if (!read(msh, vertices, batch.first) || !read(msh, vertices + 2u, batch.count) ||
                    !read(msh, vertices + 8u, batch.bones)) {
                    error = "unknown layout (bone batches)";
                    return std::nullopt;
                }
                model.strips.push_back({batch.first, batch.count, static_cast<int>(i)});
                batches.push_back(batch);
            }
        stride = 16u;
    } else {
        for (std::uint32_t i = 0u; i < materials; ++i) model.strips.push_back({list[i].first, list[i].count, static_cast<int>(i)});
        stride = format == 5u ? 16u : format == 2u ? 20u : 0u;
    }
    if (stride == 0u || vertices + static_cast<std::size_t>(stride) * vertex_count > msh.size()) {
        error = "unknown vertex format " + std::to_string(format);
        return std::nullopt;
    }
    for (std::uint32_t k = 0u; k < vertex_count; ++k) {
        const std::size_t at = vertices + static_cast<std::size_t>(k) * stride;
        Model::Vertex v{};
        std::int16_t p[3]{};
        if (format == 5u) {
            std::uint16_t c = 0u;
            read(msh, at, v.u), read(msh, at + 4u, v.v), read(msh, at + 8u, c), read(msh, at + 10u, p);
            // The game draws these with the GE's colour doubling: 8 is full brightness.
            v.colour = colour_4444(c);
            std::uint32_t doubled = v.colour & 0xFF000000u;
            for (int shift = 0; shift < 24; shift += 8) doubled |= std::min(255u, ((v.colour >> shift) & 255u) * 2u) << shift;
            v.colour = doubled;
        } else if (format == 2u) {
            read(msh, at, v.u), read(msh, at + 4u, v.v), read(msh, at + 8u, v.colour), read(msh, at + 12u, p);
            if (v.colour == 0u) v.colour = 0xFFFFFFFFu;
        } else {
            v.u = static_cast<std::uint8_t>(msh[at + 5u]) / 128.f;
            v.v = static_cast<std::uint8_t>(msh[at + 6u]) / 128.f;
            read(msh, at + 10u, p);
            v.colour = 0xFFFFFFFFu;
        }
        v.x = p[0] / 32768.f * scale[0];
        v.y = p[1] / 32768.f * scale[1];
        v.z = p[2] / 32768.f * scale[2];
        model.vertices.push_back(v);
    }
    if (model.skinned) {
        model.skin.assign(vertex_count, Model::Skin{});
        for (const Batch &batch : batches)
            for (std::uint32_t k = batch.first; k < std::min<std::uint32_t>(vertex_count, batch.first + batch.count); ++k) {
                const std::size_t at = vertices + static_cast<std::size_t>(k) * stride;
                for (int j = 0; j < 5; ++j) {
                    model.skin[k].weights[j] = static_cast<std::uint8_t>(msh[at + j]);
                    model.skin[k].bones[j] = static_cast<std::uint8_t>(std::min<std::uint16_t>(batch.bones[j], 255u));
                }
            }
    }
    for (Model::Strip &strip : model.strips) {
        strip.first = std::min(strip.first, vertex_count);
        strip.count = std::min(strip.count, vertex_count - strip.first);
    }
    if (model.vertices.empty()) {
        error = "no vertices";
        return std::nullopt;
    }
    for (int a = 0; a < 3; ++a) {
        model.min[a] = 1e30f;
        model.max[a] = -1e30f;
    }
    for (const Model::Vertex &v : model.vertices) {
        const float p[3]{v.x, v.y, v.z};
        for (int a = 0; a < 3; ++a) {
            model.min[a] = std::min(model.min[a], p[a]);
            model.max[a] = std::max(model.max[a], p[a]);
        }
    }
    return model;
}

ModelLibrary::ModelLibrary(fs::path pkg_folder, fs::path eboot)
    : folder_(std::move(pkg_folder)), eboot_(std::move(eboot)), thread_([this] { scan(); }) {}

ModelLibrary::~ModelLibrary() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void ModelLibrary::scan() {
    std::vector<fs::path> packages;
    std::error_code ec;
    for (const auto &item : fs::directory_iterator(folder_, ec))
        if (lower(item.path().extension().string()) == ".pkg") packages.push_back(item.path());
    std::sort(packages.begin(), packages.end());
    std::map<std::string, std::vector<std::string>> meshes;
    std::unordered_set<std::string> words;
    struct Scene {
        std::string package, file;
        std::uint32_t pieces;
    };
    std::vector<Scene> scenes;
    std::set<std::pair<std::string, std::string>> manifests;  // (package, name)
    for (std::size_t i = 0u; i < packages.size() && !stop_; ++i) {
        progress_ = static_cast<float>(i) / static_cast<float>(packages.size());
        const std::string package = packages[i].filename().string();
        bool mentions = false;
        for (const std::string &name : package_names(packages[i])) {
            const std::string low = lower(name);
            const std::string extension = low.substr(low.rfind('.') + 1u);
            if (extension == "msh") meshes[low].push_back(package);
            if (extension == "mnf") manifests.emplace(package, low);
            else if (extension == "rtf") textures_[low].push_back(package);
            else if (extension == "ent" || extension == "bms" || extension == "mnf" || extension == "lua" || extension == "ahf")
                mentions = true;
            if (extension == "ahf" || extension == "ang") rigs_[low].push_back(package);
        }
        if (!mentions) continue;
        // The files that place or list models: whatever they name is used.
        for (const PkgFile &file : spongebob::pkg_read(packages[i])) {
            const std::string low = lower(file.name);
            const std::string extension = low.substr(low.rfind('.') + 1u);
            if (extension != "ent" && extension != "bms" && extension != "mnf" && extension != "lua" && extension != "ahf") continue;
            const std::optional<std::string> bytes = spongebob::pkg_unpack(file);
            if (!bytes) continue;
            collect_words(*bytes, words);
            std::uint32_t pieces = 0u;
            if (extension == "bms" && read(*bytes, 0x14u, pieces) && pieces > 0u && 0x18u + pieces * 0xB4u == bytes->size())
                scenes.push_back(Scene{package, low, pieces});
        }
    }
    if (std::ifstream in{eboot_, std::ios::binary}) collect_words(std::string(std::istreambuf_iterator<char>(in), {}), words);
    // Each scene with its level's manifest: the same package, or <level>.pkg.
    for (const Scene &scene : scenes) {
        std::string base = scene.file.substr(0u, scene.file.size() - 4u);
        if (base.ends_with("_scene")) base.resize(base.size() - 6u);
        LevelEntry level{base, scene.package, scene.file, "", base + ".mnf", scene.pieces};
        for (const std::string &package : {scene.package, base + ".pkg"})
            if (manifests.count({package, level.manifest}) != 0u && level.entity_pkg.empty()) level.entity_pkg = package;
        if (scene.package != base + "_bms.pkg" && scene.package != base + ".pkg")
            level.name += " (" + scene.package.substr(0u, scene.package.size() - 4u) + ")";
        levels_.push_back(std::move(level));
    }
    std::sort(levels_.begin(), levels_.end(), [](const LevelEntry &a, const LevelEntry &b) { return a.name < b.name; });
    meshes_ = meshes;
    for (auto &[name, where] : meshes) {
        const bool named = words.count(name) != 0u || words.count(name.substr(0u, name.size() - 4u)) != 0u;
        entries_.push_back(ModelEntry{name, std::move(where), named});
    }
    progress_ = 1.f;
    ready_ = true;
}

std::optional<Model> ModelLibrary::load(const ModelEntry &entry, std::size_t which, std::string &error) const {
    if (which >= entry.packages.size()) which = 0u;
    for (std::size_t tried = 0u; tried < entry.packages.size(); ++tried) {
        const std::string &package = entry.packages[(which + tried) % entry.packages.size()];
        const std::vector<PkgFile> own = spongebob::pkg_read(folder_ / package);
        std::optional<std::string> bytes;
        for (const PkgFile &file : own)
            if (lower(file.name) == entry.name) bytes = spongebob::pkg_unpack(file);
        if (!bytes) continue;
        std::optional<Model> model = decode_model(*bytes, error);
        if (!model) return std::nullopt;
        model->package = package;
        // Textures: the model's own package first, then any other.
        std::map<std::string, int> loaded;
        for (Model::Strip &strip : model->strips) {
            const std::string name = strip.texture >= 0 && strip.texture < static_cast<int>(model->texture_names.size())
                                         ? model->texture_names[strip.texture]
                                         : std::string{};
            strip.texture = -1;
            if (name.empty()) continue;
            if (const auto known = loaded.find(name); known != loaded.end()) {
                strip.texture = known->second;
                continue;
            }
            std::optional<std::string> rtf;
            for (const PkgFile &file : own)
                if (lower(file.name) == name) rtf = spongebob::pkg_unpack(file);
            if (!rtf)
                if (const auto other = textures_.find(name); other != textures_.end())
                    rtf = file_in(folder_ / other->second.front(), name);
            std::optional<ModelTexture> texture = rtf ? decode_texture(*rtf) : std::nullopt;
            int index = -1;
            if (texture) {
                index = static_cast<int>(model->textures.size());
                texture->name = name;
                model->textures.push_back(std::move(*texture));
            } else {
                model->missing.push_back(name);
            }
            loaded[name] = index;
            strip.texture = index;
        }
        if (model->skinned) load_rig(*model, entry.name.substr(0u, entry.name.size() - 4u), own);
        return model;
    }
    error = "not found on the disc";
    return std::nullopt;
}

void ModelLibrary::load_rig(Model &model, const std::string &stem, const std::vector<PkgFile> &own) const {
    const auto find = [&](const std::string &name, const std::string &package) -> std::optional<std::string> {
        if (package == model.package) {
            for (const PkgFile &file : own)
                if (lower(file.name) == name) return spongebob::pkg_unpack(file);
            return std::nullopt;
        }
        return file_in(folder_ / package, name);
    };
    // The skeleton: the model's own package first.
    std::vector<std::string> order{model.package};
    if (const auto known = rigs_.find(stem + ".ahf"); known != rigs_.end())
        order.insert(order.end(), known->second.begin(), known->second.end());
    std::size_t highest = 0u;
    for (const Model::Skin &skin : model.skin)
        for (int j = 0; j < 5; ++j)
            if (skin.weights[j] != 0u) highest = std::max<std::size_t>(highest, skin.bones[j]);
    for (const std::string &package : order) {
        const std::optional<std::string> ahf = find(stem + ".ahf", package);
        if (!ahf) continue;
        std::optional<Skeleton> skeleton = decode_skeleton(*ahf);
        if (skeleton && skeleton->bones.size() > highest) {
            model.skeleton = std::move(skeleton);
            break;
        }
    }
    if (!model.skeleton) return;
    // Animations: every package's .ang of that name (each level keeps only what it needs).
    std::vector<std::string> sources{model.package};
    if (const auto known = rigs_.find(stem + ".ang"); known != rigs_.end())
        sources.insert(sources.end(), known->second.begin(), known->second.end());
    std::set<std::string> seen;
    for (const std::string &package : sources) {
        if (!seen.insert(package).second) continue;
        const std::optional<std::string> ang = find(stem + ".ang", package);
        if (!ang) continue;
        for (Animation &animation : decode_animations(*ang, model.skeleton->bones.size()))
            if (std::none_of(model.animations.begin(), model.animations.end(),
                             [&](const Animation &known) { return known.name == animation.name; }))
                model.animations.push_back(std::move(animation));
    }
    std::sort(model.animations.begin(), model.animations.end(),
              [](const Animation &a, const Animation &b) { return a.name < b.name; });
}

namespace {

// Packages read once per level, their files by (lower-case) name.
class PackageCache {
public:
    explicit PackageCache(fs::path folder) : folder_(std::move(folder)) {}
    std::optional<std::string> file(const std::string &package, const std::string &name) {
        auto it = packages_.find(package);
        if (it == packages_.end()) {
            std::map<std::string, PkgFile> files;
            for (PkgFile &file : spongebob::pkg_read(folder_ / package)) files.emplace(lower(file.name), std::move(file));
            it = packages_.emplace(package, std::move(files)).first;
        }
        const auto found = it->second.find(name);
        if (found == it->second.end()) return std::nullopt;
        return spongebob::pkg_unpack(found->second);
    }

private:
    fs::path folder_;
    std::map<std::string, std::map<std::string, PkgFile>> packages_;
};

std::string field(const std::string &bytes, std::size_t at, std::size_t size) {
    if (at >= bytes.size()) return {};
    return lower(std::string(bytes.c_str() + at, ::strnlen(bytes.c_str() + at, std::min(size, bytes.size() - at))));
}

}  // namespace

std::optional<Model> ModelLibrary::load_level(const LevelEntry &level, std::string &error) const {
    PackageCache cache(folder_);
    const std::optional<std::string> scene = cache.file(level.scene_pkg, level.scene_file);
    if (!scene) {
        error = "the scene is not on the disc";
        return std::nullopt;
    }
    Model out;
    out.package = level.scene_pkg;
    std::map<std::string, int> texture_index;            // name -> out.textures
    std::map<std::string, std::optional<Model>> decoded;  // "package/name" -> mesh
    // A mesh: from the first of `packages` that has it, then from anywhere.
    const auto mesh = [&](const std::string &name, std::initializer_list<std::string> packages) -> const Model * {
        std::vector<std::string> order(packages);
        if (const auto known = meshes_.find(name); known != meshes_.end())
            order.insert(order.end(), known->second.begin(), known->second.end());
        for (const std::string &package : order) {
            const std::string key = package + "/" + name;
            if (const auto done = decoded.find(key); done != decoded.end()) {
                if (done->second) return &*done->second;
                continue;
            }
            const std::optional<std::string> bytes = cache.file(package, name);
            if (!bytes) {
                decoded[key] = std::nullopt;
                continue;
            }
            std::string ignored;
            std::optional<Model> model = decode_model(*bytes, ignored);
            if (model) {
                model->package = package;
                for (std::string &texture : model->texture_names) {
                    if (texture.empty() || texture_index.count(texture) != 0u) continue;
                    std::optional<std::string> rtf = cache.file(package, texture);
                    if (!rtf)
                        if (const auto other = textures_.find(texture); other != textures_.end())
                            rtf = cache.file(other->second.front(), texture);
                    std::optional<ModelTexture> decoded_texture = rtf ? decode_texture(*rtf) : std::nullopt;
                    texture_index[texture] = decoded_texture ? static_cast<int>(out.textures.size()) : -1;
                    if (decoded_texture) {
                        decoded_texture->name = texture;
                        out.textures.push_back(std::move(*decoded_texture));
                    }
                }
            }
            auto &slot = decoded[key] = std::move(model);
            return slot ? &*slot : nullptr;
        }
        return nullptr;
    };
    struct Item {
        std::size_t first_vertex, end_vertex, first_strip, end_strip;
    };
    std::vector<Item> items;
    // Puts `model` in the level: scaled, turned (z, then x, then y) and moved.
    const auto place = [&](const Model &model, const float position[3], const float rotation[3], const float scale[3], int group) {
        items.push_back({out.vertices.size(), out.vertices.size() + model.vertices.size(), out.strips.size(),
                         out.strips.size() + model.strips.size()});
        const float cx = std::cos(rotation[0]), sx = std::sin(rotation[0]), cy = std::cos(rotation[1]), sy = std::sin(rotation[1]),
                    cz = std::cos(rotation[2]), sz = std::sin(rotation[2]);
        const std::uint32_t base = static_cast<std::uint32_t>(out.vertices.size());
        for (Model::Vertex v : model.vertices) {
            float x = v.x * scale[0], y = v.y * scale[1], z = v.z * scale[2];
            float t = x * cz - y * sz;
            y = x * sz + y * cz, x = t;
            t = y * cx - z * sx;
            z = y * sx + z * cx, y = t;
            t = x * cy + z * sy;
            z = -x * sy + z * cy, x = t;
            v.x = x + position[0], v.y = y + position[1], v.z = z + position[2];
            out.vertices.push_back(v);
        }
        for (const Model::Strip &strip : model.strips) {
            const std::string &name = strip.texture >= 0 && strip.texture < static_cast<int>(model.texture_names.size())
                                          ? model.texture_names[strip.texture]
                                          : std::string{};
            const auto texture = texture_index.find(name);
            out.strips.push_back({base + strip.first, strip.count, texture != texture_index.end() ? texture->second : -1, group});
        }
    };
    const float none[3]{0.f, 0.f, 0.f}, one[3]{1.f, 1.f, 1.f};
    for (std::uint32_t i = 0u; i < level.pieces; ++i) {
        const std::size_t at = 0x18u + i * 0xB4u;
        float position[3]{};
        read(*scene, at + 8u, position);
        const std::string name = field(*scene, at + 0x6Cu, 0x20u);
        const Model *piece = name.empty() ? nullptr : mesh(name, {level.scene_pkg});
        if (piece == nullptr) {
            ++out.skipped;
            continue;
        }
        place(*piece, position, none, one, 0);
        ++out.pieces;
    }
    if (!level.entity_pkg.empty())
        if (const std::optional<std::string> manifest = cache.file(level.entity_pkg, level.manifest)) {
            std::string line;
            for (std::size_t i = 0u; i <= manifest->size(); ++i) {
                const char c = i < manifest->size() ? (*manifest)[i] : '\n';
                if (c != '\n' && c != '\r') {
                    line.push_back(c);
                    continue;
                }
                const std::string name = lower(line);
                line.clear();
                if (!name.ends_with(".ent")) continue;
                const std::optional<std::string> entity = cache.file(level.entity_pkg, name);
                if (!entity || entity->size() < 0xA4u) continue;
                float position[3]{}, rotation[3]{}, scale[3]{};
                read(*entity, 8u, position), read(*entity, 0x14u, rotation), read(*entity, 0x20u, scale);
                const std::string kind = field(*entity, 0x2Cu, 0x20u);
                std::string file = field(*entity, 0x84u, 0x20u);
                if (file.ends_with(".ahf")) file = file.substr(0u, file.size() - 4u) + ".msh";
                if (!file.ends_with(".msh") || kind == "spawnpoint" || kind.starts_with("trigger")) continue;
                const Model *object = mesh(file, {level.entity_pkg, "lvlcmn.pkg", "common.pkg"});
                if (object == nullptr) {
                    ++out.skipped;
                    continue;
                }
                const bool enemy = kind.find("enemy") != std::string::npos || kind.find("boss") != std::string::npos;
                place(*object, position, rotation, scale, enemy ? 2 : 1);
                ++(enemy ? out.enemies : out.objects);
            }
        }
    if (out.vertices.empty()) {
        error = "nothing in this scene could be drawn";
        return std::nullopt;
    }
    // Sky domes hide the level: a tall, round piece whose box holds the centre
    // of at least half of the others goes in group 4 (not drawn by default).
    struct Box {
        float min[3], max[3];
    };
    std::vector<Box> boxes;
    for (const Item &item : items) {
        Box box{{1e30f, 1e30f, 1e30f}, {-1e30f, -1e30f, -1e30f}};
        for (std::size_t k = item.first_vertex; k < item.end_vertex; ++k) {
            const float p[3]{out.vertices[k].x, out.vertices[k].y, out.vertices[k].z};
            for (int a = 0; a < 3; ++a) box.min[a] = std::min(box.min[a], p[a]), box.max[a] = std::max(box.max[a], p[a]);
        }
        boxes.push_back(box);
    }
    for (std::size_t i = 0u; i < items.size(); ++i) {
        const Box &box = boxes[i];
        const float wide = std::max(box.max[0] - box.min[0], box.max[2] - box.min[2]), tall = box.max[1] - box.min[1];
        if (items.size() < 4u || tall < wide * 0.4f) continue;
        std::size_t inside = 0u;
        for (std::size_t j = 0u; j < items.size(); ++j) {
            if (j == i) continue;
            bool in = true;
            for (int a = 0; a < 3; ++a) {
                const float centre = (boxes[j].min[a] + boxes[j].max[a]) * 0.5f;
                in = in && centre >= box.min[a] && centre <= box.max[a];
            }
            inside += in ? 1u : 0u;
        }
        if (inside * 2u >= items.size() - 1u)
            for (std::size_t k = items[i].first_strip; k < items[i].end_strip; ++k) out.strips[k].group = 4;
    }
    // The stand and the camera fit the scenery (objects can sit far away), and
    // not the odd piece left far from the rest: pieces whose centre is well
    // outside the middle 90% of the others are left out of the frame.
    std::vector<std::size_t> scenery;
    for (std::size_t i = 0u; i < items.size(); ++i)
        if (items[i].first_strip != items[i].end_strip && out.strips[items[i].first_strip].group == 0) scenery.push_back(i);
    float low[3], high[3];
    for (int a = 0; a < 3; ++a) {
        std::vector<float> centres;
        for (const std::size_t i : scenery) centres.push_back((boxes[i].min[a] + boxes[i].max[a]) * 0.5f);
        if (centres.empty()) {
            low[a] = -1e30f, high[a] = 1e30f;
            continue;
        }
        std::sort(centres.begin(), centres.end());
        const float p5 = centres[centres.size() * 5u / 100u], p95 = centres[std::min(centres.size() - 1u, centres.size() * 95u / 100u)];
        const float pad = std::max((p95 - p5) * 0.5f, 1.f);
        low[a] = p5 - pad, high[a] = p95 + pad;
    }
    for (int a = 0; a < 3; ++a) out.min[a] = 1e30f, out.max[a] = -1e30f;
    for (const std::size_t i : scenery) {
        bool near = true;
        for (int a = 0; a < 3; ++a) {
            const float centre = (boxes[i].min[a] + boxes[i].max[a]) * 0.5f;
            near = near && centre >= low[a] && centre <= high[a];
        }
        if (!near) continue;
        for (int a = 0; a < 3; ++a) out.min[a] = std::min(out.min[a], boxes[i].min[a]), out.max[a] = std::max(out.max[a], boxes[i].max[a]);
    }
    if (out.min[0] > out.max[0])  // no scenery: everything
        for (const Box &box : boxes)
            for (int a = 0; a < 3; ++a) out.min[a] = std::min(out.min[a], box.min[a]), out.max[a] = std::max(out.max[a], box.max[a]);
    // The stand: a wooden block under it, a little wider than the level.
    const float margin = std::max(out.max[0] - out.min[0], out.max[2] - out.min[2]) * 0.04f;
    const float x0 = out.min[0] - margin, x1 = out.max[0] + margin, z0 = out.min[2] - margin, z1 = out.max[2] + margin;
    const float top = out.min[1] - margin * 0.1f, bottom = top - margin * 0.8f;
    const auto quad = [&](std::array<std::array<float, 3>, 4> corners, std::uint32_t colour) {
        const std::uint32_t base = static_cast<std::uint32_t>(out.vertices.size());
        for (const int k : {0, 1, 3, 2})
            out.vertices.push_back({corners[k][0], corners[k][1], corners[k][2], 0.f, 0.f, colour});
        out.strips.push_back({base, 4u, -1, 3});
    };
    const std::uint32_t wood = 0xFF2A4A6Eu, side = 0xFF1D3550u;  // RGBA, R low: brown
    quad({{{x0, top, z0}, {x1, top, z0}, {x1, top, z1}, {x0, top, z1}}}, wood);
    quad({{{x0, bottom, z0}, {x1, bottom, z0}, {x1, top, z0}, {x0, top, z0}}}, side);
    quad({{{x1, bottom, z1}, {x0, bottom, z1}, {x0, top, z1}, {x1, top, z1}}}, side);
    quad({{{x0, bottom, z1}, {x0, bottom, z0}, {x0, top, z0}, {x0, top, z1}}}, side);
    quad({{{x1, bottom, z0}, {x1, bottom, z1}, {x1, top, z1}, {x1, top, z0}}}, side);
    out.min[1] = bottom;
    return out;
}

// A z-buffered rasterizer: perspective, texture (nearest, wrapping, alpha
// tested), vertex colour and one light from the camera.
void pose_model(const Model &model, const std::vector<Joint> &skin, std::vector<Model::Vertex> &out) {
    out = model.vertices;
    if (model.skin.size() != model.vertices.size()) return;
    for (std::size_t i = 0u; i < out.size(); ++i) {
        const Model::Vertex &v = model.vertices[i];
        const Model::Skin &s = model.skin[i];
        float p[3]{}, total = 0.f;
        for (int j = 0; j < 5; ++j) {
            if (s.weights[j] == 0u || s.bones[j] >= skin.size()) continue;
            const Joint &m = skin[s.bones[j]];
            const float w = s.weights[j] / 128.f;
            for (int r = 0; r < 3; ++r) p[r] += w * (m[r * 4] * v.x + m[r * 4 + 1] * v.y + m[r * 4 + 2] * v.z + m[r * 4 + 3]);
            total += w;
        }
        if (total <= 0.f) continue;
        out[i].x = p[0] / total, out[i].y = p[1] / total, out[i].z = p[2] / total;
    }
}

void render_model(const Model &model, const ModelView &view, int width, int height, std::vector<std::uint8_t> &rgba,
                  const std::vector<Model::Vertex> *posed) {
    const std::vector<Model::Vertex> &vertices =
        posed != nullptr && posed->size() == model.vertices.size() ? *posed : model.vertices;
    rgba.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
    std::vector<float> depth(static_cast<std::size_t>(width) * height, 1e30f);
    for (int y = 0; y < height; ++y)  // background: a soft vertical gradient
        for (int x = 0; x < width; ++x) {
            std::uint8_t *p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4u];
            const float t = static_cast<float>(y) / static_cast<float>(height);
            if (view.stand) {  // a light studio backdrop
                p[0] = static_cast<std::uint8_t>(205 - 60 * t), p[1] = static_cast<std::uint8_t>(205 - 62 * t);
                p[2] = static_cast<std::uint8_t>(212 - 64 * t), p[3] = 255;
            } else {
                p[0] = static_cast<std::uint8_t>(34 + 20 * t), p[1] = static_cast<std::uint8_t>(44 + 30 * t);
                p[2] = static_cast<std::uint8_t>(70 + 40 * t), p[3] = 255;
            }
        }
    float centre[3], radius = 0.f;
    for (int a = 0; a < 3; ++a) {
        centre[a] = (model.min[a] + model.max[a]) * 0.5f;
        radius = std::max(radius, (model.max[a] - model.min[a]) * 0.5f);
    }
    if (radius <= 0.f) radius = 1.f;
    const float cy = std::cos(view.yaw), sy = std::sin(view.yaw), cp = std::cos(view.pitch), sp = std::sin(view.pitch);
    const float cut = view.cut >= 1.f ? 1e30f : model.min[1] + (model.max[1] - model.min[1]) * view.cut;
    const float distance = radius * 2.6f / std::max(view.zoom, 0.05f);
    const float focal = static_cast<float>(std::min(width, height)) * 1.2f;
    struct Projected {
        float x, y, z, u, v;
        std::uint32_t colour;
        bool ok;
    };
    std::vector<Projected> points(vertices.size());
    for (std::size_t i = 0u; i < vertices.size(); ++i) {
        const Model::Vertex &v = vertices[i];
        float x = v.x - centre[0], y = v.y - centre[1], z = v.z - centre[2];
        const float x1 = x * cy + z * sy, z1 = -x * sy + z * cy;
        const float y2 = y * cp - z1 * sp, z2 = y * sp + z1 * cp;
        const float px = x1 - view.pan[0] * radius, py = y2 - view.pan[1] * radius, pz = distance - z2;
        Projected &p = points[i];
        p.ok = pz > radius * 0.02f;
        p.z = pz;
        p.x = width * 0.5f + px / pz * focal;
        p.y = height * 0.5f - py / pz * focal;
        p.u = v.u, p.v = v.v, p.colour = v.colour;
    }
    const auto plot_line = [&](const Projected &a, const Projected &b) {
        const int steps = static_cast<int>(std::max(std::fabs(b.x - a.x), std::fabs(b.y - a.y))) + 1;
        if (steps > 4 * (width + height)) return;
        for (int s = 0; s <= steps; ++s) {
            const float t = static_cast<float>(s) / static_cast<float>(steps);
            const int x = static_cast<int>(a.x + (b.x - a.x) * t), y = static_cast<int>(a.y + (b.y - a.y) * t);
            if (x < 0 || y < 0 || x >= width || y >= height) continue;
            std::uint8_t *p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4u];
            p[0] = 255, p[1] = 220, p[2] = 90;
        }
    };
    for (const Model::Strip &strip : model.strips) {
        if (((view.hidden >> strip.group) & 1u) != 0u) continue;
        const ModelTexture *texture = view.textured && strip.texture >= 0 && strip.texture < static_cast<int>(model.textures.size())
                                          ? &model.textures[strip.texture]
                                          : nullptr;
        for (std::uint32_t k = 0u; k + 2u < strip.count; ++k) {
            const std::uint32_t i0 = strip.first + k, i1 = strip.first + k + 1u, i2 = strip.first + k + 2u;
            const Projected &a = points[i0], &b = points[i1], &c = points[i2];
            if (!a.ok || !b.ok || !c.ok) continue;
            const Model::Vertex &va = vertices[i0], &vb = vertices[i1], &vc = vertices[i2];
            if (strip.group != 3 && std::max({va.y, vb.y, vc.y}) > cut) continue;  // the cut-away
            if ((va.x == vb.x && va.y == vb.y && va.z == vb.z) || (vb.x == vc.x && vb.y == vc.y && vb.z == vc.z) ||
                (va.x == vc.x && va.y == vc.y && va.z == vc.z))
                continue;  // the strips' joins
            // Light: the face's normal (model space, rotated like the camera) against the view.
            float shade = 1.f;
            if (view.lighting) {
                const float e1[3]{vb.x - va.x, vb.y - va.y, vb.z - va.z}, e2[3]{vc.x - va.x, vc.y - va.y, vc.z - va.z};
                float n[3]{e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2], e1[0] * e2[1] - e1[1] * e2[0]};
                const float length = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (length > 0.f) {
                    const float nz1 = -n[0] * sy + n[2] * cy;
                    const float nz2 = n[1] * sp + nz1 * cp;
                    const float floor = view.stand ? 0.65f : 0.45f;
                    shade = floor + (1.f - floor) * std::fabs(nz2 / length);
                }
            }
            const float area = (b.x - a.x) * (c.y - a.y) - (c.x - a.x) * (b.y - a.y);
            if (std::fabs(area) < 1e-6f) continue;
            const int x0 = std::max(0, static_cast<int>(std::floor(std::min({a.x, b.x, c.x}))));
            const int x1 = std::min(width - 1, static_cast<int>(std::ceil(std::max({a.x, b.x, c.x}))));
            const int y0 = std::max(0, static_cast<int>(std::floor(std::min({a.y, b.y, c.y}))));
            const int y1 = std::min(height - 1, static_cast<int>(std::ceil(std::max({a.y, b.y, c.y}))));
            if (x0 > x1 || y0 > y1) continue;
            const float ia = 1.f / a.z, ib = 1.f / b.z, ic = 1.f / c.z;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) {
                    const float px = x + 0.5f, py = y + 0.5f;
                    float w0 = ((b.x - px) * (c.y - py) - (c.x - px) * (b.y - py)) / area;
                    float w1 = ((c.x - px) * (a.y - py) - (a.x - px) * (c.y - py)) / area;
                    float w2 = 1.f - w0 - w1;
                    if (w0 < 0.f || w1 < 0.f || w2 < 0.f) continue;
                    const float inv = w0 * ia + w1 * ib + w2 * ic;
                    const float z = 1.f / inv;
                    float &stored = depth[static_cast<std::size_t>(y) * width + x];
                    if (z >= stored) continue;
                    // Perspective-correct weights.
                    const float p0 = w0 * ia * z, p1 = w1 * ib * z, p2 = w2 * ic * z;
                    float r = 1.f, g = 1.f, bl = 1.f;
                    if (texture != nullptr) {
                        float u = p0 * a.u + p1 * b.u + p2 * c.u, v = p0 * a.v + p1 * b.v + p2 * c.v;
                        if (!std::isfinite(u) || !std::isfinite(v)) u = v = 0.f;
                        u -= std::floor(u), v -= std::floor(v);  // wrap
                        int tx = static_cast<int>(u * texture->width) % texture->width;
                        int ty = static_cast<int>(v * texture->height) % texture->height;
                        if (tx < 0) tx += texture->width;
                        if (ty < 0) ty += texture->height;
                        const std::uint32_t t = texture->rgba[static_cast<std::size_t>(ty) * texture->width + tx];
                        if ((t >> 24) < 96u) continue;  // alpha test
                        r = (t & 255u) / 255.f, g = (t >> 8 & 255u) / 255.f, bl = (t >> 16 & 255u) / 255.f;
                    } else {
                        r = 0.85f, g = 0.82f, bl = 0.75f;
                    }
                    const auto channel = [&](int s) {
                        return (p0 * (a.colour >> s & 255u) + p1 * (b.colour >> s & 255u) + p2 * (c.colour >> s & 255u)) / 255.f;
                    };
                    r *= channel(0) * shade, g *= channel(8) * shade, bl *= channel(16) * shade;
                    stored = z;
                    std::uint8_t *out = &rgba[(static_cast<std::size_t>(y) * width + x) * 4u];
                    out[0] = static_cast<std::uint8_t>(std::min(1.f, r) * 255.f);
                    out[1] = static_cast<std::uint8_t>(std::min(1.f, g) * 255.f);
                    out[2] = static_cast<std::uint8_t>(std::min(1.f, bl) * 255.f);
                }
            if (view.wireframe) plot_line(a, b), plot_line(b, c), plot_line(c, a);
        }
    }
}

}  // namespace oceancrab
