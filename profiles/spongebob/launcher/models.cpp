#include "models.hpp"

#include "spongebob_pkg.hpp"

#include <algorithm>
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
    if (model.skinned) {
        // Each record's batches, in order: strips of their own.
        for (std::uint32_t i = 0u; i < materials; ++i)
            for (std::uint16_t b = 0u; b < list[i].count; ++b, vertices += 24u) {
                std::uint16_t first = 0u, count = 0u;
                if (!read(msh, vertices, first) || !read(msh, vertices + 2u, count)) {
                    error = "unknown layout (bone batches)";
                    return std::nullopt;
                }
                model.strips.push_back({first, count, static_cast<int>(i)});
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
            v.colour = colour_4444(c);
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
    for (std::size_t i = 0u; i < packages.size() && !stop_; ++i) {
        progress_ = static_cast<float>(i) / static_cast<float>(packages.size());
        const std::string package = packages[i].filename().string();
        bool mentions = false;
        for (const std::string &name : package_names(packages[i])) {
            const std::string low = lower(name);
            const std::string extension = low.substr(low.rfind('.') + 1u);
            if (extension == "msh") meshes[low].push_back(package);
            else if (extension == "rtf") textures_[low].push_back(package);
            else if (extension == "ent" || extension == "bms" || extension == "mnf" || extension == "lua" || extension == "ahf")
                mentions = true;
        }
        if (!mentions) continue;
        // The files that place or list models: whatever they name is used.
        for (const PkgFile &file : spongebob::pkg_read(packages[i])) {
            const std::string low = lower(file.name);
            const std::string extension = low.substr(low.rfind('.') + 1u);
            if (extension != "ent" && extension != "bms" && extension != "mnf" && extension != "lua" && extension != "ahf") continue;
            if (const std::optional<std::string> bytes = spongebob::pkg_unpack(file)) collect_words(*bytes, words);
        }
    }
    if (std::ifstream in{eboot_, std::ios::binary}) collect_words(std::string(std::istreambuf_iterator<char>(in), {}), words);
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
                model->textures.push_back(std::move(*texture));
            } else {
                model->missing.push_back(name);
            }
            loaded[name] = index;
            strip.texture = index;
        }
        return model;
    }
    error = "not found on the disc";
    return std::nullopt;
}

// A z-buffered rasterizer: perspective, texture (nearest, wrapping, alpha
// tested), vertex colour and one light from the camera.
void render_model(const Model &model, const ModelView &view, int width, int height, std::vector<std::uint8_t> &rgba) {
    rgba.assign(static_cast<std::size_t>(width) * height * 4u, 0u);
    std::vector<float> depth(static_cast<std::size_t>(width) * height, 1e30f);
    for (int y = 0; y < height; ++y)  // background: a soft vertical gradient
        for (int x = 0; x < width; ++x) {
            std::uint8_t *p = &rgba[(static_cast<std::size_t>(y) * width + x) * 4u];
            const float t = static_cast<float>(y) / static_cast<float>(height);
            p[0] = static_cast<std::uint8_t>(34 + 20 * t), p[1] = static_cast<std::uint8_t>(44 + 30 * t);
            p[2] = static_cast<std::uint8_t>(70 + 40 * t), p[3] = 255;
        }
    float centre[3], radius = 0.f;
    for (int a = 0; a < 3; ++a) {
        centre[a] = (model.min[a] + model.max[a]) * 0.5f;
        radius = std::max(radius, (model.max[a] - model.min[a]) * 0.5f);
    }
    if (radius <= 0.f) radius = 1.f;
    const float cy = std::cos(view.yaw), sy = std::sin(view.yaw), cp = std::cos(view.pitch), sp = std::sin(view.pitch);
    const float distance = radius * 2.6f / std::max(view.zoom, 0.05f);
    const float focal = static_cast<float>(std::min(width, height)) * 1.2f;
    struct Projected {
        float x, y, z, u, v;
        std::uint32_t colour;
        bool ok;
    };
    std::vector<Projected> points(model.vertices.size());
    for (std::size_t i = 0u; i < model.vertices.size(); ++i) {
        const Model::Vertex &v = model.vertices[i];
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
        const ModelTexture *texture = view.textured && strip.texture >= 0 && strip.texture < static_cast<int>(model.textures.size())
                                          ? &model.textures[strip.texture]
                                          : nullptr;
        for (std::uint32_t k = 0u; k + 2u < strip.count; ++k) {
            const std::uint32_t i0 = strip.first + k, i1 = strip.first + k + 1u, i2 = strip.first + k + 2u;
            const Projected &a = points[i0], &b = points[i1], &c = points[i2];
            if (!a.ok || !b.ok || !c.ok) continue;
            const Model::Vertex &va = model.vertices[i0], &vb = model.vertices[i1], &vc = model.vertices[i2];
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
                    shade = 0.45f + 0.55f * std::fabs(nz2 / length);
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
