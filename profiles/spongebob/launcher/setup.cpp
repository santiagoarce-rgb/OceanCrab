#include "setup.hpp"

#include "iso_image.hpp"

#include "psprecomp/sha256.hpp"

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <system_error>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <unistd.h>

namespace oceancrab {
namespace {

namespace fs = std::filesystem;
using Command = std::vector<std::string>;

constexpr const char *kDiscId = "ULUS10478";
constexpr const char *kExecutableSha256 = "89339ba4b9bdaf22eb670c60a03c57313809fcfd8b293d221cd69e1c7972f4aa";
constexpr std::uintmax_t kExecutableSize = 3566388u;
constexpr std::uint64_t kMemoryPerCompile = 1200ull * 1024u * 1024u;

[[noreturn]] void fail(const std::string &message) { throw std::runtime_error(message); }

bool is_the_executable(const fs::path &path) {
    std::error_code error;
    return fs::is_regular_file(path, error) && fs::file_size(path, error) == kExecutableSize &&
           psprecomp::sha256_file(path) == kExecutableSha256;
}

pid_t start(const Command &command, int output) {
    std::vector<char *> arguments;
    for (const std::string &argument : command) arguments.push_back(const_cast<char *>(argument.c_str()));
    arguments.push_back(nullptr);
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid != 0) return pid;
    prctl(PR_SET_PDEATHSIG, SIGKILL);  // closing the launcher stops its compilers
    if (getppid() != parent) _exit(127);
    if (output >= 0) {
        dup2(output, STDOUT_FILENO);
        dup2(output, STDERR_FILENO);
    }
    execvp(arguments[0], arguments.data());
    _exit(127);
}

int open_log(const Locations &where, int flags) {
    return open(where.log().c_str(), O_WRONLY | O_CREAT | O_CLOEXEC | flags, 0644);
}

void run(const Locations &where, const Command &command, const std::string &what) {
    const int log = open_log(where, O_APPEND);
    const pid_t pid = start(command, log);
    if (log >= 0) close(log);
    int status = -1;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0)
        fail(what + " failed. Details: " + where.log().string());
}


std::vector<std::string> lines_of(const fs::path &path) {
    std::vector<std::string> lines;
    std::ifstream stream(path);
    for (std::string line; std::getline(stream, line);)
        if (!line.empty()) lines.push_back(line);
    return lines;
}

struct Compiler {
    Command compile;  // everything but -c <source> -o <object>
    Command link;     // everything but the objects and -o <library>
};

bool on_path(const std::string &program) {
    std::istringstream path(std::getenv("PATH") != nullptr ? std::getenv("PATH") : "");
    for (std::string folder; std::getline(path, folder, ':');)
        if (access((fs::path(folder) / program).c_str(), X_OK) == 0) return true;
    return false;
}

Compiler find_compiler(const Locations &where) {
    const fs::path bundled = where.toolchain / "bin" / "clang++";
    Command compile;
    Command link;
    if (fs::exists(bundled)) {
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
    }
    for (const char *flag : {"-std=c++20", "-O1", "-DNDEBUG", "-march=native", "-fPIC", "-w",
                             "-ffp-contract=off" /* online co-op: the same arithmetic on every CPU */}) compile.push_back(flag);
    for (const std::string &flag : lines_of(where.share / "game-flags.txt")) compile.push_back(flag);
    compile.push_back("-I" + (where.share / "include").string());
    // Nothing to link against: the game's library uses the engine's symbols.
    for (const char *flag : {"-shared", "-nostdlib", "-Wl,-Bsymbolic-functions"}) link.push_back(flag);
    return Compiler{compile, link};
}

