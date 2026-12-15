#include "setup.hpp"

#include "iso_image.hpp"
#include "platform.hpp"

#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

namespace oceancrab {
namespace {

namespace fs = std::filesystem;
using Command = std::vector<std::string>;

constexpr const char *kDiscId = "ULUS10478";
constexpr const char *kExecutableSha256 = "89339ba4b9bdaf22eb670c60a03c57313809fcfd8b293d221cd69e1c7972f4aa";
constexpr std::uintmax_t kExecutableSize = 3566388u;
#ifdef _WIN32
constexpr const char *kLibrarySuffix = ".dll";
#else
constexpr const char *kLibrarySuffix = ".so";
#endif
// Guest code per translated unit. Each unit is one C++ function, and the optimizer slows down far faster than the
// function grows: 16 KB units (160 of them) compile in 35 % less CPU time than 128 KB ones, peak at ~380 MB instead
// of ~900 MB, and the optimized game code runs twice as fast. 8 KB costs more again (headers parsed per unit).
constexpr const char *kUnitSpan = "0x4000";
constexpr std::uint64_t kMemoryPerCompile = 600ull * 1024u * 1024u;
constexpr const char *kCompileFlags = "-std=c++20 -O1 -DNDEBUG -march=native -w -ffp-contract=off";

[[noreturn]] void fail(const std::string &message) { throw std::runtime_error(message); }

bool is_the_executable(const fs::path &path) {
    std::error_code error;
    return fs::is_regular_file(path, error) && fs::file_size(path, error) == kExecutableSize &&
           psprecomp::sha256_file(path) == kExecutableSha256;
}

void empty_file(const fs::path &path) { std::ofstream(path, std::ios::trunc); }

void run(const Locations &where, const Command &command, const std::string &what) {
    const ProcessId process = start_process(command, where.log());
    if (process == 0 || wait_process(process) != 0) fail(what + " failed. Details: " + where.log().string());
}

std::string sha256_text(const fs::path &scratch, const std::string &text) {
    std::ofstream(scratch, std::ios::trunc | std::ios::binary) << text;
    return psprecomp::sha256_file(scratch);
}

std::vector<std::string> lines_of(const fs::path &path) {
    std::vector<std::string> lines;
    std::ifstream stream(path);
    for (std::string line; std::getline(stream, line);)
        if (!line.empty()) lines.push_back(line);
    return lines;
}

struct Compiler {
    Command compile;       // everything but -c <source> -o <object>
    Command link;          // everything but the objects and -o <library>
    std::string identity;  // what an object depends on besides its source: compiler, flags, headers, processor
};

Compiler find_compiler(const Locations &where) {
    Command compile;
    Command link;
    std::string identity;
#ifdef _WIN32
    const fs::path bin = where.toolchain / "bin";
    if (!fs::exists(bin / "clang++.exe")) fail("The compiler is missing: install Ocean Crab again.");
    identity = psprecomp::sha256_file(bin / "clang++.exe");
    const Command launch{(bin / "clang++.exe").string(), "--no-default-config", "--target=x86_64-w64-mingw32",
                         "-stdlib=libc++"};
    compile = launch;
    link = launch;
    for (const char *flag : {"-rtlib=compiler-rt", "-unwindlib=libunwind", "-fuse-ld=lld"}) link.push_back(flag);
#else
    const fs::path bundled = where.toolchain / "bin" / "clang++";
    if (fs::exists(bundled)) {
        identity = psprecomp::sha256_file(bundled);
        // Only the compiler sees the libraries that came with it.
        const Command launch{"env", "CLANG_NO_DEFAULT_CONFIG=1",
                             "LD_LIBRARY_PATH=" + (where.toolchain / "lib").string(), bundled.string()};
        compile = launch;
        // Standard headers, from the machine the launcher was packaged on.
        for (std::string flag : lines_of(where.toolchain / "flags.txt")) {
            if (const auto at = flag.find("@TOOLCHAIN@"); at != std::string::npos)
                flag.replace(at, 11u, where.toolchain.string());
            compile.push_back(flag);
        }
        link = launch;
        link.push_back("--ld-path=" + (where.toolchain / "bin" / "ld.lld").string());
    } else {
        const std::string program = on_path("clang++") ? "clang++" : "g++";
        if (!on_path(program)) fail("No C++ compiler found. Install clang, or use the AppImage, which brings one.");
        compile = {program};
        link = {program};
        identity = program;
    }
    compile.push_back("-fPIC");
#endif
    // -ffp-contract=off: online co-op needs the same arithmetic on every CPU.
    for (std::size_t at = 0u, end; at < std::strlen(kCompileFlags); at = end + 1u) {
        end = std::string_view(kCompileFlags).find(' ', at);
        if (end == std::string_view::npos) end = std::strlen(kCompileFlags);
        compile.emplace_back(kCompileFlags + at, end - at);
    }
    for (const std::string &flag : lines_of(where.share / "game-flags.txt")) compile.push_back(flag);
    compile.push_back("-I" + (where.share / "include").string());
    // Not the command itself: the AppImage is mounted somewhere new on every start.
    identity += std::string("\n") + kCompileFlags + "\n" + processor_identity() + "\n";
    std::vector<fs::path> inputs{where.share / "game-flags.txt"};
    std::error_code error;
    for (const auto &entry : fs::recursive_directory_iterator(where.share / "include", error))
        if (entry.is_regular_file()) inputs.push_back(entry.path());
    std::sort(inputs.begin(), inputs.end());
    for (const fs::path &input : inputs)
        identity += fs::relative(input, where.share).generic_string() + " " + psprecomp::sha256_file(input) + "\n";
    // The game's library uses the engine's symbols.
    link.push_back("-shared");
#ifdef _WIN32
    link.push_back(where.engine.parent_path().append("game-imports.a").string());
#else
    for (const char *flag : {"-nostdlib", "-Wl,-Bsymbolic-functions"}) link.push_back(flag);
#endif
    return Compiler{compile, link, identity};
}

// Everything the compiled game depends on.
std::string build_key(const Locations &where) {
    std::vector<fs::path> inputs{where.translator, where.share / "game-flags.txt"};
    std::error_code error;
    for (const auto &entry : fs::recursive_directory_iterator(where.share / "include", error))
        if (entry.is_regular_file()) inputs.push_back(entry.path());
    std::sort(inputs.begin(), inputs.end());
    std::string text = std::string(kCompileFlags) + "\nunits " + kUnitSpan + "\n";
    for (const fs::path &input : inputs) text += psprecomp::sha256_file(input) + "\n";
    // -march=native: a data folder moved to another computer is compiled again.
    text += processor_identity();
    fs::create_directories(where.data / "build");
    const fs::path file = where.data / "build" / "key.txt";
    std::ofstream(file, std::ios::trunc) << text;
    return psprecomp::sha256_file(file).substr(0u, 16u);
}

std::string minutes_left(double seconds) {
    if (seconds < 90.0) return "about a minute left";
    return "about " + std::to_string(static_cast<int>(seconds / 60.0 + 0.5)) + " minutes left";
}

}  // namespace

Locations find_locations() {
    Locations where;
#ifdef _WIN32
    const fs::path root = executable_path().parent_path();
    where.engine = root / "engine" / "SpongeBobNative.exe";
    where.translator = root / "engine" / "psp_recomp.exe";
    where.share = root / "share";
    where.toolchain = root / "toolchain";
#else
    const fs::path usr = executable_path().parent_path().parent_path();
    where.engine = usr / "libexec" / "oceancrab" / "SpongeBobNative";
    where.translator = usr / "libexec" / "oceancrab" / "psp_recomp";
    where.share = usr / "share" / "oceancrab";
    where.toolchain = usr / "toolchain";
#endif
    const char *data = std::getenv("OCEANCRAB_DATA");
    where.data = data != nullptr && *data != '\0' ? fs::path(data) : default_data_folder();
    if (where.data.empty()) fail("HOME is not set.");
    where.data = fs::absolute(where.data);
    fs::create_directories(where.data);
    return where;
}

fs::path game_library(const Locations &where) {
    static const std::string key = build_key(where);
    return where.data / "build" / ("game-" + key + kLibrarySuffix);
}

Need what_is_missing(const Locations &where) {
    if (!fs::is_directory(where.game() / "PSP_GAME" / "USRDIR")) return Need::Disc;
    if (!fs::exists(where.eboot())) return Need::Executable;
    if (!fs::exists(game_library(where))) return Need::Build;
    return Need::Nothing;
}

void import_disc(const Locations &where, const fs::path &iso, Progress &progress) {
    progress.say("Reading the disc...");
    IsoImage image(iso);
    const IsoImage::File *info = image.find("PSP_GAME/PARAM.SFO");
    const std::vector<std::uint8_t> sfo = info != nullptr ? image.read(*info) : std::vector<std::uint8_t>{};
    if (std::string(sfo.begin(), sfo.end()).find(kDiscId) == std::string::npos)
        fail("This is not SpongeBob's Truth or Square, USA version (ULUS-10478).");

    std::vector<const IsoImage::File *> wanted;
    std::uint64_t total = 0u;
    for (const IsoImage::File &file : image.files()) {
        if (!file.path.starts_with("PSP_GAME/") || file.path.starts_with("PSP_GAME/SYSDIR/UPDATE")) continue;
        wanted.push_back(&file);
        total += file.size;
    }
    std::error_code error;
    const auto space = fs::space(where.data, error);
    if (!error && space.available < total + 512ull * 1024u * 1024u)
        fail("Not enough disk space: " + std::to_string(total / (1024u * 1024u) + 512u) + " MB needed in " +
             where.data.string());

    // Copied aside, so a cancelled copy never looks complete.
    const fs::path partial = where.data / "game.partial";
    fs::remove_all(partial);
    std::uint64_t done = 0u;
    progress.say("Copying the game's files...");
    for (const IsoImage::File *file : wanted) {
        if (progress.cancel) {
            fs::remove_all(partial);
            fail("Cancelled.");
        }
        if (!image.extract(*file, partial / file->path))
            fail("Could not copy " + file->path + ": the disc image may be incomplete, or the disk full.");
        done += file->size;
        progress.fraction = total != 0u ? static_cast<float>(static_cast<double>(done) / static_cast<double>(total)) : 1.f;
    }
    fs::remove_all(where.game());
    fs::rename(partial, where.game());
    // Usually encrypted; some copies carry it in the clear.
    for (const char *name : {"EBOOT.BIN", "BOOT.BIN"}) {
        const fs::path file = where.game() / "PSP_GAME" / "SYSDIR" / name;
        if (is_the_executable(file)) import_executable(where, file);
    }
}

void import_executable(const Locations &where, const fs::path &file) {
    if (!is_the_executable(file)) {
        char start[4]{};
        std::ifstream(file, std::ios::binary).read(start, sizeof start);
        if (std::memcmp(start, "~PSP", 4) == 0) fail("This EBOOT is still encrypted (it is the one on the disc). Use the copy PPSSPP saves, ULUS10478.BIN: see the steps above.");
        // Say why, so a report can tell a wrong file from a different copy of the game.
        std::error_code error;
        const std::uintmax_t size = fs::file_size(file, error);
        if (error) fail("Could not read " + file.string() + ": " + error.message());
        if (size != kExecutableSize)
            fail("This is not the decrypted EBOOT of SpongeBob's Truth or Square (ULUS-10478): it is " +
                 std::to_string(size) + " bytes, the right one is " + std::to_string(kExecutableSize) + ".");
        fail("This file has the right size but different contents (SHA-256 " + psprecomp::sha256_file(file).substr(0u, 16u) +
             "...). It may come from a modified or patched copy of the game: only the original US disc (ULUS-10478) works.");
    }
    const fs::path partial = where.game() / "EBOOT.partial";
    fs::copy_file(file, partial, fs::copy_options::overwrite_existing);
    fs::rename(partial, where.eboot());
}

bool find_executable(const Locations &where) {
    for (const fs::path &folder : dump_folders()) {
        std::error_code error;
        for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error)) {
            if (!is_the_executable(it->path())) continue;
            import_executable(where, it->path());
            return true;
        }
    }
    return false;
}

