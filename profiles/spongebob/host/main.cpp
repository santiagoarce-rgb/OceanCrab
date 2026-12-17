#include "psprecomp/common.hpp"
#include "psprecomp/elf32.hpp"
#include "psprecomp/runtime.hpp"

#include "display_window.hpp"
#include "ge_gpu_backend.hpp"
#include "spongebob_adhoc.hpp"
#include "spongebob_audio_output.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_discord.hpp"
#include "spongebob_game_control.hpp"
#include "spongebob_profile.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_runtime_log.hpp"

#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <limits>
#include <string>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#endif

namespace {

struct BootstrapPaths {
    std::filesystem::path eboot;
    std::filesystem::path game_root;
    std::filesystem::path game_library;  // the launcher's builds: the game's code, loaded at run time.
};

#ifdef SPONGEBOB_GAME_LIBRARY
// The launcher compiles the game's code on the player's machine into a shared
// library, whose undefined symbols are this executable's (psprecomp_core).
void load_game_library(const std::filesystem::path &path, psprecomp::Runtime &runtime) {
    if (path.empty()) throw psprecomp::Error("No --game-library given: start the game from the launcher");
    constexpr const char *kEntry = "_ZN9psprecomp28register_generated_functionsERNS_7RuntimeE";
#ifdef _WIN32
    const HMODULE library = LoadLibraryW(path.c_str());
    if (library == nullptr)
        throw psprecomp::Error("Cannot load the game: " + path.string() + ", error " + std::to_string(GetLastError()));
    void *symbol = reinterpret_cast<void *>(GetProcAddress(library, kEntry));
#else
    void *library = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
    if (library == nullptr) throw psprecomp::Error(std::string("Cannot load the game: ") + dlerror());
    void *symbol = dlsym(library, kEntry);
#endif
    if (symbol == nullptr) throw psprecomp::Error("Not a game library: " + path.string());
    reinterpret_cast<void (*)(psprecomp::Runtime &)>(symbol)(runtime);
}
#endif

// Same helper VCS uses, simplified for SpongeBob's Linux/Vulkan target.
std::filesystem::path native_executable_directory(const char *argv0) {
    return std::filesystem::absolute(argv0 != nullptr ? argv0 : "SpongeBobNative").parent_path();
}

// Optional args: --eboot <path>, --game-dir <path>, --config <path>, --game-library <path>.
BootstrapPaths resolve_bootstrap_paths(int argc, char **argv,
                                       const std::filesystem::path &exe_dir) {
    BootstrapPaths paths;
    paths.eboot = exe_dir / "original" / "ULUS10478_EBOOT.ELF";
    // Base containing PSP_GAME/ — translate_path() appends the PSP-relative path,
    // so "umd0:/PSP_GAME/USRDIR/movies/x.bik" resolves to <root>/PSP_GAME/USRDIR/movies/x.bik.
    paths.game_root = exe_dir / "original";

    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        auto next = [&]() -> std::string {
            return (i + 1 < argc) ? std::string(argv[++i]) : std::string{};
        };
        if (arg == "--eboot") {
            paths.eboot = next();
        } else if (arg == "--game-dir") {
            paths.game_root = next();
        } else if (arg == "--game-library") {
            paths.game_library = next();
        } else if (arg == "--config") {
            // initialize_spongebob_render_configuration already honors PSPRECOMP_CONFIG.
            const std::string value = next();
#if defined(_WIN32)
            _putenv_s("PSPRECOMP_CONFIG", value.c_str());
#else
            (void)setenv("PSPRECOMP_CONFIG", value.c_str(), 1);
#endif
        }
    }
    return paths;
}

// Same dispatch cap as VCS: keep a direct double-click long-lived enough for an
// actual play session, while allowing PSPRECOMP_MAX_DISPATCHES for diagnostics.
std::uint64_t configured_max_dispatches() {
    constexpr std::uint64_t default_limit = 4'000'000'000ull;
    const char *text = std::getenv("PSPRECOMP_MAX_DISPATCHES");
    if (text == nullptr || *text == '\0') return default_limit;

    errno = 0;
    char *end = nullptr;
    const unsigned long long parsed = std::strtoull(text, &end, 0);
    if (errno == ERANGE || end == text || *end != '\0' || parsed == 0u ||
        parsed > std::numeric_limits<std::uint64_t>::max()) {
        throw psprecomp::Error(std::string("Invalid PSPRECOMP_MAX_DISPATCHES value: ") + text);
    }
    return static_cast<std::uint64_t>(parsed);
}

} // namespace

