#include "spongebob_level.hpp"

#include "game/spongebob_player.hpp"
#include "spongebob_guest_call.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <fstream>
#include <iterator>
#include <vector>
#include <cstring>
#include <iostream>

namespace spongebob {
namespace {

constexpr std::array kLevels{
    LevelInfo{"hub", "Home Sweet Home!", 0},
    LevelInfo{"sl01", "Fun times jellyfishing with Patrick", 1},
    LevelInfo{"sl02", "Meeting Sandy Cheeks!", 2},
    LevelInfo{"sl03", "Bikini Bottom", 3},
    LevelInfo{"sbb1", "Pretending to be tuff with Patrick", 4},
    LevelInfo{"sl04", "Becoming a FRY COOK!!!", 5},
    LevelInfo{"sl05", "Santa! Santa!! SANTA!!!", 6},
    LevelInfo{"sl06", "Meeting Mermaidman and Barnacleboy!", 7},
    LevelInfo{"sbb2", "Squidward's first yummy Krabby Patty", 8},
    LevelInfo{"sl07", "24 hours of Fun at the Krusty Krab with Squidward", 9},
    LevelInfo{"sl08", "Kara-TAY with Sandy!", 10},
    LevelInfo{"sl09", "Krusty Krab", 11},
    LevelInfo{"sbb3", "Hey that's not your formula, Plankton!", 12},
    // Unused levels on the disc (NOTES.md, 2026-12-15): no level_<code>.lua
    // loads them and the EBOOT never names them. level1/2/3 are other builds of
    // st01/dkf1/dbb1 (same scene, a few entities more or fewer).
    LevelInfo{"st01", "st01: grass and bubbles (test level)", kUnusedLevel},
    LevelInfo{"dkf1", "dkf1: kelp forest", kUnusedLevel},
    LevelInfo{"dbb1", "dbb1: city streets", kUnusedLevel},
    LevelInfo{"level1", "level1: other build of st01", kUnusedLevel},
    LevelInfo{"level2", "level2: other build of dkf1", kUnusedLevel},
    LevelInfo{"level3", "level3: other build of dbb1", kUnusedLevel},
};

constexpr std::uint32_t kModeManagerPtr = 0x08A825D4u;
constexpr std::uint32_t kManagerFirstMode = 0x10u;
constexpr std::uint32_t kModeNext = 0x08u;
constexpr std::uint32_t kModeId = 0x14u;
constexpr std::uint32_t kMainGameId = 7u;
constexpr std::uint32_t kMainGameVtable = 0x08A77BC0u;
constexpr std::uint32_t kLeaveSlot = 4u;              // vfunc_04: fade out, leave
constexpr std::uint32_t kMainGameDeath = 0x344u;      // 0 playing, 1 dying, 2 reloading the checkpoint
constexpr std::uint32_t kMainGameNextMode = 0x358u;    // the mode after this one leaves (7 while playing)
constexpr std::uint32_t kLayerStatus = 0x10u;          // CLayerBase: 128 = leaving (vfunc_04)
constexpr std::uint32_t kLayerLeaving = 128u;
constexpr std::uint32_t kSessionSpawn = 0x06Cu;       // Game.SetNextLevelSpawn
constexpr const char *kStartSpawn = "sb_spawn01";
constexpr std::uint32_t kSessionBusy = 0x110u;        // byte: the death handling waits while set

bool readable(psprecomp::GuestMemory &mem, std::uint32_t address, std::uint32_t size) {
    return address != 0u && mem.raw_pointer(address, size) != nullptr;
}

}  // namespace

std::span<const LevelInfo> level_list() noexcept { return kLevels; }

const LevelInfo *level_info(const std::string &code) noexcept {
    for (const LevelInfo &level : kLevels)
        if (code == level.code) return &level;
    return nullptr;
}

std::uint32_t level_main_game(psprecomp::GuestMemory &mem) noexcept {
    const std::uint32_t manager = mem.load32(kModeManagerPtr);
    if (!readable(mem, manager, 0x30u)) return 0u;
    std::uint32_t mode = mem.load32(manager + kManagerFirstMode);
    for (int guard = 0; readable(mem, mode, 0x400u) && guard < 64; ++guard, mode = mem.load32(mode + kModeNext))
        if (mem.load32(mode + kModeId) == kMainGameId)
            return mem.load32(mode) == kMainGameVtable ? mode : 0u;
    return 0u;
}

bool level_can_change(psprecomp::GuestMemory &mem) noexcept {
    const std::uint32_t mode = level_main_game(mem);
    const std::uint32_t session = mem.load32(game::kGameSessionPtr);
    return mode != 0u && readable(mem, session, 0x200u) && game::find_player(mem) != 0u &&
           mem.load32(mode + kMainGameDeath) == 0u && mem.load32(mode + kLayerStatus) != kLayerLeaving;
}

bool level_reset_checkpoint(psprecomp::GuestMemory &mem) {
    if (!level_can_change(mem)) {
        std::cerr << "[level] checkpoint: not now (no level, dying or loading)\n";
        return false;
    }
    const std::uint32_t mode = level_main_game(mem);
    // Straight to the reload step: no death timer, no life taken.
    mem.store32(mode + kMainGameDeath, 2u);
    std::cerr << "[level] back to the last checkpoint"
              << (mem.load8(mem.load32(game::kGameSessionPtr) + kSessionBusy) != 0u ? " (after the cutscene)" : "")
              << "\n";
    return true;
}

namespace {

// pkg/*.pkg: "pkg\0", 0, entry count, 1, total size, total stored size, largest
// size, largest stored size, 3, 0, 0, 0; then 0x34-byte entries sorted by name
// (name[0x20], index | 0x10000 when gzip, size, stored size, offset, 0).
struct PkgFile {
    std::string name;
    std::string data;  // as stored
    std::uint32_t size;
};

std::uint32_t le32(const std::string &bytes, std::size_t at) {
    std::uint32_t value = 0u;
    for (int i = 3; i >= 0; --i) value = (value << 8u) | static_cast<unsigned char>(bytes[at + static_cast<std::size_t>(i)]);
    return value;
}

void put32(std::string &out, std::uint32_t value) {
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (8 * i)) & 0xFFu));
}

