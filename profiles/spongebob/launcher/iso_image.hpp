#pragma once
// Read-only ISO 9660 (the format of a UMD image).

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <map>
#include <string>
#include <vector>

namespace oceancrab {

class IsoImage {
public:
    struct File {
        std::string path;  // as on the disc, "PSP_GAME/USRDIR/..."
        std::uint32_t sector{};
        std::uint32_t size{};
    };

    // Throws std::runtime_error with a message for the player.
    explicit IsoImage(const std::filesystem::path &path);

    [[nodiscard]] const std::vector<File> &files() const noexcept { return files_; }
    [[nodiscard]] const File *find(const std::string &path) const;  // ignores case
    [[nodiscard]] std::vector<std::uint8_t> read(const File &file);
    // False when the file could not be copied whole.
    bool extract(const File &file, const std::filesystem::path &destination);

private:
    void scan(std::uint32_t sector, std::uint32_t size, const std::string &prefix, int depth);
    bool read_at(std::uint64_t offset, std::uint8_t *data, std::size_t size);

    std::ifstream stream_;
    std::uint64_t size_{};
    std::vector<File> files_;
};

}  // namespace oceancrab