int main(int argc, char **argv) {
    spongebob::adhoc_set_command_line(argc, argv);
    try {
        const std::filesystem::path executable_directory =
            native_executable_directory(argc > 0 ? argv[0] : nullptr);
        const BootstrapPaths paths = resolve_bootstrap_paths(argc, argv, executable_directory);

        // 1. Configuration (SpongeBobNative.ini; the .toml is codegen-only).
        spongebob::initialize_spongebob_render_configuration(executable_directory);
        const spongebob::SpongebobConfiguration &configuration =
            spongebob::spongebob_render_configuration();
        spongebob::runtime_log_initialize(configuration);
        spongebob::runtime_log_line("bootstrap eboot=" + paths.eboot.string());
        spongebob::runtime_log_line("bootstrap root=" + paths.game_root.string());

        // 2. Load EBOOT + relocate.
        psprecomp::Elf32Image elf = psprecomp::Elf32Image::from_file(paths.eboot);
        psprecomp::Runtime runtime(32u * 1024u * 1024u);   // 32 MB
        runtime.set_game_root(paths.game_root);
        const psprecomp::RelocationStats relocations =
            elf.load_and_relocate(runtime.memory(), psprecomp::kDefaultPspUserLoadBase);

        // 3. Install profile: generated functions first, then the HLE.
#if defined(SPONGEBOB_GAME_LIBRARY)
        load_game_library(paths.game_library, runtime);
#elif !defined(SPONGEBOB_NO_GENERATED)
        psprecomp::register_generated_functions(runtime);
#endif
        spongebob::install_spongebob_profile(runtime);

        if (runtime.function_count() == 0u) {
            std::cerr << "No generated SpongeBob functions are linked yet. "
                         "Run psp_recomp first (AOT corpus).\n";
            spongebob::runtime_log_shutdown();
            return 3;
        }

        // 4. Host initialization (order proven by the Fase 4.5 sanity check).
        spongebob::display_window_init();
        std::string backend_error;
        if (!spongebob::initialize_ge_gpu_backend(backend_error)) {
            std::cerr << "[SpongeBob] Backend GPU no disponible: " << backend_error << "\n";
            spongebob::display_window_shutdown();
            spongebob::runtime_log_shutdown();
            return 1;
        }
        spongebob::display_window_attach_gpu_backend();
        // There is no audio_output_init(): the device opens lazily on the first
        // submit from the sceSasCore HLE.

        // 5. CPU setup: GP from the module info (critical for boot).
        if (const auto module =
                elf.find_module_info(runtime.memory(), psprecomp::kDefaultPspUserLoadBase)) {
            runtime.cpu().set_gpr(28, module->gp);
        } else {
            throw psprecomp::Error("PSP module info not found after relocation");
        }
        runtime.cpu().set_gpr(31, 0u);   // ra
        runtime.cpu().set_gpr(4, 0u);    // a0
        runtime.cpu().set_gpr(5, 0u);    // a1
        // Establish the loader/module stack at the top of user RAM (mirrors VCS
        // install_profile(); the SpongeBob HLE stubs do not create a thread yet).
        runtime.cpu().set_gpr(26, 0x09FFFF00u);   // k0: kernel context
        runtime.cpu().set_gpr(29, 0x09FFFF00u);   // sp: loader stack

        std::cout << "SpongeBobNative PSP bootstrap\n"
                  << "Executable: " << paths.eboot.string() << "\n"
                  << "Entry:      " << psprecomp::hex32(elf.runtime_entry()) << "\n"
                  << "Relocs:     " << relocations.total
                  << " (invalid " << relocations.invalid
                  << ", unsupported " << relocations.unsupported << ")\n"
                  << "Functions:  " << runtime.function_count() << "\n"
                  << "Config:     " << configuration.source_path.string()
                  << (configuration.loaded_from_file ? " (loaded)" : " (defaults)") << "\n";

        // 6. Boot. elf.runtime_entry() == 0x08804124 for ULUS-10478.
        const std::uint64_t max_dispatches = configured_max_dispatches();
        std::cout << "Dispatch cap: " << max_dispatches << "\n";
        spongebob::coop_connect();  // online co-op: wait for the other player
        if (!spongebob::coop_restart_requested()) runtime.run(elf.runtime_entry(), max_dispatches);

        std::cout << "Runtime stopped: " << runtime.stop_reason() << "\n";
        psprecomp::report_counted_pcs();  // PSPRECOMP_COUNT_PC: how often each address ran

        // HLE call census (PSPRECOMP_HLE_HISTOGRAM=1) — tells which imports each
        // subsystem actually reached, and resolves NID names for free.
        runtime.report_hle_histogram(100u);

        // 7. Cleanup.
        spongebob::adhoc_shutdown();
        spongebob::coop_shutdown();
        spongebob::discord_shutdown();
        spongebob::audio_output_shutdown();
        spongebob::display_window_shutdown();
        spongebob::shutdown_ge_gpu_backend();
        spongebob::runtime_log_shutdown();
        // F1 > Co-op (again, with PSPRECOMP_COOP set) or F1 > Game > Restart.
        if (spongebob::coop_restart_requested() || spongebob::game_control().restart) {
            std::cout.flush();
#ifdef _WIN32
            // There is no exec: wait for the new copy, as whoever started us does.
            STARTUPINFOA startup{};
            startup.cb = sizeof startup;
            startup.dwFlags = STARTF_USESTDHANDLES;
            startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
            startup.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
            startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
            PROCESS_INFORMATION process{};
            if (CreateProcessA(nullptr, GetCommandLineA(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process)) {
                WaitForSingleObject(process.hProcess, INFINITE);
                DWORD code = 1u;
                GetExitCodeProcess(process.hProcess, &code);
                return static_cast<int>(code);
            }
#else
            execv("/proc/self/exe", argv);
#endif
            std::cerr << "Cannot start again\n";
            return 1;
        }
        return runtime.stop_reason().empty() ? 0 : 4;
    } catch (const std::exception &e) {
        std::cerr << "SpongeBobNative error: " << e.what() << "\n";
        return 1;
    }
}