// Every entry of `pkg` (empty if it is not a package).
std::vector<PkgFile> pkg_read(const std::filesystem::path &pkg) {
    std::ifstream in(pkg, std::ios::binary);
    const std::string bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    std::vector<PkgFile> files;
    if (bytes.size() < 0x30u || bytes.compare(0u, 4u, std::string("pkg\0", 4u)) != 0) return files;
    const std::uint32_t count = le32(bytes, 8u);
    for (std::uint32_t i = 0u; i < count && 0x30u + (i + 1u) * 0x34u <= bytes.size(); ++i) {
        const std::size_t entry = 0x30u + i * 0x34u;
        const std::string name(bytes.c_str() + entry, ::strnlen(bytes.c_str() + entry, 0x20u));
        const std::uint32_t size = le32(bytes, entry + 0x24u), stored = le32(bytes, entry + 0x28u);
        const std::uint32_t offset = le32(bytes, entry + 0x2Cu);
        if (static_cast<std::uint64_t>(offset) + stored > bytes.size()) return {};
        files.push_back(PkgFile{name, bytes.substr(offset, stored), size});
    }
    return files;
}

std::string pkg_build(std::vector<PkgFile> files) {
    // The game finds files by binary search, comparing in upper case ("jlyfsh" < "jly_").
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
        put32(out, value);
    std::uint32_t offset = static_cast<std::uint32_t>(0x30u + files.size() * 0x34u);
    for (std::size_t i = 0u; i < files.size(); ++i) {
        std::string name = files[i].name;
        name.resize(0x20u, '\0');
        out += name;
        for (const std::uint32_t value : {static_cast<std::uint32_t>(i) | (files[i].data.starts_with("\x1F\x8B") ? 0x10000u : 0u),
                                          files[i].size,
                                          static_cast<std::uint32_t>(files[i].data.size()), offset, 0u})
            put32(out, value);
        offset += static_cast<std::uint32_t>(files[i].data.size());
    }
    for (const PkgFile &file : files) out += file.data;
    return out;
}

