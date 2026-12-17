#include "spongebob_texture_pack.hpp"

#include "spongebob_photo.hpp"
#include "spongebob_render_config.hpp"

#include <imgui.h>

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#include <stb_image.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace spongebob {
namespace fs = std::filesystem;
namespace {

std::atomic<std::uint32_t> g_generation{1u};

struct Picture {
    std::uint32_t width{}, height{};
    std::vector<std::byte> rgba;
    bool failed{};
};

std::mutex g_mutex;
std::uint32_t g_index_generation = 0u;                     // the generation g_files was scanned for
std::unordered_map<std::uint64_t, fs::path> g_files;       // hash -> PNG in the pack
std::unordered_map<std::uint64_t, Picture> g_pictures;     // loaded ones
std::unordered_set<std::uint64_t> g_dumped;                // this run
std::size_t g_replaced = 0u;                               // textures swapped since the last reload
std::string g_status;

fs::path data_folder(const char *variable, const char *leaf) {
    const auto has_text = [](const char *text) { return text != nullptr && *text != '\0'; };
    if (const char *path = std::getenv(variable); has_text(path)) return path;
#ifdef _WIN32
    if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) return fs::path(data) / "OceanCrab" / "mods" / leaf;
#endif
    if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) return fs::path(data) / "oceancrab" / "mods" / leaf;
    if (const char *home = std::getenv("HOME"); has_text(home))
        return fs::path(home) / ".local" / "share" / "oceancrab" / "mods" / leaf;
    return fs::path("mods") / leaf;
}

// FNV-1a over the size and level 0's pixels.
std::uint64_t texture_hash(std::uint32_t width, std::uint32_t height, const std::byte *rgba) {
    std::uint64_t hash = 0xCBF29CE484222325ull;
    const auto mix = [&](std::uint8_t byte) {
        hash ^= byte;
        hash *= 0x100000001B3ull;
    };
    for (int i = 0; i < 4; ++i) mix(static_cast<std::uint8_t>(width >> (8 * i)));
    for (int i = 0; i < 4; ++i) mix(static_cast<std::uint8_t>(height >> (8 * i)));
    const std::size_t bytes = static_cast<std::size_t>(width) * height * 4u;
    for (std::size_t i = 0; i < bytes; ++i) mix(static_cast<std::uint8_t>(rgba[i]));
    return hash;
}

std::string hash_name(std::uint64_t hash) {
    char text[17];
    std::snprintf(text, sizeof text, "%016llx", static_cast<unsigned long long>(hash));
    return text;
}

// Under g_mutex: the pack's PNGs by name, scanned once per generation.
void index_pack() {
    const std::uint32_t generation = g_generation.load();
    if (g_index_generation == generation) return;
    g_index_generation = generation;
    g_files.clear();
    g_pictures.clear();
    g_replaced = 0u;
    std::error_code error;
    const fs::path folder = texture_pack_folder();
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, error), end;
         !error && it != end; it.increment(error)) {
        if (!it->is_regular_file(error)) continue;
        const fs::path &path = it->path();
        std::string ext = path.extension().string();
        for (char &c : ext) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        const std::string stem = path.stem().string();
        if (ext != ".png" || stem.size() != 16u) continue;
        char *last = nullptr;
        const unsigned long long hash = std::strtoull(stem.c_str(), &last, 16);
        if (last != stem.c_str() + 16) continue;
        g_files[hash] = path;
    }
    g_status = std::to_string(g_files.size()) + " pictures in the pack";
    std::cerr << "[textures] pack: " << g_files.size() << " pictures in " << folder.string() << "\n";
}

}  // namespace

bool apply_mods_key(ModsConfiguration &settings, const std::string &key, const std::string &value) {
    std::string v = value;
    for (char &c : v) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    bool flag = false;
    if (v == "1" || v == "true" || v == "on" || v == "yes") flag = true;
    else if (v == "0" || v == "false" || v == "off" || v == "no") flag = false;
    else return false;
    if (key == "texturepack") settings.texture_pack = flag;
    else if (key == "dumptextures") settings.dump_textures = flag;
    else return false;
    return true;
}

