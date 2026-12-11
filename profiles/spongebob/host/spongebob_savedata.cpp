#include "spongebob_savedata.hpp"

#include "spongebob_guest_call.hpp"

#include "psprecomp/common.hpp"
#include "psprecomp/guest_memory.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace spongebob {
namespace {

namespace fs = std::filesystem;
using psprecomp::AllegrexContext;
using psprecomp::GuestMemory;
using psprecomp::Runtime;

// SceUtilitySavedataParam (0x600 bytes in this game).
constexpr std::uint32_t kParamSize = 0x600u;
constexpr std::uint32_t kResult = 0x1Cu;
constexpr std::uint32_t kMode = 0x30u;
constexpr std::uint32_t kGameName = 0x3Cu;  // char[13]
constexpr std::uint32_t kSaveName = 0x4Cu;  // char[20]
constexpr std::uint32_t kFileName = 0x64u;  // char[13]
constexpr std::uint32_t kDataBuf = 0x74u;
constexpr std::uint32_t kDataBufSize = 0x78u;
constexpr std::uint32_t kDataSize = 0x7Cu;
constexpr std::uint32_t kMsFree = 0x5D0u;

// Results the dialog leaves in the parameter block.
constexpr std::uint32_t kLoadDataBroken = 0x80110306u;
constexpr std::uint32_t kLoadNoData = 0x80110307u;
constexpr std::uint32_t kLoadParam = 0x80110308u;
constexpr std::uint32_t kDeleteNoData = 0x80110347u;
constexpr std::uint32_t kSaveAccessError = 0x80110385u;
constexpr std::uint32_t kSaveParam = 0x80110388u;

// Returned by the calls themselves.
constexpr std::uint32_t kInvalidStatus = 0x80110001u;
constexpr std::uint32_t kInvalidParam = 0x80110004u;
constexpr std::uint32_t kErrnoNotFound = 0x80010002u;
constexpr std::uint32_t kErrnoBadFile = 0x80010009u;
constexpr std::uint32_t kErrnoNoDevice = 0x80010013u;

// The stick's reported geometry: 1 GiB free. The game multiplies it out in 32
// bits, so it must stay under 2 GiB.
constexpr std::uint32_t kSectorSize = 0x200u;
constexpr std::uint32_t kSectorsPerCluster = 0x40u;
constexpr std::uint32_t kClusterSize = kSectorSize * kSectorsPerCluster;
constexpr std::uint32_t kClusters = 0x8000u;

constexpr std::uint32_t kMaxSaveBytes = 8u * 1024u * 1024u;

enum class Status : std::uint32_t { None = 0, Init = 1, Visible = 2, Quit = 3, Finished = 4 };

struct Dialog {
    Status status{Status::None};
    std::uint32_t parameters{};
};
Dialog g_dialog;

struct OpenDirectory {
    std::vector<fs::path> entries;
    std::size_t next{};
};
std::map<std::uint32_t, OpenDirectory> g_directories;
std::uint32_t g_next_directory = 0x7000u;

struct Callback {
    std::uint32_t function{};
    std::uint32_t common{};
};
std::map<std::uint32_t, Callback> g_callbacks;
std::uint32_t g_next_callback = 0x6000u;

std::optional<fs::path> g_stick;

bool has_text(const char *text) { return text != nullptr && *text != '\0'; }

fs::path find_memory_stick() {
    if (const char *path = std::getenv("PSPRECOMP_MEMORY_STICK"); has_text(path)) {
        const std::string_view value = path;
        if (value == "off" || value == "0") return {};
        return fs::path(value);
    }
    for (const char *name : {"PSPRECOMP_INPUT_REPLAY", "PSPRECOMP_INPUT_RECORD", "PSPRECOMP_INPUT_SCRIPT",
                             "PSPRECOMP_INPUT_SCRIPT2", "PSPRECOMP_SIMULATE_BUTTON"}) {
        if (has_text(std::getenv(name))) return {};
    }
#ifdef _WIN32
    if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) return fs::path(data) / "OceanCrab" / "memstick";
#endif
    if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) return fs::path(data) / "oceancrab" / "memstick";
    if (const char *home = std::getenv("HOME"); has_text(home))
        return fs::path(home) / ".local" / "share" / "oceancrab" / "memstick";
    return {};
}

std::string read_field(const GuestMemory &memory, std::uint32_t address, std::size_t size) {
    std::string text;
    for (std::uint32_t i = 0u; i < size; ++i) {
        const auto c = static_cast<char>(memory.load8(address + i));
        if (c == '\0') break;
        text += c;
    }
    return text;
}

