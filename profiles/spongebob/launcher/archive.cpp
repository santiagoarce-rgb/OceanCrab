#include "archive.hpp"

#include "media.hpp"
#include "spongebob_pkg.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iterator>
#include <map>
#include <set>

namespace fs = std::filesystem;

namespace oceancrab {

namespace {

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

std::uint32_t le32(const std::string &bytes, std::size_t at) {
    if (at + 4u > bytes.size()) return 0u;
    std::uint32_t v;
    std::memcpy(&v, bytes.data() + at, 4u);
    return v;
}
std::uint32_t be32(const std::string &bytes, std::size_t at) {
    if (at + 4u > bytes.size()) return 0u;
    const auto b = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bytes[at + i])); };
    return b(0) << 24 | b(1) << 16 | b(2) << 8 | b(3);
}

// Where the game uses a folder of sound/ or a package.
std::string place_title(const std::string &code) {
    static const std::map<std::string, std::string> titles = {
        {"hub", "SpongeBob's house"},        {"sl01", "Jellyfish Fields"},
        {"sl02", "Sandy's treedome"},        {"sl03", "Bikini Bottom"},
        {"sbb1", "Pretending to be tuff"},   {"sl04", "Becoming a fry cook"},
        {"sl05", "Santa! Santa!! SANTA!!!"}, {"sl06", "Mermaidman and Barnacleboy"},
        {"sbb2", "Squidward's patty"},       {"sl07", "Rock Bottom"},
        {"sl08", "Kara-TAY with Sandy"},     {"sl09", "Krusty Krab"},
        {"sbb3", "Plankton"},                {"common", "Everywhere"},
        {"chkpls", "Check Please!"},         {"cnc", "Collide & Conch-er"},
        {"warnp", "Incoming!!"},             {"lvlcmn", "Every level"},
    };
    const auto found = titles.find(code);
    return found != titles.end() ? found->second : std::string{};
}

}  // namespace

// A package's table, without its data: "pkg\0", count @8, then 0x34-byte entries from 0x30
// (name[0x20], index | 0x10000 when gzip, size, stored size, offset, 0); see spongebob_pkg.hpp.
std::vector<DiscFile> package_table(const fs::path &pkg) {
    std::vector<DiscFile> files;
    std::ifstream in(pkg, std::ios::binary);
    std::string header(0x30u, '\0');
    if (!in.read(header.data(), 0x30) || header.compare(0u, 4u, std::string("pkg\0", 4u)) != 0) return files;
    const std::uint32_t count = le32(header, 8u);
    if (count > 200000u) return files;
    std::string table(static_cast<std::size_t>(count) * 0x34u, '\0');
    if (!in.read(table.data(), static_cast<std::streamsize>(table.size()))) return files;
    for (std::uint32_t i = 0u; i < count; ++i) {
        const std::size_t at = static_cast<std::size_t>(i) * 0x34u;
        DiscFile file;
        file.path = pkg;
        file.name.assign(table.c_str() + at, ::strnlen(table.c_str() + at, 0x20u));
        file.gzip = (le32(table, at + 0x20u) & 0x10000u) != 0u;
        file.size = le32(table, at + 0x24u);
        file.stored = le32(table, at + 0x28u);
        file.offset = le32(table, at + 0x2Cu);
        files.push_back(std::move(file));
    }
    return files;
}

std::vector<fs::path> package_files(const fs::path &folder) {
    std::vector<fs::path> out;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(folder, error))
        if (lower(entry.path().extension().string()) == ".pkg") out.push_back(entry.path());
    std::sort(out.begin(), out.end());
    return out;
}

std::optional<std::string> read_disc_file(const DiscFile &file) {
    std::ifstream in(file.path, std::ios::binary);
    if (!in) return std::nullopt;
    if (file.stored == 0u) return std::string((std::istreambuf_iterator<char>(in)), {});
    std::string data(file.stored, '\0');
    in.seekg(file.offset);
    if (!in.read(data.data(), static_cast<std::streamsize>(data.size()))) return std::nullopt;
    return spongebob::pkg_unpack(spongebob::PkgFile{file.name, std::move(data), file.size});
}

// ---- Sounds

