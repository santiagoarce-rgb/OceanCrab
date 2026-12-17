#pragma once
// Texture packs ([Mods], F1 > Settings > Graphics > Texture pack): replace the
// game's textures with the player's own PNGs, at any size (texture coordinates
// are normalized by the original size, so an HD picture lines up).
//   - Each decoded texture is named by a hash of its pixels and size:
//     <16 hex digits>.png (the palette is part of the pixels, so a recolored
//     texture is a different file).
//   - DumpTextures = true writes every texture the game shows to
//     <data>/mods/dump/<hash>.png once: copy the ones to change into
//     <data>/mods/textures/ (any subfolder) and edit them there.
//   - TexturePack = true uses <data>/mods/textures/**/<hash>.png
//     (PSPRECOMP_TEXTURE_PACK=<folder>, PSPRECOMP_TEXTURE_DUMP=<folder>).
// Vulkan renderer only. Ocean Crab ships no textures.

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace spongebob {

struct ModsConfiguration;

bool apply_mods_key(ModsConfiguration &settings, const std::string &key, const std::string &value);

// Changes whenever the pack is reloaded or switched: textures decoded under an
// older generation are decoded again (and replaced) the next time they are drawn.
[[nodiscard]] std::uint32_t texture_pack_generation() noexcept;

// A freshly decoded texture (level 0 first, then its mip levels): dumps it if
// asked, and swaps in the pack's picture for it (one level) if there is one.
// True if `rgba`, `width`, `height` and `mips` were replaced.
bool texture_pack_apply(std::uint32_t &width, std::uint32_t &height, std::uint32_t &mips, std::vector<std::byte> &rgba);

[[nodiscard]] std::filesystem::path texture_pack_folder();
[[nodiscard]] std::filesystem::path texture_dump_folder();

// F1 > Settings > Graphics: the texture pack section.
void texture_pack_menu();

}  // namespace spongebob