// Names come from guest memory: they must never leave the save folder.
bool safe_name(const std::string &name) {
    if (name.empty() || name == "." || name == "..") return false;
    return std::all_of(name.begin(), name.end(), [](unsigned char c) {
        return c >= 0x20u && c != '/' && c != '\\' && c != ':' && c != 0x7Fu;
    });
}

fs::path backup_of(fs::path file) { return file += ".bak"; }

std::optional<std::vector<std::uint8_t>> read_file(const fs::path &path) {
    std::ifstream stream(path, std::ios::binary);
    if (!stream) return std::nullopt;
    std::vector<std::uint8_t> bytes{std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>()};
    if (stream.bad()) return std::nullopt;
    return bytes;
}

// Written aside and renamed into place, so a crash or power cut leaves either
// the old save or the new one. The previous save stays as <file>.bak.
bool write_file(const fs::path &path, std::span<const std::uint8_t> bytes) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    if (error) return false;
    fs::path temporary = path;
    temporary += ".tmp";
    {
        std::ofstream stream(temporary, std::ios::binary | std::ios::trunc);
        stream.write(reinterpret_cast<const char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        stream.close();
        if (!stream) return false;
    }
    // A damaged save (wrong size) must not replace a good backup.
    if (fs::file_size(path, error) == bytes.size() && !error) fs::copy_file(path, backup_of(path), fs::copy_options::overwrite_existing, error);
    error.clear();
    fs::rename(temporary, path, error);
    return !error;
}

struct Location {
    fs::path folder;
    fs::path file;
};

std::optional<Location> locate(const GuestMemory &memory, std::uint32_t parameters) {
    if (memory_stick_root().empty()) return std::nullopt;
    const std::string game = read_field(memory, parameters + kGameName, 13u);
    std::string save = read_field(memory, parameters + kSaveName, 20u);
    if (save == "<>") save.clear();
    if (!safe_name(game + save)) return std::nullopt;
    Location location;
    location.folder = memory_stick_root() / "PSP" / "SAVEDATA" / (game + save);
    const std::string file = read_field(memory, parameters + kFileName, 13u);
    if (!file.empty()) {
        if (!safe_name(file)) return std::nullopt;
        location.file = location.folder / file;
    }
    return location;
}

std::uint32_t load(GuestMemory &memory, std::uint32_t parameters) {
    const auto location = locate(memory, parameters);
    const std::uint32_t buffer = memory.load32(parameters + kDataBuf);
    const std::uint32_t capacity = memory.load32(parameters + kDataBufSize);
    if (!location || location->file.empty() || !memory.contains(buffer, capacity)) return kLoadParam;
    // The game always loads into a buffer of exactly the size it saves, and takes
    // a truncated file at face value (SpongeBob spawns dead): reject it here.
    auto bytes = read_file(location->file);
    const bool found = bytes.has_value();
    if (!bytes || bytes->size() != capacity) {
        bytes = read_file(backup_of(location->file));
        if (!bytes || bytes->size() != capacity) return found ? kLoadDataBroken : kLoadNoData;
        std::cerr << "[savedata] " << location->file.string() << " is missing or damaged: using the backup\n";
    }
    memory.copy_in(buffer, *bytes);
    memory.store32(parameters + kDataSize, capacity);
    return 0u;
}

std::uint32_t save(const GuestMemory &memory, std::uint32_t parameters) {
    const auto location = locate(memory, parameters);
    const std::uint32_t buffer = memory.load32(parameters + kDataBuf);
    const std::uint32_t size = memory.load32(parameters + kDataSize);
    if (!location || location->file.empty() || size == 0u || size > kMaxSaveBytes || !memory.contains(buffer, size))
        return kSaveParam;
    std::vector<std::uint8_t> bytes(size);
    memory.copy_out(buffer, bytes);
    return write_file(location->file, bytes) ? 0u : kSaveAccessError;
}

std::uint32_t erase(const GuestMemory &memory, std::uint32_t parameters) {
    const auto location = locate(memory, parameters);
    std::error_code error;
    if (!location || !fs::is_directory(location->folder, error)) return kDeleteNoData;
    // The game deletes a save it finds damaged without asking, so keep the last
    // one deleted: <stick>/deleted/<save folder>.
    const fs::path kept = memory_stick_root() / "deleted" / location->folder.filename();
    fs::create_directories(kept.parent_path(), error);
    if (!error) fs::remove_all(kept, error);
    if (!error) fs::rename(location->folder, kept, error);
    return error ? kSaveAccessError : 0u;
}