std::optional<Sound> decode_sound(const std::string &data) {
    if (data.size() < 0x40u || data.compare(0u, 4u, "VAGp") != 0) return std::nullopt;
    Sound sound;
    sound.rate = std::clamp<std::uint32_t>(be32(data, 0x10u), 4000u, 96000u);
    const std::size_t end = std::min<std::size_t>(data.size(), 0x30u + be32(data, 0x0Cu));
    static constexpr int kFilter0[5] = {0, 60, 115, 98, 122}, kFilter1[5] = {0, 0, -52, -55, -60};
    int history1 = 0, history2 = 0;
    for (std::size_t block = 0x30u; block + 16u <= end; block += 16u) {
        const unsigned header = static_cast<unsigned char>(data[block]);
        const unsigned flags = static_cast<unsigned char>(data[block + 1u]);
        if (flags == 7u) break;
        const int shift = static_cast<int>(header & 0x0Fu), filter = std::min(4, static_cast<int>(header >> 4u));
        for (int i = 0; i < 28; ++i) {
            const unsigned byte = static_cast<unsigned char>(data[block + 2u + static_cast<std::size_t>(i / 2)]);
            int sample = static_cast<std::int16_t>(static_cast<std::uint16_t>(((i & 1) != 0 ? byte >> 4u : byte & 0x0Fu) << 12u));
            sample >>= shift;
            sample += (history1 * kFilter0[filter] + history2 * kFilter1[filter] + 32) / 64;
            sample = std::clamp(sample, -32768, 32767);
            history2 = history1;
            history1 = sample;
            sound.samples.push_back(static_cast<std::int16_t>(sample));
        }
        if (flags == 1u) break;
    }
    if (sound.samples.empty()) return std::nullopt;
    return sound;
}

std::vector<float> sound_for_mixer(const Sound &sound) {
    std::vector<float> out;
    if (sound.samples.size() < 2u) return out;
    const double step = static_cast<double>(sound.rate) / kMixRate;
    const std::size_t frames = static_cast<std::size_t>(static_cast<double>(sound.samples.size() - 1u) / step);
    out.reserve(frames * 2u);
    for (std::size_t i = 0; i < frames; ++i) {
        const double at = static_cast<double>(i) * step;
        const std::size_t index = static_cast<std::size_t>(at);
        const float t = static_cast<float>(at - static_cast<double>(index));
        const float a = sound.samples[index] / 32768.f, b = sound.samples[index + 1u] / 32768.f;
        const float value = a + (b - a) * t;
        out.push_back(value);
        out.push_back(value);
    }
    return out;
}

std::string wave_file(const Sound &sound) {
    std::string out = "RIFF";
    const std::uint32_t bytes = static_cast<std::uint32_t>(sound.samples.size() * 2u);
    spongebob::put_le32(out, 36u + bytes);
    out += "WAVEfmt ";
    spongebob::put_le32(out, 16u);
    spongebob::put_le16(out, 1u);  // PCM
    spongebob::put_le16(out, 1u);  // mono
    spongebob::put_le32(out, sound.rate);
    spongebob::put_le32(out, sound.rate * 2u);
    spongebob::put_le16(out, 2u);
    spongebob::put_le16(out, 16u);
    out += "data";
    spongebob::put_le32(out, bytes);
    for (const std::int16_t sample : sound.samples) spongebob::put_le16(out, static_cast<std::uint16_t>(sample));
    return out;
}

SoundLibrary::SoundLibrary(fs::path psp_game) : folder_(std::move(psp_game)) {
    thread_ = std::thread([this] { scan(); });
}
SoundLibrary::~SoundLibrary() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void SoundLibrary::scan() {
    std::vector<SoundEntry> found;
    // Reads the header only: the rate and how long it lasts.
    const auto add = [&](SoundEntry entry, const std::string &head) {
        if (head.size() < 0x30u || head.compare(0u, 4u, "VAGp") != 0) return;  // a few files are not sounds
        entry.rate = std::clamp<std::uint32_t>(be32(head, 0x10u), 4000u, 96000u);
        entry.seconds = static_cast<double>(be32(head, 0x0Cu)) / 16.0 * 28.0 / entry.rate;
        found.push_back(std::move(entry));
    };
    const fs::path sound = folder_ / "USRDIR" / "sound";
    std::vector<fs::path> folders;
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(sound, error))
        if (entry.is_directory()) folders.push_back(entry.path());
    const std::vector<fs::path> pkgs = package_files(folder_ / "USRDIR" / "pkg");
    const float total = static_cast<float>(folders.size() + pkgs.size() + 1u);
    float done = 0.f;
    for (const fs::path &folder : folders) {
        if (stop_) return;
        const std::string code = lower(folder.filename().string());
        std::string group = "Effects", base = code;
        if (code == "music") group = "Music";
        else if (code.ends_with("_en")) group = "Voices (English)", base = code.substr(0u, code.size() - 3u);
        else if (code.ends_with("_de")) group = "Voices (German)", base = code.substr(0u, code.size() - 3u);
        else if (code == "common_sb") group = "Voices (English)", base = "common";
        const std::string title = place_title(base);
        for (const auto &file : fs::directory_iterator(folder, error)) {
            if (lower(file.path().extension().string()) != ".wav") continue;
            std::ifstream in(file.path(), std::ios::binary);
            std::string head(0x30u, '\0');
            in.read(head.data(), 0x30);
            SoundEntry entry;
            entry.name = file.path().stem().string();
            entry.group = group;
            entry.where = code == "music" ? "Music" : (title.empty() ? code : title + " (" + code + ")");
            entry.file = DiscFile{file.path(), file.path().filename().string()};
            add(std::move(entry), head);
        }
        progress_ = ++done / total;
    }
    for (const fs::path &pkg : pkgs) {
        if (stop_) return;
        const std::string code = lower(pkg.stem().string());
        const std::string title = place_title(code);
        for (const DiscFile &file : package_table(pkg)) {
            if (!lower(file.name).ends_with(".wav")) continue;
            const std::optional<std::string> bytes = read_disc_file(file);
            if (!bytes) continue;
            SoundEntry entry;
            entry.name = file.name.substr(0u, file.name.rfind('.'));
            entry.group = "Effects";
            entry.where = (title.empty() ? code : title) + " (" + pkg.filename().string() + ")";
            entry.file = file;
            add(std::move(entry), bytes->substr(0u, 0x30u));
        }
        progress_ = ++done / total;
    }
    static const std::map<std::string, int> order = {{"Music", 0}, {"Voices (English)", 1}, {"Voices (German)", 2}, {"Effects", 3}};
    std::sort(found.begin(), found.end(), [](const SoundEntry &a, const SoundEntry &b) {
        const int ga = order.count(a.group) ? order.at(a.group) : 9, gb = order.count(b.group) ? order.at(b.group) : 9;
        if (ga != gb) return ga < gb;
        if (a.where != b.where) return a.where < b.where;
        return lower(a.name) < lower(b.name);
    });
    entries_ = std::move(found);
    progress_ = 1.f;
    ready_ = true;
}