void build_game(const Locations &where, Progress &progress) {
    empty_file(where.log());
    const fs::path library = game_library(where);
    const fs::path build = where.data / "build" / library.stem();
    const fs::path sources = build / "source";
    const Compiler compiler = find_compiler(where);

    progress.say("Translating the game's code...");
    progress.fraction = 0.f;
    if (!fs::exists(build / "translated")) {
        fs::remove_all(build);
        fs::create_directories(sources);
        run(where, {where.translator.string(), where.eboot().string(), "--auto", sources.string(), "0x08804000", kUnitSpan},
            "Translating the game");
        std::ofstream(build / "translated") << "\n";
    }

    // Objects are named after everything they are made from, and kept between builds: an update that leaves a unit's
    // translation alone (most of them) does not compile it again.
    progress.say("Looking for what is already compiled...");
    const fs::path cache = where.data / "build" / "objects";
    fs::create_directories(cache);
    const fs::path scratch = build / "key.tmp";
    std::vector<fs::path> listed;
    for (const auto &entry : fs::directory_iterator(sources))
        if (entry.path().extension() == ".cpp") listed.push_back(entry.path());
    std::sort(listed.begin(), listed.end());
    struct Unit {
        fs::path source;
        fs::path object;
    };
    std::vector<fs::path> objects;
    std::vector<Unit> pending;
    for (const fs::path &source : listed) {
        const std::string text = compiler.identity + source.filename().string() + " " + psprecomp::sha256_file(source);
        fs::path object = cache / (sha256_text(scratch, text).substr(0u, 32u) + ".o");
        objects.push_back(object);
        if (!fs::exists(object)) pending.push_back(Unit{source, object});
    }
    fs::remove(scratch);
    // Biggest first, so no long unit is left running alone at the end.
    std::stable_sort(pending.begin(), pending.end(), [](const Unit &a, const Unit &b) {
        return fs::file_size(a.source) > fs::file_size(b.source);
    });
    if (objects.empty()) fail("The game's code could not be translated. Details: " + where.log().string());

    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const unsigned by_memory = std::max(1u, static_cast<unsigned>(available_memory() / kMemoryPerCompile));
    const std::size_t jobs = std::min({cores, by_memory, 32u});

    struct Job {
        ProcessId process;
        fs::path object;
    };
    std::vector<Job> running;
    const auto stop_all = [&] {
        for (const Job &job : running) kill_process(job.process);
        running.clear();
    };
    std::size_t next = 0u;
    std::size_t done = 0u;
    const auto started = std::chrono::steady_clock::now();
    while (next < pending.size() || !running.empty()) {
        while (next < pending.size() && running.size() < jobs) {
            const Unit &unit = pending[next++];
            const fs::path &object = unit.object;
            Command command = compiler.compile;
            for (const std::string &argument : {std::string("-c"), unit.source.string(), std::string("-o"), object.string() + ".tmp"})
                command.push_back(argument);
            const ProcessId process = start_process(command, where.log());
            if (process == 0) {
                stop_all();
                fail("Cannot start the compiler.");
            }
            running.push_back(Job{process, object});
        }
        for (std::size_t i = 0u; i < running.size();) {
            const std::optional<int> code = poll_process(running[i].process);
            if (!code) {
                ++i;
                continue;
            }
            const Job job = running[i];
            running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
            if (*code != 0) {
                stop_all();
                fail(*code == kProcessKilled
                         ? "The compiler was stopped: the computer may have run out of memory. Close other programs and try again."
                         : "Compiling the game failed. Details: " + where.log().string());
            }
            fs::rename(job.object.string() + ".tmp", job.object);
            ++done;
        }
        if (progress.cancel) {
            stop_all();
            fail("Cancelled. What is already compiled is kept.");
        }
        const std::size_t total_done = objects.size() - pending.size() + done;
        progress.fraction = static_cast<float>(total_done) / static_cast<float>(objects.size());
        std::string text = "Compiling the game: " + std::to_string(total_done) + " of " + std::to_string(objects.size());
        // The first pieces finish together: no estimate before a full round.
        if (done >= jobs || (done > 1u && pending.size() > 2u * jobs)) {
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
            text += ", " + minutes_left(elapsed / static_cast<double>(done) * static_cast<double>(pending.size() - done));
        }
        progress.say(text);
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    progress.say("Almost there...");
    Command link = compiler.link;
    for (const fs::path &object : objects) link.push_back(object.string());
    fs::path partial = library;
    partial += ".tmp";
    link.push_back("-o");
    link.push_back(partial.string());
    run(where, link, "Linking the game");
    fs::rename(partial, library);

    // Only this build is of any use now.
    std::error_code error;
    for (const auto &entry : fs::directory_iterator(where.data / "build", error))
        if (entry.path() != library && entry.path().filename().string().starts_with("game-"))
            fs::remove_all(entry.path(), error);
    const std::set<fs::path> used(objects.begin(), objects.end());
    for (const auto &entry : fs::directory_iterator(cache, error))
        if (!used.contains(entry.path())) fs::remove(entry.path(), error);
}

bool play(const Locations &where) {
    set_default_environment("PSPRECOMP_AUDIO", "1");
    const fs::path log = where.data / "game.log";
    empty_file(log);
    const ProcessId process = start_process(
        {where.engine.string(), "--eboot", where.eboot().string(), "--game-dir", where.game().string(), "--config",
         (where.data / "OceanCrab.ini").string(), "--game-library", game_library(where).string()},
        log);
    if (process == 0) return false;
    const int code = wait_process(process);
    return code == 0 || code == 4;  // 4: the window was closed
}

std::string launcher_setting(const Locations &where, const std::string &key, const std::string &fallback) {
    std::ifstream in(where.data / "launcher.ini");
    for (std::string line; std::getline(in, line);) {
        const std::size_t equals = line.find('=');
        if (equals == std::string::npos || line.starts_with(";")) continue;
        std::string name = line.substr(0, equals);
        name.erase(name.find_last_not_of(" \t") + 1u);
        if (name != key) continue;
        std::string value = line.substr(equals + 1u);
        value.erase(0, value.find_first_not_of(" \t"));
        value.erase(value.find_last_not_of(" \t\r") + 1u);
        return value;
    }
    return fallback;
}

void set_launcher_setting(const Locations &where, const std::string &key, const std::string &value) {
    std::vector<std::string> lines;
    bool replaced = false;
    {
        std::ifstream in(where.data / "launcher.ini");
        for (std::string line; std::getline(in, line);) {
            const std::size_t equals = line.find('=');
            std::string name = equals == std::string::npos ? std::string{} : line.substr(0, equals);
            name.erase(name.find_last_not_of(" \t") + 1u);
            if (!line.starts_with(";") && name == key) {
                line = key + " = " + value;
                replaced = true;
            }
            lines.push_back(line);
        }
    }
    if (lines.empty()) lines.emplace_back("; Ocean Crab's launcher");
    if (!replaced) lines.push_back(key + " = " + value);
    std::error_code ignored;
    fs::create_directories(where.data, ignored);
    std::ofstream out(where.data / "launcher.ini", std::ios::trunc);
    for (const std::string &line : lines) out << line << "\n";
}

}  // namespace oceancrab
