#pragma once
// The launcher's text browser: every line of the game's text in its four
// languages, and its Lua scripts (NOTES.md, 2026-12-16 (5)).
//
// Text: strdb_<en|de|it|nl>.pkg hold <file>_<language>.str, UTF-16LE with a BOM,
// one "@KEY<tab>text" per line (CR LF), "#" comments. Markup in the text:
// {n} a line break, {i:NAME} a button's picture, [[i sheet.spx N]] a sprite.
// Scripts: scripts.pkg, compiled Lua 5.1 ("\x1bLuaQ", 32-bit: 4-byte int and
// size_t, 8-byte numbers), stripped of names and lines: shown as a listing.

#include "archive.hpp"

#include <array>
#include <atomic>
#include <filesystem>
#include <string>
#include <thread>
#include <vector>

namespace oceancrab {

inline constexpr std::array<const char *, 4> kTextLanguages{"en", "de", "it", "nl"};
inline constexpr std::array<const char *, 4> kTextLanguageNames{"English", "Deutsch", "Italiano", "Nederlands"};

struct TextLine {
    std::string key;                  // "HUB_DD1_PAT_LINE1"
    std::array<std::string, 4> text;  // UTF-8, by kTextLanguages; empty where a language lacks it
    std::string voice;                // the sound that says it ("HUB_DD1_PAT_LN1"), if a script pairs them
    std::vector<std::string> scripts;  // the scripts that use it
};

struct TextFile {
    std::string name;  // "hub" (from hub_en.str)
    std::vector<TextLine> lines;
};

struct Script {
    std::string name;      // "level_hub.lua"
    std::string listing;   // one line per instruction, functions apart
    std::vector<std::string> strings;  // its string constants, each once
    std::size_t functions{}, instructions{};
    // Sound.PlayLocalized("X.wav") then a text "<file>_<KEY>": the voice of a line.
    std::vector<std::pair<std::string, std::string>> voices;
};

// UTF-16LE (an optional BOM) to UTF-8.
[[nodiscard]] std::string utf8_from_utf16(const std::string &bytes);
// The lines of a .str.
[[nodiscard]] std::vector<std::pair<std::string, std::string>> parse_str(const std::string &bytes);
// A compiled Lua 5.1 chunk as a listing; false if it is not one.
[[nodiscard]] bool disassemble_lua(const std::string &chunk, Script &script);
// A key without its line suffix, upper case: "SL01_X_LINE_02" and "SL01_X_LN2" both "SL01_X_L2"
// (the voice files are named like the text, shortened).
[[nodiscard]] std::string voice_key(std::string name);

class TextLibrary {
public:
    explicit TextLibrary(std::filesystem::path pkg_folder);
    ~TextLibrary();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] const std::vector<TextFile> &files() const { return files_; }
    [[nodiscard]] const std::vector<Script> &scripts() const { return scripts_; }

private:
    void scan();
    std::filesystem::path folder_;
    std::vector<TextFile> files_;
    std::vector<Script> scripts_;
    std::atomic<bool> ready_{false};
    std::thread thread_;
};

}  // namespace oceancrab
