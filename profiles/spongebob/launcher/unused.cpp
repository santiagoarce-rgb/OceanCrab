#include "unused.hpp"

#include "archive.hpp"

#include <algorithm>
#include <cctype>
#include <fstream>
#include <iterator>
#include <map>
#include <unordered_map>

namespace fs = std::filesystem;

namespace oceancrab {

namespace {

std::string lower(std::string text) {
    for (char &c : text) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return text;
}

bool name_char(unsigned char c) { return std::isalnum(c) || c == '_' || c == '-' || c == '.'; }

// Every name-like word of a file's printable runs (3+ characters), lower case, with and without
// its extension, counted once per file.
void collect(const std::string &data, std::unordered_map<std::string, std::uint32_t> &seen, std::uint32_t file,
             std::unordered_map<std::string, std::uint32_t> &files) {
    std::string word;
    const auto flush = [&] {
        if (word.size() >= 3u) {
            for (char &c : word) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            const auto note = [&](const std::string &w) {
                auto [at, added] = seen.try_emplace(w, file);
                if (at->second != file) {
                    at->second = file;
                    ++files[w];
                } else if (added) {
                    ++files[w];
                }
            };
            note(word);
            if (const std::size_t dot = word.rfind('.'); dot != std::string::npos && dot > 0u) note(word.substr(0u, dot));
        }
        word.clear();
    };
    for (const char ch : data) {
        const auto c = static_cast<unsigned char>(ch);
        if (name_char(c)) word += static_cast<char>(c);
        else flush();
    }
    flush();
}

}  // namespace

int executable_string_kind(const std::string &text) {
    const std::string l = lower(text);
    if (l.ends_with(".cpp") || l.ends_with(".c") || l.ends_with(".h") || l.find(".cpp\"") != std::string::npos) return 2;
    if (l.find("debug") != std::string::npos || l.find("cheat") != std::string::npos || l.find("lua_") != std::string::npos ||
        l.find("test") != std::string::npos)
        return 3;
    for (const char *word : {"error", "warning", "assert", "hack", "fixme", "todo", "failed", "invalid", "can't", "cannot",
                             "couldn't", "could not", "unable", "missing", "not found", "bad ", "too many", "overflow"})
        if (l.find(word) != std::string::npos) return 1;
    return 0;
}

UnusedLibrary::UnusedLibrary(fs::path psp_game, fs::path eboot) : folder_(std::move(psp_game)), eboot_(std::move(eboot)) {
    thread_ = std::thread([this] { scan(); });
}

UnusedLibrary::~UnusedLibrary() {
    stop_ = true;
    if (thread_.joinable()) thread_.join();
}

void UnusedLibrary::scan() {
    // How many files name each word (a file naming itself does not count: see below).
    std::unordered_map<std::string, std::uint32_t> seen, files;
    std::uint32_t file_id = 0u;
    std::set<std::string> textures;
    const std::vector<fs::path> pkgs = package_files(folder_ / "USRDIR" / "pkg");
    for (std::size_t i = 0u; i < pkgs.size() && !stop_; ++i) {
        for (const DiscFile &file : package_table(pkgs[i])) {
            const std::string name = lower(file.name);
            const std::string extension = name.substr(name.rfind('.') + 1u);
            if (extension == "rtf" || extension == "bmp") textures.insert(name);
            // Pictures, sounds, animations and fonts are data, not references.
            if (extension == "rtf" || extension == "bmp" || extension == "wav" || extension == "ang" || extension == "fnt") continue;
            if (const std::optional<std::string> bytes = read_disc_file(file)) collect(*bytes, seen, ++file_id, files);
        }
        progress_ = static_cast<float>(i + 1u) / static_cast<float>(pkgs.size() + 1u);
    }
    std::ifstream in(eboot_, std::ios::binary);
    const std::string executable((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    collect(executable, seen, ++file_id, files);
    // Its strings, for the leftovers.
    std::string run;
    for (const char ch : executable) {
        const auto c = static_cast<unsigned char>(ch);
        if (c >= 0x20u && c < 0x7Fu) {
            run += ch;
        } else {
            if (run.size() >= 5u) strings_.push_back(run);
            run.clear();
        }
    }
    const auto named = [&](const std::string &word) {
        const auto at = files.find(word);
        return at != files.end() ? at->second : 0u;
    };
    // A texture is named by the meshes and sheets that use it; its own file never holds its name.
    for (const std::string &texture : textures)
        if (named(texture) == 0u && named(texture.substr(0u, texture.rfind('.'))) == 0u) textures_.insert(texture);
    std::error_code error;
    for (const auto &folder : fs::directory_iterator(folder_ / "USRDIR" / "sound", error))
        for (const auto &file : fs::directory_iterator(folder.path(), error)) {
            if (lower(file.path().extension().string()) != ".wav") continue;
            const std::string stem = lower(file.path().stem().string());
            if (named(stem) == 0u && named(stem + ".wav") == 0u) sounds_.insert(stem);
        }
    progress_ = 1.f;
    ready_ = true;
}

}  // namespace oceancrab
