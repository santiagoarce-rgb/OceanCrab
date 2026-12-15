#pragma once
// Turns the player's disc image into a playable game, in the player's data
// folder (~/.local/share/oceancrab, %LOCALAPPDATA%\\OceanCrab, or OCEANCRAB_DATA):
//   game/    the disc's files and the decrypted executable
//   build/   the compiled game, game-<key>.so (or .dll)
// <key> covers everything the compiled code depends on, so an update of the
// launcher recompiles only when the translated code would change. Compiled
// pieces are kept until the end: closing the launcher half way loses nothing.

#include <atomic>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace oceancrab {

struct Locations {
    std::filesystem::path engine;      // SpongeBobNative
    std::filesystem::path translator;  // psp_recomp
    std::filesystem::path share;       // headers, flags, font
    std::filesystem::path toolchain;   // the bundled compiler; may not exist
    std::filesystem::path data;

    [[nodiscard]] std::filesystem::path game() const { return data / "game"; }
    [[nodiscard]] std::filesystem::path eboot() const { return game() / "EBOOT.ELF"; }
    [[nodiscard]] std::filesystem::path log() const { return data / "launcher.log"; }
};

Locations find_locations();

// What is still missing, in the order the player gives it.
enum class Need { Disc, Executable, Build, Nothing };
Need what_is_missing(const Locations &where);
std::filesystem::path game_library(const Locations &where);

struct Progress {
    std::atomic<float> fraction{0.f};
    std::atomic<bool> cancel{false};
    void say(const std::string &text) {
        const std::lock_guard<std::mutex> lock(mutex_);
        text_ = text;
    }
    [[nodiscard]] std::string text() {
        const std::lock_guard<std::mutex> lock(mutex_);
        return text_;
    }

private:
    std::mutex mutex_;
    std::string text_;
};

// These throw std::runtime_error with a message for the player.
void import_disc(const Locations &where, const std::filesystem::path &iso, Progress &progress);
void import_executable(const Locations &where, const std::filesystem::path &file);
void build_game(const Locations &where, Progress &progress);

// Looks for the decrypted executable where PPSSPP leaves it. True if found.
bool find_executable(const Locations &where);

// Runs the game and waits for it. False if it failed.
bool play(const Locations &where);

// The launcher's own settings, <data>/launcher.ini ("Key = value" lines).
std::string launcher_setting(const Locations &where, const std::string &key, const std::string &fallback = "");
void set_launcher_setting(const Locations &where, const std::string &key, const std::string &value);

}  // namespace oceancrab
