#pragma once
// The model viewer's export: a model or a whole level as one glTF 2.0 binary
// (.glb) that Blender opens (File > Import > glTF 2.0): the mesh as triangles,
// one material per texture (PNG inside the file, its alpha kept), and the
// vertex colours. Skinned models are exported in their bind pose, without bones.

#include "models.hpp"

#include <filesystem>
#include <cstdint>
#include <string>
#include <vector>

namespace oceancrab {

// Writes `model` to `file`, leaving out the groups in `hidden` (Model::Strip::group,
// one bit each). Returns "" or what went wrong.
// A PNG of the texture's RGBA (stored deflate: big, but any program reads it).
std::vector<std::uint8_t> encode_png(const ModelTexture &texture);

std::string export_glb(const Model &model, const std::string &name, unsigned hidden, const std::filesystem::path &file);

}  // namespace oceancrab
