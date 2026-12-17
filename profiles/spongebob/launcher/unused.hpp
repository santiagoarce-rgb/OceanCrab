#pragma once
// The museum's "Unused": what the disc holds but nothing names (NOTES.md,
// 2026-12-17). A file counts as unused when its name (with or without its
// extension) appears in no other file: the entities, meshes, scenes, manifests,
// scripts and layouts of every package, and the executable. The game could still
// build a name at run time (it does for level_<code>.lua), so the page says
// "nothing names" rather than "never used"; text keys are left out for that
// reason (the executable reaches most of them by building their names).

#include <atomic>
#include <filesystem>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace oceancrab {

class UnusedLibrary {
public:
    UnusedLibrary(std::filesystem::path psp_game, std::filesystem::path eboot);
    ~UnusedLibrary();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // Lower case, without extension: the loose sound/ files nothing names.
    [[nodiscard]] const std::set<std::string> &sounds() const { return sounds_; }
    // Lower case with extension: the .rtf / .bmp nothing names.
    [[nodiscard]] const std::set<std::string> &textures() const { return textures_; }
    // The executable's text (runs of 5 or more printable characters), in order.
    [[nodiscard]] const std::vector<std::string> &executable_strings() const { return strings_; }

private:
    void scan();
    std::filesystem::path folder_, eboot_;
    std::set<std::string> sounds_, textures_;
    std::vector<std::string> strings_;
    std::atomic<bool> ready_{false}, stop_{false};
    std::atomic<float> progress_{0.f};
    std::thread thread_;
};

// What a string of the executable looks like: 1 a message for the developers
// (errors, warnings, asserts, "HACK!"), 2 a source file, 3 a debug switch or command, 0 anything else.
[[nodiscard]] int executable_string_kind(const std::string &text);

}  // namespace oceancrab