// gzip without compressing (stored deflate blocks), as the packages keep files.
std::string gzip_stored(const std::string &data) {
    std::uint32_t crc = 0xFFFFFFFFu;
    for (const char c : data) {
        crc ^= static_cast<unsigned char>(c);
        for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1u) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    std::string out("\x1F\x8B\x08\0\0\0\0\0\0\x0B", 10u);
    std::size_t at = 0u;
    do {
        const std::size_t length = std::min<std::size_t>(data.size() - at, 0xFFFFu);
        out.push_back(at + length == data.size() ? '\x01' : '\0');
        for (const std::uint32_t half : {static_cast<std::uint32_t>(length), static_cast<std::uint32_t>(~length & 0xFFFFu)}) {
            out.push_back(static_cast<char>(half & 0xFFu));
            out.push_back(static_cast<char>(half >> 8u));
        }
        out.append(data, at, length);
        at += length;
    } while (at < data.size());
    put32(out, ~crc);
    put32(out, static_cast<std::uint32_t>(data.size()));
    return out;
}

// Octree collision scene: "<level>.ocs" holds the tree and "<level>.ocd" its
// vertices (3 floats each). .ocs: a 0x44-byte header (0, tag 0x9A2B5F66, nodes,
// 0, 0, vertices, 0, triangle references, triangles, zeros), nodes of 0x30 bytes
// (u16 first reference, u8 depth, u8 slot in the parent, u32 references,
// u16 children[8] (0xFFFF none), float min[3], max[3]), triangles of 8 bytes
// (u16 0xFACE, u16 vertex[3]) and the references (u16 triangle). This one is a
// single empty node and one vertex: no world collision from the octree.
std::string empty_ocs() {
    std::string ocs;
    for (const std::uint32_t value : {0u, 0x9A2B5F66u, 1u, 0u, 0u, 1u, 0u, 0u, 0u}) put32(ocs, value);
    ocs.resize(0x44u, '\0');
    put32(ocs, 0u);  // first reference, depth 0, slot 0
    put32(ocs, 0u);  // no references
    ocs.append(16u, '\xFF');
    ocs.append(24u, '\0');
    return ocs;
}

}  // namespace

namespace {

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
// new player code finds that one and never makes the real player. In the copy
// of the level it becomes a SpawnPoint named sb_spawn01 at the same place.
// An .ent: 2 words, position, rotation (radians), scale, class[0x20], name.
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
    const auto put_float = [&](float value) {
        std::uint32_t bits = 0u;
        std::memcpy(&bits, &value, sizeof(bits));
        put32(ent, bits);
    };
    put32(ent, 0u);
    put32(ent, 0u);
    for (const float value : {spawn.x, spawn.y, spawn.z, 0.0f, spawn.yaw, 0.0f, 1.0f, 1.0f, 1.0f}) put_float(value);
    for (const std::string text : {std::string("SpawnPoint"), std::string(kStartSpawn)}) {
        std::string field = text;
        field.resize(0x20u, '\0');
        ent += field;
    }
    ent.resize(212u, '\0');
    return ent;
}

// Writes `files` as a package in the temporary folder once; later calls reuse it.
std::filesystem::path write_package(const std::string &file_name, const std::vector<PkgFile> &files) {
    std::error_code error;
    const std::filesystem::path folder = std::filesystem::temp_directory_path(error) / "oceancrab-cut-levels";
    const std::filesystem::path built = folder / file_name;
    const std::string pkg = pkg_build(files);
    std::filesystem::create_directories(folder, error);
    std::ofstream out(built, std::ios::binary | std::ios::trunc);
    out.write(pkg.data(), static_cast<std::streamsize>(pkg.size()));
    if (!out) {
        std::cerr << "[level] could not write " << built.string() << "\n";
        return {};
    }
    std::cerr << "[level] built " << built.string() << "\n";
    return built;
}

}  // namespace

