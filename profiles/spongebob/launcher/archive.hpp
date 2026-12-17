#pragma once
// The launcher's sound test and texture gallery: every sound and picture on the
// player's disc, to play, look at and save (NOTES.md, 2026-12-16 (4)).
//
// Sounds: USRDIR/sound/<folder>/*.wav and the .wav inside the packages (the mini
// games'), all PSP VAG ("VAGp": big-endian data size @0x0C and rate @0x10, the
// name @0x20, 16-byte ADPCM blocks from 0x30). Folders: music, common (effects),
// common_sb (SpongeBob's lines), common_mb, <level> (its effects) and
// <level>_en / _de (its voices in English / German).
// Pictures: the .rtf textures in the packages (decode_texture, models.hpp) and a
// few plain .bmp (Incoming!!'s stickers). A .spx is a sprite sheet: "spx\0" @8,
// sprite count @0x14, then chunks (u32 tag, u32 size): 0x4001 the sprites, one
// float u0, v0, u1, v1 each; 0x4000 u32 count and the texture's name[0x20].

#include "models.hpp"

#include <array>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace oceancrab {

// A file of the disc: loose (stored == 0), or an entry of a package.
struct DiscFile {
    std::filesystem::path path;  // the file, or its package
    std::string name;            // as the disc spells it
    std::uint32_t offset{}, stored{}, size{};
    bool gzip{};
};
[[nodiscard]] std::optional<std::string> read_disc_file(const DiscFile &file);
// A package's entries (its table only), and the packages of a folder, sorted.
[[nodiscard]] std::vector<DiscFile> package_table(const std::filesystem::path &pkg);
[[nodiscard]] std::vector<std::filesystem::path> package_files(const std::filesystem::path &folder);

// ---- Sounds

struct SoundEntry {
    std::string name;   // "SL09_PK_Line1"
    std::string group;  // "Music", "Voices (English)", "Voices (German)", "Effects"
    std::string where;  // "Krusty Krab", "Mini games (chkpls.pkg)"...
    DiscFile file;
    std::uint32_t rate{};
    double seconds{};
};

// Mono 16-bit at the sound's own rate.
struct Sound {
    std::uint32_t rate{};
    std::vector<std::int16_t> samples;
};
[[nodiscard]] std::optional<Sound> decode_sound(const std::string &vag);
// Stereo float at kMixRate, for the Mixer.
[[nodiscard]] std::vector<float> sound_for_mixer(const Sound &sound);
// A RIFF WAVE file (16-bit PCM, mono).
[[nodiscard]] std::string wave_file(const Sound &sound);

class SoundLibrary {
public:
    explicit SoundLibrary(std::filesystem::path psp_game);
    ~SoundLibrary();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // Once ready: by group, then where, then name.
    [[nodiscard]] const std::vector<SoundEntry> &entries() const { return entries_; }

private:
    void scan();
    std::filesystem::path folder_;
    std::vector<SoundEntry> entries_;
    std::atomic<bool> ready_{false}, stop_{false};
    std::atomic<float> progress_{0.f};
    std::thread thread_;
};

// ---- Pictures

struct SpriteSheet {
    std::string name;  // "buttons.spx"
    std::string package;
    std::vector<std::array<float, 4>> sprites;  // u0, v0, u1, v1 (v = 0: the top of the upright picture)
};

struct TextureEntry {
    std::string name;            // "loading01.rtf" (lower case)
    std::vector<DiscFile> files;  // one per package that has it
    std::vector<SpriteSheet> sheets;  // the sprite sheets cut from it
};

class TextureLibrary {
public:
    explicit TextureLibrary(std::filesystem::path pkg_folder);
    ~TextureLibrary();
    [[nodiscard]] bool ready() const { return ready_; }
    [[nodiscard]] float progress() const { return progress_; }
    // Once ready: sorted by name.
    [[nodiscard]] const std::vector<TextureEntry> &entries() const { return entries_; }

private:
    void scan();
    std::filesystem::path folder_;
    std::vector<TextureEntry> entries_;
    std::atomic<bool> ready_{false}, stop_{false};
    std::atomic<float> progress_{0.f};
    std::thread thread_;
};

// An .rtf (stored upside down) or a .bmp, as RGBA, upright. `format` says what it was ("8-bit, 256 colours"...).
[[nodiscard]] std::optional<ModelTexture> decode_picture(const DiscFile &file, std::string *format = nullptr);

}  // namespace oceancrab