// Free space on the stick; this game asks for nothing else.
std::uint32_t sizes(GuestMemory &memory, std::uint32_t parameters) {
    const std::uint32_t free = memory.load32(parameters + kMsFree);
    if (memory.contains(free, 20u)) {
        memory.zero(free, 20u);
        memory.store32(free, kClusterSize);
        memory.store32(free + 4u, kClusters);
        memory.store32(free + 8u, kClusters * (kClusterSize / 1024u));
        const std::string text = "1 GB";
        memory.copy_in(free + 12u, std::span(reinterpret_cast<const std::uint8_t *>(text.data()), text.size()));
    }
    return 0u;
}

std::uint32_t perform(GuestMemory &memory, std::uint32_t parameters) {
    const std::uint32_t mode = memory.load32(parameters + kMode);
    std::uint32_t result = 0u;
    switch (mode) {
    case 0u: case 2u: case 4u: result = load(memory, parameters); break;   // AUTOLOAD, LOAD, LISTLOAD
    case 1u: case 3u: case 5u: result = save(memory, parameters); break;   // AUTOSAVE, SAVE, LISTSAVE
    case 6u: case 7u: case 9u: case 10u: result = erase(memory, parameters); break;  // the DELETEs
    case 8u: result = sizes(memory, parameters); break;
    default: result = kLoadParam; break;
    }
    std::cerr << "[savedata] mode=" << mode << " game=\"" << read_field(memory, parameters + kGameName, 13u)
              << "\" save=\"" << read_field(memory, parameters + kSaveName, 20u) << "\" file=\""
              << read_field(memory, parameters + kFileName, 13u) << "\" size="
              << memory.load32(parameters + kDataSize) << " -> " << psprecomp::hex32(result) << "\n";
    return result;
}