std::filesystem::path level_file_stand_in(const psprecomp::Runtime &rt, const std::string &guest_path) {
    std::string lower = guest_path;
    for (char &c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    // The level script: the cut levels never had one, and the loader stops
    // without it. A minimal one in source form (the game's Lua keeps its parser).
    for (const LevelInfo &level : kLevels) {
        const std::string script = "level_" + std::string(level.code) + ".lua";
        if (level.number != kUnusedLevel || !lower.ends_with(script)) continue;
        const std::size_t before = lower.size() - script.size();
        if (before != 0u && lower[before - 1u] != '/' && lower[before - 1u] != ':') continue;
        std::error_code error;
        const std::filesystem::path folder = std::filesystem::temp_directory_path(error) / "oceancrab-cut-levels";
        const std::filesystem::path path = folder / script;
        std::filesystem::create_directories(folder, error);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << "-- " << level.code << " was cut from the game and has no script of its own (OceanCrab).\n"
            << "function Setup()\n"
            << "  Print(\"OceanCrab: cut level " << level.code << "\")\n"
            << "end\n";
        return out ? path : std::filesystem::path{};
    }

    const std::size_t slash = lower.rfind("pkg/");
    if (slash == std::string::npos || (slash != 0u && lower[slash - 1u] != '/' && lower[slash - 1u] != ':')) return {};
    const std::string file = lower.substr(slash + 4u);
    const std::string folder = guest_path.substr(0u, slash + 4u);
    for (const LevelInfo &level : kLevels) {
        if (level.number != kUnusedLevel) continue;
        const std::string code = level.code;
        const bool scenery = file == code + "_bms.pkg";
        if (!scenery && file != code + ".pkg") continue;

        // Built once per run: the cache folder is rebuilt from the disc each time.
        static std::vector<std::pair<std::string, std::filesystem::path>> built;
        for (const auto &[name, path] : built)
            if (name == file) return path;
        std::vector<PkgFile> files = pkg_read(rt.translate_path(folder + code + ".pkg"));
        if (files.empty()) return {};
        if (scenery) {
            // Everything the level has: the .bms names meshes and textures that the
            // shipped levels keep in the _bms package, and this one in its own.
            const auto scene = std::find_if(files.begin(), files.end(),
                                            [](const PkgFile &entry) { return entry.name.ends_with("_scene.bms"); });
            if (scene == files.end()) {
                std::cerr << "[level] " << code << ".pkg has no *_scene.bms: the cut level cannot load\n";
                return {};
            }
            PkgFile bms = *scene;
            bms.name = code + ".bms";
            files.push_back(std::move(bms));
            const std::string ocs = empty_ocs();
            files.push_back(PkgFile{code + ".ocs", gzip_stored(ocs), static_cast<std::uint32_t>(ocs.size())});
            const std::string ocd(12u, '\0');
            files.push_back(PkgFile{code + ".ocd", gzip_stored(ocd), static_cast<std::uint32_t>(ocd.size())});
        } else {
            for (const CutSpawn &spawn : kCutSpawns) {
                if (code != spawn.level) continue;
                for (PkgFile &entry : files) {
                    if (entry.name != kOldPlayerEntity) continue;
                    const std::string ent = spawn_point_entity(spawn);
                    entry.data = gzip_stored(ent);
                    entry.size = static_cast<std::uint32_t>(ent.size());
                }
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
        }
        const std::filesystem::path path = write_package(file, files);
        if (!path.empty()) built.emplace_back(file, path);
        return path;
    }
    return {};
}

bool level_load(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller, std::size_t index) {
    auto &mem = rt.memory();
    if (index >= kLevels.size() || !level_can_change(mem)) {
        std::cerr << "[level] load: not now (no level, dying or loading)\n";
        return false;
    }
    const std::uint32_t mode = level_main_game(mem);
    const std::uint32_t session = mem.load32(game::kGameSessionPtr);
    // Every level starts at "sb_spawn01" (the session holds it in the hub and in
    // level 1 after New Game); an empty name finds no spawn point and crashes.
    char name[32]{}, spawn[32]{};
    std::strncpy(name, kLevels[index].code, sizeof(name) - 1u);
    std::strncpy(spawn, kStartSpawn, sizeof(spawn) - 1u);
    for (std::uint32_t i = 0u; i < sizeof(name); ++i) {
        mem.store8(session + game::kSessionLevelName + i, static_cast<std::uint8_t>(name[i]));
        mem.store8(session + kSessionSpawn + i, static_cast<std::uint8_t>(spawn[i]));
    }
    const GuestCallResult leave = host_call_guest(rt, caller, mem.load32(mem.load32(mode) + kLeaveSlot * 4u), {mode});
    if (!leave.ok) std::cerr << "[level] load: the fade out did not run\n";
    mem.store32(mode + kMainGameNextMode, kMainGameId);
    std::cerr << "[level] loading " << kLevels[index].code << " (" << kLevels[index].title << ")\n";
    return true;
}

}  // namespace spongebob