// ---- Pictures

namespace {

std::optional<ModelTexture> decode_bmp(const std::string &bmp) {
    if (bmp.size() < 54u || bmp.compare(0u, 2u, "BM") != 0) return std::nullopt;
    const std::uint32_t data = le32(bmp, 10u), header = le32(bmp, 14u);
    const std::int32_t width = static_cast<std::int32_t>(le32(bmp, 18u)), raw_height = static_cast<std::int32_t>(le32(bmp, 22u));
    const unsigned bits = static_cast<unsigned char>(bmp[28]) | static_cast<unsigned char>(bmp[29]) << 8;
    const std::uint32_t compression = le32(bmp, 30u);
    const int height = std::abs(raw_height);
    if (width <= 0 || height == 0 || width > 4096 || height > 4096 || compression != 0u ||
        (bits != 8u && bits != 24u && bits != 32u))
        return std::nullopt;
    std::vector<std::uint32_t> palette;
    if (bits == 8u) {
        std::uint32_t colours = le32(bmp, 46u);
        if (colours == 0u) colours = 256u;
        for (std::uint32_t i = 0u; i < colours && 14u + header + i * 4u + 4u <= bmp.size(); ++i) {
            const std::uint32_t bgra = le32(bmp, 14u + header + i * 4u);
            palette.push_back((bgra >> 16 & 0xFFu) | (bgra & 0xFF00u) | (bgra & 0xFFu) << 16 | 0xFF000000u);
        }
    }
    const std::size_t pitch = (static_cast<std::size_t>(width) * bits / 8u + 3u) & ~std::size_t{3};
    if (data + pitch * height > bmp.size()) return std::nullopt;
    ModelTexture texture{width, height, std::vector<std::uint32_t>(static_cast<std::size_t>(width) * height)};
    for (int y = 0; y < height; ++y) {
        const std::size_t row = data + pitch * static_cast<std::size_t>(raw_height > 0 ? height - 1 - y : y);
        for (int x = 0; x < width; ++x) {
            const auto byte = [&](std::size_t i) { return static_cast<std::uint32_t>(static_cast<unsigned char>(bmp[row + i])); };
            std::uint32_t &out = texture.rgba[static_cast<std::size_t>(y) * width + x];
            if (bits == 8u) {
                const std::uint32_t index = byte(static_cast<std::size_t>(x));
                out = index < palette.size() ? palette[index] : 0xFF000000u;
            } else {
                const std::size_t at = static_cast<std::size_t>(x) * (bits / 8u);
                out = byte(at + 2u) | byte(at + 1u) << 8 | byte(at) << 16 | (bits == 32u ? byte(at + 3u) << 24 : 0xFF000000u);
            }
        }
    }
    return texture;
}

std::optional<SpriteSheet> decode_sheet(const std::string &spx, std::string &texture) {
    if (spx.size() < 0x30u || spx.compare(8u, 3u, "spx") != 0) return std::nullopt;
    SpriteSheet sheet;
    for (std::size_t at = 0x30u; at + 8u <= spx.size();) {
        const std::uint32_t tag = le32(spx, at), size = le32(spx, at + 4u);
        if (size > spx.size() - at - 8u) break;
        if (tag == 0x4001u)
            for (std::size_t s = 0u; s + 16u <= size; s += 16u) {
                std::array<float, 4> uv{};
                std::memcpy(uv.data(), spx.data() + at + 8u + s, 16u);
                sheet.sprites.push_back(uv);
            }
        if (tag == 0x4000u && size >= 0x24u) texture = lower(std::string(spx.c_str() + at + 12u, ::strnlen(spx.c_str() + at + 12u, 0x20u)));
        at += 8u + size;
    }
    return sheet;
}

}  // namespace