// Everything the compiled game depends on.
std::string build_key(const Locations &where) {
    std::vector<fs::path> inputs{where.translator, where.share / "game-flags.txt"};
    std::error_code error;
    for (const auto &entry : fs::recursive_directory_iterator(where.share / "include", error))
        if (entry.is_regular_file()) inputs.push_back(entry.path());
    std::sort(inputs.begin(), inputs.end());
    std::string text = "-O1 -ffp-contract=off\n";
    for (const fs::path &input : inputs) text += psprecomp::sha256_file(input) + "\n";
    // -march=native: a data folder moved to another computer is compiled again.
    for (const std::string &line : lines_of("/proc/cpuinfo")) {
        if (line.starts_with("model name") || line.starts_with("flags")) text += line + "\n";
        if (line.starts_with("flags")) break;
    }
    fs::create_directories(where.data / "build");
    const fs::path file = where.data / "build" / "key.txt";
    std::ofstream(file, std::ios::trunc) << text;
    return psprecomp::sha256_file(file).substr(0u, 16u);
}

std::uint64_t available_memory() {
    for (const std::string &line : lines_of("/proc/meminfo"))
        if (line.starts_with("MemAvailable:")) return std::strtoull(line.c_str() + 13, nullptr, 10) * 1024u;
    return 0u;
}

std::string minutes_left(double seconds) {
    if (seconds < 90.0) return "about a minute left";
    return "about " + std::to_string(static_cast<int>(seconds / 60.0 + 0.5)) + " minutes left";
}

}  // namespace

Locations find_locations() {
    Locations where;
    const fs::path usr = fs::read_symlink("/proc/self/exe").parent_path().parent_path();
    where.engine = usr / "libexec" / "oceancrab" / "SpongeBobNative";
    where.translator = usr / "libexec" / "oceancrab" / "psp_recomp";
    where.share = usr / "share" / "oceancrab";
    where.toolchain = usr / "toolchain";
    const auto set = [](const char *name) -> const char * {
        const char *value = std::getenv(name);
        return value != nullptr && *value != '\0' ? value : nullptr;
    };
    if (const char *data = set("OCEANCRAB_DATA")) where.data = data;
    else if (const char *xdg = set("XDG_DATA_HOME")) where.data = fs::path(xdg) / "oceancrab";
    else if (const char *home = set("HOME")) where.data = fs::path(home) / ".local" / "share" / "oceancrab";
    else fail("HOME is not set.");
    where.data = fs::absolute(where.data);
    fs::create_directories(where.data);
    return where;
}

fs::path game_library(const Locations &where) {
    static const std::string key = build_key(where);
    return where.data / "build" / ("game-" + key + ".so");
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
        if (std::memcmp(start, "~PSP", 4) == 0) fail("This EBOOT is still encrypted.");
        fail("This is not the decrypted EBOOT of SpongeBob's Truth or Square (ULUS-10478).");
    }
    const fs::path partial = where.game() / "EBOOT.partial";
    fs::copy_file(file, partial, fs::copy_options::overwrite_existing);
    fs::rename(partial, where.eboot());
}

bool find_executable(const Locations &where) {
    const char *home = std::getenv("HOME");
    if (home == nullptr) return false;
    for (const char *folder : {".config/ppsspp/PSP/SYSTEM/DUMP", ".ppsspp/PSP/SYSTEM/DUMP",
                               ".var/app/org.ppsspp.PPSSPP/config/ppsspp/PSP/SYSTEM/DUMP"}) {
        std::error_code error;
        for (fs::directory_iterator it(fs::path(home) / folder, error), end; !error && it != end; it.increment(error)) {
            if (!is_the_executable(it->path())) continue;
            import_executable(where, it->path());
            return true;
        }
    }
    return false;
}

