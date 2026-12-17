#include "extract.hpp"

#include "archive.hpp"
#include "export.hpp"
#include "models.hpp"
#include "texts.hpp"
#include "unused.hpp"

#include <chrono>
#include <fstream>
#include <stdexcept>
#include <thread>

namespace fs = std::filesystem;

namespace oceancrab {

namespace {

std::string safe(std::string name) {
    for (char &c : name)
        if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_' && c != '-' && c != '.' && c != ' ' && c != '(' && c != ')') c = '_';
    return name;
}

void write(const fs::path &file, const void *data, std::size_t size) {
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out.write(static_cast<const char *>(data), static_cast<std::streamsize>(size));
    if (!out) throw std::runtime_error("Cannot write " + file.string());
}
void write(const fs::path &file, const std::string &text) { write(file, text.data(), text.size()); }

template <typename Library> void wait(const Library &library, Progress &progress) {
    while (!library.ready()) {
        if (progress.cancel) throw std::runtime_error("Cancelled");
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
}

std::string csv(const std::string &text) {
    std::string out = "\"";
    for (const char c : text) out += c == '"' ? std::string("\"\"") : std::string(1, c);
    return out + "\"";
}

}  // namespace

void extract_everything(const fs::path &psp_game, const fs::path &eboot, const fs::path &out, ExtractWhat what, Progress &progress) {
    const fs::path pkg = psp_game / "USRDIR" / "pkg";
    if (!fs::is_directory(pkg)) throw std::runtime_error("No game disc: " + pkg.string());
    std::size_t count = 0u;

    progress.say("Sounds...");
    SoundLibrary sounds(psp_game);
    wait(sounds, progress);
    for (std::size_t i = 0u; i < sounds.entries().size(); ++i) {
        const SoundEntry &entry = sounds.entries()[i];
        const std::optional<std::string> bytes = read_disc_file(entry.file);
        const std::optional<Sound> sound = bytes ? decode_sound(*bytes) : std::nullopt;
        if (!sound) continue;
        // The folder it came from keeps the languages and levels apart.
        const std::string from = entry.file.stored == 0u ? entry.file.path.parent_path().filename().string() : entry.file.path.stem().string();
        write(out / "sounds" / safe(entry.group) / safe(from) / (safe(entry.name) + ".wav"), wave_file(*sound));
        ++count;
        progress.fraction = 0.25f * static_cast<float>(i + 1u) / static_cast<float>(sounds.entries().size());
    }
    progress.say("Sounds: " + std::to_string(count) + ". Pictures...");

    std::size_t pictures = 0u;
    TextureLibrary textures(pkg);
    wait(textures, progress);
    for (std::size_t i = 0u; i < textures.entries().size(); ++i) {
        const TextureEntry &entry = textures.entries()[i];
        for (const DiscFile &file : entry.files) {
            const std::optional<ModelTexture> picture = decode_picture(file);
            if (!picture) continue;
            const std::vector<std::uint8_t> png = encode_png(*picture);
            write(out / "textures" / safe(file.path.stem().string()) / (safe(entry.name.substr(0u, entry.name.rfind('.'))) + ".png"),
                  png.data(), png.size());
            ++pictures;
        }
        progress.fraction = 0.25f + 0.35f * static_cast<float>(i + 1u) / static_cast<float>(textures.entries().size());
    }
    progress.say("Pictures: " + std::to_string(pictures) + ". Text and scripts...");

    TextLibrary texts(pkg);
    wait(texts, progress);
    std::string all = "\xEF\xBB\xBF" "file,key,en,de,it,nl,voice\n";
    for (const TextFile &file : texts.files()) {
        std::string one = "\xEF\xBB\xBF" "key,en,de,it,nl,voice\n";
        for (const TextLine &line : file.lines) {
            std::string row = csv(line.key);
            for (const std::string &t : line.text) row += "," + csv(t);
            row += "," + csv(line.voice) + "\n";
            one += row;
            all += csv(file.name) + "," + row;
        }
        write(out / "text" / (safe(file.name) + ".csv"), one);
    }
    write(out / "text" / "all.csv", all);
    for (const Script &script : texts.scripts()) write(out / "scripts" / (safe(script.name) + ".txt"), script.listing);
    progress.fraction = 0.65f;

    progress.say("Looking for what nothing names...");
    UnusedLibrary unused(psp_game, eboot);
    wait(unused, progress);
    std::string report = "What the disc holds but no other file (nor the game's program) names.\n"
                         "The game could still build a name as it runs: these are candidates, not certainties.\n\n";
    report += "Sounds (" + std::to_string(unused.sounds().size()) + "):\n";
    for (const std::string &s : unused.sounds()) report += "  " + s + "\n";
    report += "\nPictures (" + std::to_string(unused.textures().size()) + "):\n";
    for (const std::string &t : unused.textures()) report += "  " + t + "\n";
    report += "\nThe program's strings, developer messages first:\n";
    for (const int kind : {1, 2, 3})
        for (const std::string &s : unused.executable_strings())
            if (executable_string_kind(s) == kind) report += "  " + s + "\n";
    write(out / "unused.txt", report);
    progress.fraction = 0.7f;

    std::size_t models = 0u, levels = 0u, raw = 0u;
    if (what.models || what.levels) {
        ModelLibrary library(pkg, eboot);
        wait(library, progress);
        if (what.models)
            for (std::size_t i = 0u; i < library.entries().size(); ++i) {
                if (progress.cancel) throw std::runtime_error("Cancelled");
                const ModelEntry &entry = library.entries()[i];
                for (std::size_t p = 0u; p < entry.packages.size(); ++p) {
                    std::string error;
                    const std::optional<Model> model = library.load(entry, p, error);
                    if (!model) continue;
                    const std::string stem = safe(entry.name.substr(0u, entry.name.rfind('.')));
                    const fs::path folder = out / "models" / (entry.named ? "" : "unnamed") / safe(fs::path(entry.packages[p]).stem().string());
                    if (export_glb(*model, entry.name, 0u, folder / (stem + ".glb")).empty()) ++models;
                }
                if (i % 200u == 0u) progress.say("Models: " + std::to_string(models) + " of about " + std::to_string(library.entries().size()));
                progress.fraction = 0.7f + 0.2f * static_cast<float>(i + 1u) / static_cast<float>(library.entries().size());
            }
        if (what.levels)
            for (const LevelEntry &level : library.levels()) {
                if (progress.cancel) throw std::runtime_error("Cancelled");
                progress.say("Level " + level.name + "...");
                std::string error;
                const std::optional<Model> model = library.load_level(level, error);
                if (model && export_glb(*model, level.name, 1u << 3, out / "levels" / (safe(level.name) + ".glb")).empty()) ++levels;
            }
    }
    if (what.raw) {
        progress.say("Every package's files as they are...");
        for (const fs::path &package : package_files(pkg))
            for (const DiscFile &file : package_table(package))
                if (const std::optional<std::string> bytes = read_disc_file(file)) {
                    write(out / "raw" / safe(package.stem().string()) / safe(file.name), *bytes);
                    ++raw;
                }
    }
    progress.fraction = 1.f;
    std::string done = std::to_string(count) + " sounds, " + std::to_string(pictures) + " pictures, " +
                       std::to_string(texts.files().size()) + " text files, " + std::to_string(texts.scripts().size()) + " scripts";
    if (what.models) done += ", " + std::to_string(models) + " models";
    if (what.levels) done += ", " + std::to_string(levels) + " levels";
    if (what.raw) done += ", " + std::to_string(raw) + " raw files";
    progress.say(done + " in " + out.string());
}

}  // namespace oceancrab
