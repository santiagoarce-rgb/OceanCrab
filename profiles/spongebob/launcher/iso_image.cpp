#include "iso_image.hpp"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <stdexcept>

namespace oceancrab {
namespace {

constexpr std::uint32_t kSector = 2048u;

std::uint32_t le32(const std::uint8_t *data) {
    return data[0] | (static_cast<std::uint32_t>(data[1]) << 8u) | (static_cast<std::uint32_t>(data[2]) << 16u) |
           (static_cast<std::uint32_t>(data[3]) << 24u);
}

bool same_name(const std::string &a, const std::string &b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(), [](unsigned char x, unsigned char y) {
        return std::toupper(x) == std::toupper(y);
    });
}

// Names become paths on the player's disk.
bool safe_name(const std::string &name) {
    return !name.empty() && name != "." && name != ".." &&
           std::none_of(name.begin(), name.end(), [](unsigned char c) { return c < 0x20u || c == '/' || c == '\\'; });
}

}  // namespace

IsoImage::IsoImage(const std::filesystem::path &path) : stream_(path, std::ios::binary) {
    if (!stream_) throw std::runtime_error("Cannot open " + path.string());
    size_ = std::filesystem::file_size(path);
    std::uint8_t start[4]{};
    if (read_at(0u, start, sizeof start) && std::memcmp(start, "CISO", 4) == 0)
        throw std::runtime_error("This is a compressed image (.cso). Convert it to .iso first.");
    std::vector<std::uint8_t> volume(kSector);
    if (!read_at(16u * kSector, volume.data(), volume.size()) || std::memcmp(volume.data() + 1, "CD001", 5) != 0)
        throw std::runtime_error("This file is not a disc image (.iso).");
    scan(le32(&volume[158]), le32(&volume[166]), "", 0);
}

bool IsoImage::read_at(std::uint64_t offset, std::uint8_t *data, std::size_t size) {
    if (offset > size_ || size > size_ - offset) return false;
    stream_.clear();
    stream_.seekg(static_cast<std::streamoff>(offset));
    stream_.read(reinterpret_cast<char *>(data), static_cast<std::streamsize>(size));
    return static_cast<std::size_t>(stream_.gcount()) == size;
}

void IsoImage::scan(std::uint32_t sector, std::uint32_t size, const std::string &prefix, int depth) {
    if (depth > 16 || size > 16u * 1024u * 1024u) return;
    std::vector<std::uint8_t> data(size);
    if (!read_at(static_cast<std::uint64_t>(sector) * kSector, data.data(), data.size())) return;
    for (std::size_t offset = 0u; offset < data.size();) {
        const std::uint8_t length = data[offset];
        if (length == 0u) {  // records do not cross sectors
            offset = (offset / kSector + 1u) * kSector;
            continue;
        }
        if (length < 34u || offset + length > data.size()) return;
        const std::uint8_t *record = &data[offset];
        offset += length;
        const std::uint8_t name_length = record[32];
        if (33u + name_length > length) return;
        std::string name(reinterpret_cast<const char *>(record + 33), name_length);
        name = name.substr(0u, name.find(';'));
        if (!safe_name(name)) continue;  // also "." and "..", stored as \0 and \1
        const std::string full = prefix + name;
        if ((record[25] & 2u) != 0u) scan(le32(record + 2), le32(record + 10), full + "/", depth + 1);
        else files_.push_back(File{full, le32(record + 2), le32(record + 10)});
    }
}

const IsoImage::File *IsoImage::find(const std::string &path) const {
    for (const File &file : files_)
        if (same_name(file.path, path)) return &file;
    return nullptr;
}

std::vector<std::uint8_t> IsoImage::read(const File &file) {
    std::vector<std::uint8_t> data(file.size);
    if (!read_at(static_cast<std::uint64_t>(file.sector) * kSector, data.data(), data.size())) data.clear();
    return data;
}

bool IsoImage::extract(const File &file, const std::filesystem::path &destination) {
    std::filesystem::create_directories(destination.parent_path());
    std::ofstream out(destination, std::ios::binary | std::ios::trunc);
    std::vector<std::uint8_t> block(1024u * 1024u);
    std::uint64_t offset = static_cast<std::uint64_t>(file.sector) * kSector;
    for (std::uint32_t left = file.size; left > 0u;) {
        const std::size_t count = std::min<std::size_t>(left, block.size());
        if (!read_at(offset, block.data(), count)) return false;
        out.write(reinterpret_cast<const char *>(block.data()), static_cast<std::streamsize>(count));
        offset += count;
        left -= static_cast<std::uint32_t>(count);
    }
    out.close();
    return static_cast<bool>(out);
}

}  // namespace oceancrab