// Init -> Visible -> (Update runs the request) -> Quit -> Shutdown -> Finished -> None.
void install_dialog(Runtime &rt) {
    rt.register_hle("sceUtility", 0x50C4CD57u,  // sceUtilitySavedataInitStart
        [](Runtime &rt, AllegrexContext &ctx) {
            const std::uint32_t parameters = ctx.gpr[4];
            if (g_dialog.status != Status::None) { ctx.set_gpr(2, kInvalidStatus); return; }
            if (!rt.memory().contains(parameters, kParamSize)) { ctx.set_gpr(2, kInvalidParam); return; }
            g_dialog = Dialog{Status::Init, parameters};
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceUtility", 0x8874DBE0u,  // sceUtilitySavedataGetStatus
        [](Runtime &, AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(g_dialog.status));
            if (g_dialog.status == Status::Init) g_dialog.status = Status::Visible;
            else if (g_dialog.status == Status::Finished) g_dialog = Dialog{};
        });
    rt.register_hle("sceUtility", 0xD4B95FFBu,  // sceUtilitySavedataUpdate
        [](Runtime &rt, AllegrexContext &ctx) {
            if (g_dialog.status != Status::Visible) { ctx.set_gpr(2, kInvalidStatus); return; }
            const std::uint32_t result = perform(rt.memory(), g_dialog.parameters);
            rt.memory().store32(g_dialog.parameters + kResult, result);
            g_dialog.status = Status::Quit;
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceUtility", 0x9790B33Cu,  // sceUtilitySavedataShutdownStart
        [](Runtime &, AllegrexContext &ctx) {
            if (g_dialog.status != Status::Quit) { ctx.set_gpr(2, kInvalidStatus); return; }
            g_dialog.status = Status::Finished;
            ctx.set_gpr(2, 0u);
        });
}

void install_devices(Runtime &rt) {
    rt.register_hle("ThreadManForUser", 0xE81CAF8Fu,  // sceKernelCreateCallback
        [](Runtime &, AllegrexContext &ctx) {
            g_callbacks[g_next_callback] = Callback{ctx.gpr[5], ctx.gpr[6]};
            ctx.set_gpr(2, g_next_callback++);
        });
    rt.register_hle("IoFileMgrForUser", 0x54F5FB11u,  // sceIoDevctl
        [](Runtime &rt, AllegrexContext &ctx) {
            const std::uint32_t command = ctx.gpr[5], in = ctx.gpr[6], out = ctx.gpr[8];
            GuestMemory &memory = rt.memory();
            if (memory_stick_root().empty()) { ctx.set_gpr(2, command == 0x02415821u ? 0u : kErrnoNoDevice); return; }
            ctx.set_gpr(2, 0u);
            switch (command) {
            case 0x02415821u: {  // register the insert/eject callback
                // The kernel notifies at once when a stick is already in: that
                // is how the game learns it can save (arg 1 = inserted).
                if (!memory.contains(in, 4u)) break;
                const auto it = g_callbacks.find(memory.load32(in));
                if (it == g_callbacks.end()) break;
                const auto call = host_call_guest(rt, ctx, it->second.function, {1u, 1u, it->second.common});
                std::cerr << "[savedata] memory stick " << memory_stick_root().string()
                          << (call.ok ? " inserted\n" : ": the insert callback failed\n");
                break;
            }
            case 0x02425818u: {  // capacity: in -> pointer to the result
                if (!memory.contains(in, 4u)) break;
                const std::uint32_t info = memory.load32(in);
                if (!memory.contains(info, 20u)) break;
                const std::uint32_t values[] = {kClusters, kClusters, kClusters, kSectorSize, kSectorsPerCluster};
                for (std::uint32_t i = 0u; i < 5u; ++i) memory.store32(info + i * 4u, values[i]);
                break;
            }
            case 0x02425824u:  // write protected?
                if (memory.contains(out, 4u)) memory.store32(out, 0u);
                break;
            case 0x02425823u:  // inserted?
                if (memory.contains(out, 4u)) memory.store32(out, 1u);
                break;
            default: break;
            }
        });
}

// Only the stick has folders to list.
void install_directories(Runtime &rt) {
    rt.register_hle("IoFileMgrForUser", 0xB29DDF9Cu,  // sceIoDopen
        [](Runtime &rt, AllegrexContext &ctx) {
            ctx.set_gpr(2, kErrnoNotFound);
            const std::string path = rt.memory().read_c_string(ctx.gpr[4]);
            if (memory_stick_root().empty() || !path.starts_with("ms0:")) return;
            const fs::path relative = fs::path(path.substr(4)).relative_path();
            for (const auto &part : relative)
                if (part == "..") return;
            const fs::path folder = memory_stick_root() / relative;
            std::error_code error;
            if (!fs::is_directory(folder, error)) return;
            OpenDirectory directory;
            for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
                directory.entries.push_back(it->path());
            std::sort(directory.entries.begin(), directory.entries.end());
            g_directories[g_next_directory] = std::move(directory);
            ctx.set_gpr(2, g_next_directory++);
        });
    rt.register_hle("IoFileMgrForUser", 0xE3EB004Cu,  // sceIoDread
        [](Runtime &rt, AllegrexContext &ctx) {
            constexpr std::uint32_t kStatSize = 0x58u, kNameSize = 256u;
            const auto it = g_directories.find(ctx.gpr[4]);
            const std::uint32_t entry = ctx.gpr[5];
            GuestMemory &memory = rt.memory();
            if (it == g_directories.end() || !memory.contains(entry, kStatSize + kNameSize)) {
                ctx.set_gpr(2, kErrnoBadFile);
                return;
            }
            OpenDirectory &directory = it->second;
            if (directory.next >= directory.entries.size()) { ctx.set_gpr(2, 0u); return; }
            const fs::path &path = directory.entries[directory.next++];
            std::error_code error;
            const bool is_folder = fs::is_directory(path, error);
            const std::string name = path.filename().string().substr(0u, kNameSize - 1u);
            memory.zero(entry, kStatSize + kNameSize);
            memory.store32(entry, (is_folder ? 0x1000u : 0x2000u) | 0x01FFu);
            memory.store32(entry + 4u, is_folder ? 0x10u : 0x20u);
            if (!is_folder) {
                const auto size = fs::file_size(path, error);
                if (!error) memory.store32(entry + 8u, static_cast<std::uint32_t>(size));
            }
            memory.copy_in(entry + kStatSize, std::span(reinterpret_cast<const std::uint8_t *>(name.data()), name.size()));
            ctx.set_gpr(2, 1u);
        });
    rt.register_hle("IoFileMgrForUser", 0xEB092469u,  // sceIoDclose
        [](Runtime &, AllegrexContext &ctx) {
            ctx.set_gpr(2, g_directories.erase(ctx.gpr[4]) != 0u ? 0u : kErrnoBadFile);
        });
}

}  // namespace

const fs::path &memory_stick_root() {
    if (!g_stick) g_stick = find_memory_stick();
    return *g_stick;
}

void set_memory_stick_root(const fs::path &root) { g_stick = root; }

void savedata_install(Runtime &rt) {
    std::error_code error;
    if (memory_stick_root().empty()) {
        std::cerr << "[savedata] no memory stick: progress will not be saved in this run\n";
    } else {
        fs::create_directories(memory_stick_root() / "PSP" / "SAVEDATA", error);
        if (error)
            std::cerr << "[savedata] cannot create " << memory_stick_root().string() << ": " << error.message() << "\n";
    }
    install_dialog(rt);
    install_devices(rt);
    install_directories(rt);
}

}  // namespace spongebob
