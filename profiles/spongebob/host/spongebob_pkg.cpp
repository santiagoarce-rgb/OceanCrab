#include "spongebob_pkg.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstring>
#include <fstream>
#include <iterator>

namespace spongebob {
namespace {

std::uint32_t crc32(const std::string &data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char c : data) {
        crc ^= static_cast<unsigned char>(c);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// RFC 1951 inflate (the packages' files are small; clarity over speed).
class Inflater {
public:
    explicit Inflater(const std::string &in, std::size_t at) : in_(in), byte_(at) {}

    bool run(std::string &out) {
        for (bool last = false; !last;) {
            last = bits(1) != 0u;
            const std::uint32_t type = bits(2);
            if (failed_) return false;
            if (type == 0u) {
                if (bit_ != 0u) {  // to the next byte boundary
                    bit_ = 0u;
                    ++byte_;
                }
                if (byte_ + 4u > in_.size()) return false;
                const std::uint32_t length = static_cast<unsigned char>(in_[byte_]) |
                                             (static_cast<unsigned char>(in_[byte_ + 1u]) << 8u);
                byte_ += 4u;
                if (byte_ + length > in_.size()) return false;
                out.append(in_, byte_, length);
                byte_ += length;
            } else if (type == 1u) {
                Huffman literal, distance;
                std::array<std::uint8_t, 288> lengths{};
                std::fill(lengths.begin(), lengths.begin() + 144, 8);
                std::fill(lengths.begin() + 144, lengths.begin() + 256, 9);
                std::fill(lengths.begin() + 256, lengths.begin() + 280, 7);
                std::fill(lengths.begin() + 280, lengths.end(), 8);
                literal.build(lengths.data(), 288);
                std::array<std::uint8_t, 30> distances{};
                distances.fill(5);
                distance.build(distances.data(), 30);
                if (!codes(out, literal, distance)) return false;
            } else if (type == 2u) {
                Huffman literal, distance;
                if (!dynamic(literal, distance) || !codes(out, literal, distance)) return false;
            } else {
                return false;
            }
        }
        return !failed_;
    }

private:
    struct Huffman {
        std::array<std::uint16_t, 16> count{};
        std::array<std::uint16_t, 320> symbol{};
        void build(const std::uint8_t *lengths, int n) {
            count.fill(0);
            for (int i = 0; i < n; ++i) ++count[lengths[i]];
            count[0] = 0;
            std::array<std::uint16_t, 16> offset{};
            for (int len = 1; len < 15; ++len) offset[len + 1] = static_cast<std::uint16_t>(offset[len] + count[len]);
            for (int i = 0; i < n; ++i)
                if (lengths[i] != 0) symbol[offset[lengths[i]]++] = static_cast<std::uint16_t>(i);
        }
    };

    std::uint32_t bits(std::uint32_t n) {
        std::uint32_t value = 0u;
        for (std::uint32_t i = 0u; i < n; ++i) {
            if (byte_ >= in_.size()) {
                failed_ = true;
                return 0u;
            }
            value |= ((static_cast<unsigned char>(in_[byte_]) >> bit_) & 1u) << i;
            if (++bit_ == 8u) {
                bit_ = 0u;
                ++byte_;
            }
        }
        return value;
    }

    int decode(const Huffman &h) {
        int code = 0, first = 0, index = 0;
        for (int len = 1; len <= 15; ++len) {
            code |= static_cast<int>(bits(1));
            const int count = h.count[len];
            if (code - count < first) return h.symbol[index + (code - first)];
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        failed_ = true;
        return -1;
    }

    bool dynamic(Huffman &literal, Huffman &distance) {
        const int nlen = static_cast<int>(bits(5)) + 257, ndist = static_cast<int>(bits(5)) + 1;
        const int ncode = static_cast<int>(bits(4)) + 4;
        if (nlen > 286 || ndist > 30) return false;
        static constexpr std::array<int, 19> kOrder{16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
        std::array<std::uint8_t, 320> lengths{};
        for (int i = 0; i < ncode; ++i) lengths[kOrder[i]] = static_cast<std::uint8_t>(bits(3));
        Huffman code_lengths;
        code_lengths.build(lengths.data(), 19);
        lengths.fill(0);
        for (int i = 0; i < nlen + ndist;) {
            const int symbol = decode(code_lengths);
            if (symbol < 0) return false;
            if (symbol < 16) {
                lengths[i++] = static_cast<std::uint8_t>(symbol);
                continue;
            }
            std::uint8_t value = 0;
            int repeat = 0;
            if (symbol == 16) {
                if (i == 0) return false;
                value = lengths[i - 1];
                repeat = 3 + static_cast<int>(bits(2));
            } else if (symbol == 17) {
                repeat = 3 + static_cast<int>(bits(3));
            } else {
                repeat = 11 + static_cast<int>(bits(7));
            }
            if (i + repeat > nlen + ndist) return false;
            while (repeat-- > 0) lengths[i++] = value;
        }
        literal.build(lengths.data(), nlen);
        distance.build(lengths.data() + nlen, ndist);
        return !failed_;
    }

    bool codes(std::string &out, const Huffman &literal, const Huffman &distance) {
        static constexpr std::array<int, 29> kLengthBase{3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                                         31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
        static constexpr std::array<int, 29> kLengthExtra{0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                          2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
        static constexpr std::array<int, 30> kDistanceBase{1,    2,    3,    4,    5,    7,     9,     13,    17,  25,
                                                           33,   49,   65,   97,   129,  193,   257,   385,   513, 769,
                                                           1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
        static constexpr std::array<int, 30> kDistanceExtra{0, 0, 0, 0, 1, 1, 2,  2,  3,  3,  4,  4,  5,  5,  6,
                                                            6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
        for (;;) {
            const int symbol = decode(literal);
            if (symbol < 0 || failed_) return false;
            if (symbol < 256) {
                out.push_back(static_cast<char>(symbol));
            } else if (symbol == 256) {
                return true;
            } else {
                const int index = symbol - 257;
                if (index >= 29) return false;
                const int length = kLengthBase[index] + static_cast<int>(bits(kLengthExtra[index]));
                const int dsymbol = decode(distance);
                if (dsymbol < 0 || dsymbol >= 30) return false;
                const std::size_t back = static_cast<std::size_t>(kDistanceBase[dsymbol]) + bits(kDistanceExtra[dsymbol]);
                if (back > out.size()) return false;
                for (int i = 0; i < length; ++i) out.push_back(out[out.size() - back]);
            }
        }
    }

    const std::string &in_;
    std::size_t byte_;
    std::uint32_t bit_ = 0u;
    bool failed_ = false;
};

}  // namespace

void put_le32(std::string &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xFFu));
}

void put_le16(std::string &out, std::uint16_t value) {
    out.push_back(static_cast<char>(value & 0xFFu));
    out.push_back(static_cast<char>(value >> 8u));
}

void put_float(std::string &out, float value) {
    std::uint32_t bits = 0u;
    std::memcpy(&bits, &value, sizeof(bits));
    put_le32(out, bits);
}

std::uint32_t get_le32(const std::string &bytes, std::size_t at) {
    std::uint32_t value = 0u;
    for (int i = 3; i >= 0; --i) value = (value << 8u) | static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(i)]);
    return value;
}

float get_float(const std::string &bytes, std::size_t at) {
    const std::uint32_t bits = get_le32(bytes, at);
    float value = 0.0f;
    std::memcpy(&value, &bits, sizeof(value));
    return value;
}

std::vector<PkgFile> pkg_read(const std::filesystem::path &pkg) {
    std::ifstream in(pkg, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<PkgFile> files;
    if (bytes.size() < 0x30u || bytes.compare(0u, 4u, std::string("pkg\0", 4u)) != 0) return files;
    const std::uint32_t count = get_le32(bytes, 8u);
    for (std::uint32_t i = 0u; i < count && 0x30u + (i + 1u) * 0x34u <= bytes.size(); ++i) {
        const std::size_t entry = 0x30u + i * 0x34u;
        const std::string name(bytes.c_str() + entry, ::strnlen(bytes.c_str() + entry, 0x20u));
        const std::uint32_t size = get_le32(bytes, entry + 0x24u), stored = get_le32(bytes, entry + 0x28u);
        const std::uint32_t offset = get_le32(bytes, entry + 0x2Cu);
        if (static_cast<std::uint64_t>(offset) + stored > bytes.size()) return {};
        files.push_back(PkgFile{name, bytes.substr(offset, stored), size});
    }
    return files;
}

std::string pkg_build(std::vector<PkgFile> files) {
    const auto upper = [](std::string name) {
        for (char &c : name) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
        return name;
    };
    std::sort(files.begin(), files.end(), [&](const PkgFile &a, const PkgFile &b) { return upper(a.name) < upper(b.name); });
    std::uint32_t total = 0u, stored = 0u, largest = 0u, largest_stored = 0u;
    for (const PkgFile &file : files) {
        total += file.size;
        stored += static_cast<std::uint32_t>(file.data.size());
        largest = std::max(largest, file.size);
        largest_stored = std::max(largest_stored, static_cast<std::uint32_t>(file.data.size()));
    }
    std::string out("pkg\0", 4u);
    for (const std::uint32_t value : {0u, static_cast<std::uint32_t>(files.size()), 1u, total, stored, largest,
                                      largest_stored, 3u, 0u, 0u, 0u})
        put_le32(out, value);
    std::uint32_t offset = static_cast<std::uint32_t>(0x30u + files.size() * 0x34u);
    for (std::size_t i = 0u; i < files.size(); ++i) {
        std::string name = files[i].name;
        name.resize(0x20u, '\0');
        out += name;
        const bool gzip = files[i].data.starts_with("\x1F\x8B");
        for (const std::uint32_t value : {static_cast<std::uint32_t>(i) | (gzip ? 0x10000u : 0u), files[i].size,
                                          static_cast<std::uint32_t>(files[i].data.size()), offset, 0u})
            put_le32(out, value);
        offset += static_cast<std::uint32_t>(files[i].data.size());
    }
    for (const PkgFile &file : files) out += file.data;
    return out;
}

std::optional<std::string> pkg_unpack(const PkgFile &file) {
    const std::string &data = file.data;
    if (!data.starts_with("\x1F\x8B")) return data;
    // gzip: 10-byte header (+ the optional fields the flags name), deflate, crc, size.
    if (data.size() < 18u || data[2] != '\x08') return std::nullopt;
    const auto flags = static_cast<unsigned char>(data[3]);
    std::size_t at = 10u;
    if ((flags & 0x04u) != 0u) at += 2u + (static_cast<unsigned char>(data[at]) | (static_cast<unsigned char>(data[at + 1u]) << 8u));
    for (const unsigned flag : {0x08u, 0x10u})
        if ((flags & flag) != 0u) at = data.find('\0', at) + 1u;
    if ((flags & 0x02u) != 0u) at += 2u;
    std::string out;
    out.reserve(file.size);
    if (at >= data.size() || !Inflater(data, at).run(out)) return std::nullopt;
    if (out.size() != get_le32(data, data.size() - 4u) || crc32(out) != get_le32(data, data.size() - 8u))
        return std::nullopt;
    return out;
}

namespace {

// RFC 1951 with the fixed Huffman codes and greedy LZ77 (3-byte hash chains in a
// 32 KiB window): enough for the game's bitmaps and meshes, which repeat a lot.
class BitWriter {
public:
    explicit BitWriter(std::string &out) : out_(out) {}
    void bits(std::uint32_t value, int count) {  // LSB first
        buffer_ |= static_cast<std::uint64_t>(value) << filled_;
        filled_ += count;
        while (filled_ >= 8) {
            out_.push_back(static_cast<char>(buffer_ & 0xFFu));
            buffer_ >>= 8;
            filled_ -= 8;
        }
    }
    void code(std::uint32_t value, int count) {  // Huffman codes go MSB first
        std::uint32_t reversed = 0u;
        for (int i = 0; i < count; ++i) reversed |= ((value >> i) & 1u) << (count - 1 - i);
        bits(reversed, count);
    }
    void flush() {
        if (filled_ > 0) out_.push_back(static_cast<char>(buffer_ & 0xFFu));
        buffer_ = 0u;
        filled_ = 0;
    }

private:
    std::string &out_;
    std::uint64_t buffer_ = 0u;
    int filled_ = 0;
};

void fixed_literal(BitWriter &out, std::uint32_t symbol) {
    if (symbol < 144u) out.code(0x30u + symbol, 8);
    else if (symbol < 256u) out.code(0x190u + symbol - 144u, 9);
    else if (symbol < 280u) out.code(symbol - 256u, 7);
    else out.code(0xC0u + symbol - 280u, 8);
}

constexpr std::uint16_t kLengthBase[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                           31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
constexpr std::uint8_t kLengthExtra[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
constexpr std::uint16_t kDistanceBase[30] = {1,   2,   3,   4,   5,   7,    9,    13,   17,   25,   33,   49,   65,    97,    129,
                                             193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097, 6145, 8193, 12289, 16385, 24577};
constexpr std::uint8_t kDistanceExtra[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};

void fixed_match(BitWriter &out, std::uint32_t length, std::uint32_t distance) {
    int l = 28;
    while (kLengthBase[l] > length) --l;
    fixed_literal(out, 257u + static_cast<std::uint32_t>(l));
    out.bits(length - kLengthBase[l], kLengthExtra[l]);
    int d = 29;
    while (kDistanceBase[d] > distance) --d;
    out.code(static_cast<std::uint32_t>(d), 5);
    out.bits(distance - kDistanceBase[d], kDistanceExtra[d]);
}


}  // namespace

std::string deflate_fixed(const std::string &in) {
    constexpr std::size_t kWindow = 32768u, kHashSize = 1u << 15, kMaxChain = 64u;
    std::string out;
    BitWriter writer(out);
    writer.bits(1u, 1);  // BFINAL
    writer.bits(1u, 2);  // fixed Huffman
    std::vector<std::int32_t> head(kHashSize, -1), previous(in.size(), -1);
    const auto byte = [&](std::size_t at) { return static_cast<std::uint8_t>(in[at]); };
    const auto hash = [&](std::size_t at) {
        return ((byte(at) << 10) ^ (byte(at + 1u) << 5) ^ byte(at + 2u)) & (kHashSize - 1u);
    };
    const auto insert = [&](std::size_t at) {
        if (at + 2u >= in.size()) return;
        const std::size_t h = hash(at);
        previous[at] = head[h];
        head[h] = static_cast<std::int32_t>(at);
    };
    std::size_t at = 0u;
    while (at < in.size()) {
        std::size_t best_length = 0u, best_distance = 0u;
        if (at + 2u < in.size()) {
            std::int32_t candidate = head[hash(at)];
            const std::size_t limit = std::min<std::size_t>(258u, in.size() - at);
            for (std::size_t chain = 0u; candidate >= 0 && chain < kMaxChain; ++chain) {
                const std::size_t from = static_cast<std::size_t>(candidate);
                if (at - from > kWindow) break;
                std::size_t length = 0u;
                while (length < limit && in[from + length] == in[at + length]) ++length;
                if (length > best_length) {
                    best_length = length;
                    best_distance = at - from;
                    if (length == limit) break;
                }
                candidate = previous[from];
            }
        }
        if (best_length >= 3u) {
            fixed_match(writer, static_cast<std::uint32_t>(best_length), static_cast<std::uint32_t>(best_distance));
            for (std::size_t i = 0u; i < best_length; ++i) insert(at + i);
            at += best_length;
        } else {
            fixed_literal(writer, byte(at));
            insert(at);
            ++at;
        }
    }
    fixed_literal(writer, 256u);  // end of block
    writer.flush();
    return out;
}

PkgFile pkg_pack(std::string name, const std::string &contents) {
    std::string out("\x1F\x8B\x08\0\0\0\0\0\0\x0B", 10u);
    out += deflate_fixed(contents);
    put_le32(out, crc32(contents));
    put_le32(out, static_cast<std::uint32_t>(contents.size()));
    return PkgFile{std::move(name), std::move(out), static_cast<std::uint32_t>(contents.size())};
}

}  // namespace spongebob
