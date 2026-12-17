#pragma once
// The game's packages (USRDIR/pkg/*.pkg), read and written on the host.
//   "pkg\0", 0, entry count, 1, total size, total stored size, largest size,
//   largest stored size, 3, 0, 0, 0; then 0x34-byte entries (name[0x20],
//   index | 0x10000 when gzip, size, stored size, offset, 0) and the data.
// The entries are sorted by name in upper case: the game finds files by binary
// search with that order ("jlyfsh" < "jly_"), so a package sorted otherwise
// loses files. Data is gzip or raw.

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace spongebob {

struct PkgFile {
    std::string name;
    std::string data;    // as stored (gzip or raw)
    std::uint32_t size;  // unpacked
};

// Every entry of `pkg` (empty if it is not a package).
[[nodiscard]] std::vector<PkgFile> pkg_read(const std::filesystem::path &pkg);

// The package bytes, entries sorted as the game expects.
[[nodiscard]] std::string pkg_build(std::vector<PkgFile> files);

// A file's contents: gunzipped, or as is when stored raw. Empty optional if the
// gzip is broken.
[[nodiscard]] std::optional<std::string> pkg_unpack(const PkgFile &file);

// A file to store, gzipped (fixed-Huffman deflate: the game reads the whole
// package into memory, so stored blocks would not fit for big packages).
[[nodiscard]] PkgFile pkg_pack(std::string name, const std::string &contents);

// Raw deflate (RFC 1951) of `in`: one fixed-Huffman block with LZ77 matches.
[[nodiscard]] std::string deflate_fixed(const std::string &in);

void put_le32(std::string &out, std::uint32_t value);
void put_le16(std::string &out, std::uint16_t value);
void put_float(std::string &out, float value);
[[nodiscard]] std::uint32_t get_le32(const std::string &bytes, std::size_t at);
[[nodiscard]] float get_float(const std::string &bytes, std::size_t at);

}  // namespace spongebob