void build_game(const Locations &where, Progress &progress) {
    const int log = open_log(where, O_TRUNC);
    if (log >= 0) close(log);
    const fs::path library = game_library(where);
    const fs::path build = where.data / "build" / library.stem();
    const fs::path sources = build / "source";
    const Compiler compiler = find_compiler(where);

    progress.say("Translating the game's code...");
    progress.fraction = 0.f;
    if (!fs::exists(build / "translated")) {
        fs::remove_all(build);
        fs::create_directories(sources);
        run(where, {where.translator.string(), where.eboot().string(), "--auto", sources.string(), "0x08804000", "0x20000"},
            "Translating the game");
        std::ofstream(build / "translated") << "\n";
    }

    std::vector<fs::path> objects;
    std::vector<fs::path> pending;
    for (const auto &entry : fs::directory_iterator(sources)) {
        if (entry.path().extension() != ".cpp") continue;
        fs::path object = build / entry.path().filename();
        object += ".o";
        objects.push_back(object);
        if (!fs::exists(object)) pending.push_back(entry.path());
    }
    std::sort(objects.begin(), objects.end());
    std::sort(pending.begin(), pending.end());
    if (objects.empty()) fail("The game's code could not be translated. Details: " + where.log().string());

    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const unsigned by_memory = std::max(1u, static_cast<unsigned>(available_memory() / kMemoryPerCompile));
    const std::size_t jobs = std::min({cores, by_memory, 32u});

    struct Job {
        pid_t pid;
        fs::path object;
    };
    std::vector<Job> running;
    const auto stop_all = [&] {
        for (const Job &job : running) {
            kill(job.pid, SIGKILL);
            waitpid(job.pid, nullptr, 0);
        }
    };
    std::size_t next = 0u;
    std::size_t done = 0u;
    const auto started = std::chrono::steady_clock::now();
    while (next < pending.size() || !running.empty()) {
        while (next < pending.size() && running.size() < jobs) {
            const fs::path &source = pending[next++];
            fs::path object = build / source.filename();
            object += ".o";
            Command command = compiler.compile;
            for (const std::string &argument : {std::string("-c"), source.string(), std::string("-o"), object.string() + ".tmp"})
                command.push_back(argument);
            const int output = open_log(where, O_APPEND);
            const pid_t pid = start(command, output);
            if (output >= 0) close(output);
            if (pid < 0) {
                stop_all();
                fail("Cannot start the compiler.");
            }
            running.push_back(Job{pid, object});
        }
        for (std::size_t i = 0u; i < running.size();) {
            int status = 0;
            if (waitpid(running[i].pid, &status, WNOHANG) != running[i].pid) {
                ++i;
                continue;
            }
            const Job job = running[i];
            running.erase(running.begin() + static_cast<std::ptrdiff_t>(i));
            if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
                stop_all();
                fail(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL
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
}

bool play(const Locations &where) {
    setenv("PSPRECOMP_AUDIO", "1", 0);
    const int log = open(( where.data / "game.log").c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    const pid_t pid = start({where.engine.string(), "--eboot", where.eboot().string(), "--game-dir", where.game().string(),
                             "--config", (where.data / "OceanCrab.ini").string(), "--game-library",
                             game_library(where).string()},
                            log);
    if (log >= 0) close(log);
    int status = -1;
    if (pid < 0 || waitpid(pid, &status, 0) != pid) return false;
    // 4: the window was closed.
    return WIFEXITED(status) && (WEXITSTATUS(status) == 0 || WEXITSTATUS(status) == 4);
}

std::string capture(const Command &command) {
    int ends[2];
    if (pipe2(ends, O_CLOEXEC) != 0) return {};
    const pid_t parent = getpid();
    const pid_t pid = fork();
    if (pid == 0) {
        prctl(PR_SET_PDEATHSIG, SIGTERM);
        if (getppid() != parent) _exit(127);
        dup2(ends[1], STDOUT_FILENO);
        std::vector<char *> arguments;
        for (const std::string &argument : command) arguments.push_back(const_cast<char *>(argument.c_str()));
        arguments.push_back(nullptr);
        execvp(arguments[0], arguments.data());
        _exit(127);
    }
    close(ends[1]);
    std::string text;
    char block[512];
    for (ssize_t count; (count = read(ends[0], block, sizeof block)) > 0;) text.append(block, static_cast<std::size_t>(count));
    close(ends[0]);
    int status = -1;
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 0) return {};
    while (!text.empty() && text.back() == '\n') text.pop_back();
    return text;
}

}  // namespace oceancrab