std::optional<ModelTexture> decode_picture(const DiscFile &file, std::string *format) {
    // Magenta is see-through (Incoming!!'s stickers, .bmp and .rtf alike).
    const auto key = [](std::optional<ModelTexture> &picture) {
        if (picture)
            for (std::uint32_t &pixel : picture->rgba)
                if ((pixel & 0xFFFFFFu) == 0xFF00FFu) pixel = 0u;
    };
    const std::optional<std::string> bytes = read_disc_file(file);
    if (!bytes) return std::nullopt;
    if (lower(file.name).ends_with(".bmp")) {
        if (format != nullptr) {
            const unsigned bits = bytes->size() > 29u ? static_cast<unsigned char>((*bytes)[28]) : 0u;
            *format = "BMP, " + std::to_string(bits) + "-bit";
        }
        std::optional<ModelTexture> picture = decode_bmp(*bytes);
        key(picture);
        return picture;
    }
    std::optional<ModelTexture> texture = decode_texture(*bytes);
    // Stored bottom row first (the game's quads put v = 0 at the bottom): upright for people.
    if (texture)
        for (int y = 0; y < texture->height / 2; ++y)
            std::swap_ranges(texture->rgba.begin() + static_cast<std::ptrdiff_t>(y) * texture->width,
                             texture->rgba.begin() + static_cast<std::ptrdiff_t>(y + 1) * texture->width,
                             texture->rgba.begin() + static_cast<std::ptrdiff_t>(texture->height - 1 - y) * texture->width);
    key(texture);
    if (texture && format != nullptr && bytes->size() >= 16u) {
        const unsigned kind = static_cast<unsigned char>((*bytes)[8]) & 0xFu;
        const unsigned palette_bytes = static_cast<unsigned char>((*bytes)[12]) | static_cast<unsigned char>((*bytes)[13]) << 8;
        const bool rgb565 = static_cast<unsigned char>((*bytes)[14]) == 1u;
        const unsigned colours = palette_bytes / (rgb565 ? 2u : 4u);
        *format = kind == 7u ? "8-bit, " + std::to_string(colours) + " colours"
                : kind == 8u ? "4-bit, " + std::to_string(colours) + " colours"
                             : std::string("16-bit (4444)");
    }
    return texture;
}

TextureLibrary::TextureLibrary(fs::path pkg_folder) : folder_(std::move(pkg_folder)) {
    thread_ = std::thread([this] { scan(); });
}
TextureLibrary::~TextureLibrary() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void TextureLibrary::scan() {
    std::map<std::string, TextureEntry> found;
    std::vector<std::pair<std::string, SpriteSheet>> sheets;  // texture name, sheet
    const std::vector<fs::path> pkgs = package_files(folder_);
    for (std::size_t i = 0u; i < pkgs.size(); ++i) {
        if (stop_) return;
        for (const DiscFile &file : package_table(pkgs[i])) {
            const std::string name = lower(file.name);
            if (name.ends_with(".rtf") || name.ends_with(".bmp")) {
                TextureEntry &entry = found[name];
                entry.name = name;
                entry.files.push_back(file);
            } else if (name.ends_with(".spx")) {
                const std::optional<std::string> bytes = read_disc_file(file);
                std::string texture;
                std::optional<SpriteSheet> sheet = bytes ? decode_sheet(*bytes, texture) : std::nullopt;
                if (!sheet || texture.empty()) continue;
                sheet->name = file.name;
                sheet->package = pkgs[i].filename().string();
                sheets.emplace_back(texture, std::move(*sheet));
            }
        }
        progress_ = static_cast<float>(i + 1u) / static_cast<float>(pkgs.size());
    }
    for (auto &[texture, sheet] : sheets) {
        const auto entry = found.find(texture);
        if (entry == found.end()) continue;
        // One sheet per name: the same sprite sheet is in many packages.
        if (std::none_of(entry->second.sheets.begin(), entry->second.sheets.end(),
                         [&](const SpriteSheet &s) { return lower(s.name) == lower(sheet.name); }))
            entry->second.sheets.push_back(std::move(sheet));
    }
    entries_.reserve(found.size());
    for (auto &[name, entry] : found) entries_.push_back(std::move(entry));
    progress_ = 1.f;
    ready_ = true;
}

}  // namespace oceancrab