std::uint32_t texture_pack_generation() noexcept { return g_generation.load(std::memory_order_relaxed); }

fs::path texture_pack_folder() { return data_folder("PSPRECOMP_TEXTURE_PACK", "textures"); }
fs::path texture_dump_folder() { return data_folder("PSPRECOMP_TEXTURE_DUMP", "dump"); }

bool texture_pack_apply(std::uint32_t &width, std::uint32_t &height, std::uint32_t &mips, std::vector<std::byte> &rgba) {
    const ModsConfiguration &settings = spongebob_render_configuration().mods;
    if (!settings.texture_pack && !settings.dump_textures) return false;
    if (width == 0u || height == 0u || rgba.size() < static_cast<std::size_t>(width) * height * 4u) return false;
    const std::lock_guard lock(g_mutex);
    if (settings.texture_pack) index_pack();
    // No pack pictures and no dumping: skip the hash (the usual case costs nothing).
    if (!settings.dump_textures && g_files.empty()) return false;
    const std::uint64_t hash = texture_hash(width, height, rgba.data());
    if (settings.dump_textures && g_dumped.insert(hash).second) {
        const fs::path folder = texture_dump_folder();
        const fs::path path = folder / (hash_name(hash) + ".png");
        std::error_code error;
        if (!fs::exists(path, error)) {
            fs::create_directories(folder, error);
            write_png(path, reinterpret_cast<const std::uint8_t *>(rgba.data()), width, height, width * 4u, false, true);
        }
    }
    if (!settings.texture_pack) return false;
    const auto file = g_files.find(hash);
    if (file == g_files.end()) return false;
    Picture &picture = g_pictures[hash];
    if (picture.rgba.empty() && !picture.failed) {
        int w = 0, h = 0, channels = 0;
        stbi_uc *pixels = stbi_load(file->second.string().c_str(), &w, &h, &channels, 4);
        if (pixels == nullptr || w <= 0 || h <= 0 || w > 8192 || h > 8192) {
            picture.failed = true;
            std::cerr << "[textures] cannot read " << file->second.string() << "\n";
        } else {
            picture.width = static_cast<std::uint32_t>(w);
            picture.height = static_cast<std::uint32_t>(h);
            picture.rgba.resize(static_cast<std::size_t>(w) * h * 4u);
            std::memcpy(picture.rgba.data(), pixels, picture.rgba.size());
        }
        if (pixels != nullptr) stbi_image_free(pixels);
    }
    if (picture.failed) return false;
    width = picture.width;
    height = picture.height;
    mips = 1u;
    rgba = picture.rgba;
    ++g_replaced;
    return true;
}

void texture_pack_menu() {
    ModsConfiguration &settings = spongebob_render_configuration_mutable().mods;
    ImGui::SeparatorText("Texture pack");
    if (ImGui::Checkbox("Use texture pack", &settings.texture_pack)) {
        save_spongebob_setting("Mods", "TexturePack", settings.texture_pack ? "true" : "false");
        g_generation.fetch_add(1u);
    }
    ImGui::SetItemTooltip("Pictures in the mods/textures folder replace the game's textures with the same\n"
                          "name, at any size. Vulkan renderer only.");
    ImGui::SameLine();
    if (ImGui::Button("Reload")) g_generation.fetch_add(1u);
    ImGui::SetItemTooltip("Read the folder again after adding or editing pictures.");
    if (ImGui::Checkbox("Dump textures (for making a pack)", &settings.dump_textures))
        save_spongebob_setting("Mods", "DumpTextures", settings.dump_textures ? "true" : "false");
    ImGui::SetItemTooltip("Every texture the game shows is saved once to mods/dump as <name>.png.\n"
                          "Copy the ones to change into mods/textures and edit them there.");
    {
        const std::lock_guard lock(g_mutex);
        if (settings.texture_pack && !g_status.empty())
            ImGui::TextDisabled("%s, %zu textures replaced", g_status.c_str(), g_replaced);
        if (settings.dump_textures) ImGui::TextDisabled("%zu textures dumped this run", g_dumped.size());
    }
    ImGui::TextDisabled("Pack: %s", texture_pack_folder().string().c_str());
}

}  // namespace spongebob
