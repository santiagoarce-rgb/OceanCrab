#pragma once
// Subtitles for the voice lines ([Accessibility] Subtitles, SubtitleSize).
// Most of the game's 295 voice lines have no text on the disc (only 46 do, and
// the game already shows those in its dialogue box), so Ocean Crab ships none:
// the lines come from the player's own files in <data>/subtitles/<language>.txt
// (PSPRECOMP_SUBTITLES=<folder>), one line per voice:
//     HM_SL1_SB_L1<tab>SpongeBob: what he says
// The first run writes en.txt and de.txt listing every voice of the disc with
// an empty text and a guess of who speaks. Each voice is its own file under
// sound/<level>_<language>/, opened just before it plays; the subtitle shows
// for the length of the sound (its VAG header). The files are read again when
// they change.

#include <filesystem>
#include <string>

namespace psprecomp {
class Runtime;
}

namespace spongebob {

// Every file the game opens (cut_level_file): a voice line starts its subtitle.
void subtitles_file_opened(const psprecomp::Runtime &rt, const std::string &guest_path);

// Whether a subtitle is on screen (the menu then draws even when closed).
[[nodiscard]] bool subtitles_showing();

// Adds the subtitles' font to ImGui's atlas (after CreateContext, before the first frame).
void subtitles_load_font();

// Draws the current subtitle (ImGui, every frame, menu open or not).
void subtitles_overlay();

// The folder of the subtitle files (created with the templates on first use).
[[nodiscard]] std::filesystem::path subtitles_folder();

// F1 > Settings > Accessibility: the subtitle options.
void subtitles_menu();

}  // namespace spongebob
