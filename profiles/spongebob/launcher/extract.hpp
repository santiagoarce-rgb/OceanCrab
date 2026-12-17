#pragma once
// Everything on the disc in formats any program opens, from the terminal:
//   OceanCrab --extract <folder> [--models] [--levels] [--raw]
// sounds/<kind>/*.wav, textures/<package>/*.png, text/*.csv (four languages),
// scripts/*.lua.txt (listings), unused.txt; --models and --levels add .glb for
// Blender, --raw every package's files as they are. Formats: docs/formats/.

#include "setup.hpp"

#include <filesystem>

namespace oceancrab {

struct ExtractWhat {
    bool models = false, levels = false, raw = false;
};

// Throws on a missing disc; counts what it wrote in `progress`'s text.
void extract_everything(const std::filesystem::path &psp_game, const std::filesystem::path &eboot,
                        const std::filesystem::path &out, ExtractWhat what, Progress &progress);

}  // namespace oceancrab
