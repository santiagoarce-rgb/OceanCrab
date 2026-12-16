#pragma once
// The level music, chosen by the player (F1 > Settings > Audio, [Audio] LevelMusic):
// the game reads it from USRDIR/sound/music/<level>_bgm*.wav (PSP VAG, mono
// 16 kHz) when a level starts; another file of that folder is given instead.
//   LevelMusic = ""         each level's own
//   LevelMusic = shuffle    a different one at each level
//   LevelMusic = SL05_bgm2.wav
// The game still reads its own file (a bigger one leaves the next level without
// memory): the SAS mixer swaps the data when it plays it. Not in online co-op
// (a track of another length could end at another time on each side).

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace psprecomp {
class Runtime;
class GuestMemory;
}

namespace spongebob {

// The disc's music files ("SL01_bgm2.wav"...), sorted.
[[nodiscard]] const std::vector<std::string> &level_music_tracks(const psprecomp::Runtime &rt);
// A readable name ("Level 5 (Santa! Santa!! SANTA!!!)").
[[nodiscard]] std::string level_music_title(const std::string &file);
// Called as the game opens a file: notes the level's music and picks the other.
// Returns no file (the game always reads its own).
[[nodiscard]] std::filesystem::path level_music_file(const psprecomp::Runtime &rt, const std::string &guest_path);
// The ADPCM to play instead, when a SAS voice is given the level's music at
// `address` (its own file's data); null otherwise.
[[nodiscard]] std::shared_ptr<const std::string> level_music_replacement(const psprecomp::GuestMemory &memory,
                                                                         std::uint32_t address, std::int32_t size);
// The track playing now (the last one given to the game), "" before any.
[[nodiscard]] std::string level_music_playing();

}  // namespace spongebob
