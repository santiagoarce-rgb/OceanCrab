// Live texture inspector: see spongebob_texture_inspector.hpp.

#include "spongebob_texture_inspector.hpp"

#include "spongebob_game_control.hpp"
#include "spongebob_menu.hpp"
#include "spongebob_render_config.hpp"

#include <SDL.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace spongebob::texinspect {
namespace {

struct Entry {
    DrawInfo info{};
    std::uint32_t draws{};
    std::uint32_t vertices{};
    bool hidden_now{};  // dropped in that frame
};

std::mutex g_mutex;
std::atomic<bool> g_active{false};
bool g_window_open = false;

std::unordered_map<std::uint64_t, Entry> g_current;
std::vector<std::pair<std::uint64_t, Entry>> g_last;  // last finished frame
std::uint64_t g_frame = 0u;

std::unordered_set<std::uint64_t> g_hidden;
std::optional<std::uint64_t> g_solo;
std::optional<std::uint64_t> g_blink;
bool g_solo_keeps_2d = true;

std::uint64_t g_selected = 0u;
bool g_has_selected = false;
std::uint64_t g_preview_request = 0u;  // key wanted, 0 = none
std::uint64_t g_preview_key = 0u;
std::uint32_t g_preview_w = 0u, g_preview_h = 0u;
std::vector<std::uint8_t> g_preview_rgba;
std::uint64_t g_preview_version = 0u;

void refresh_active() {
    g_active = g_window_open || !g_hidden.empty() || g_solo.has_value() || g_blink.has_value();
}

const char *format_name(std::uint32_t format) {
    static const char *names[] = {"565", "5551", "4444", "8888", "CLUT4", "CLUT8",
                                  "CLUT16", "CLUT32", "DXT1", "DXT3", "DXT5"};
    return format < 11u ? names[format] : "?";
}

const char *clut_format_name(std::uint32_t format) {
    static const char *names[] = {"565", "5551", "4444", "8888"};
    return names[format & 3u];
}

bool is_clut(std::uint32_t format) { return format >= 4u && format <= 7u; }

std::string describe(const DrawInfo &d) {
    char text[512];
    std::snprintf(text, sizeof text,
                  "addr=%08X fmt=%s(%u) size=%ux%u bufw=%u swizzle=%d mips=%u clut=%08X clutfmt=%s "
                  "clutctl=%06X tfunc=%06X uvgen=%u wrap=%06X filter=%06X blend_en=%d blend=%06X "
                  "atest=%d light=%d through=%d prim=%u",
                  d.address, format_name(d.format), d.format, d.width, d.height, d.buffer_width,
                  d.swizzled ? 1 : 0, d.mip_levels, d.clut_address, clut_format_name(d.clut_format),
                  d.clut_control, d.tfunc, d.uvgen, d.wrap, d.filter, d.blend_enabled ? 1 : 0, d.blend,
                  d.alpha_test ? 1 : 0, d.lighting ? 1 : 0, d.through ? 1 : 0, d.primitive);
    return text;
}

// --- UI-side preview texture (SDL_Renderer) ---------------------------------
SDL_Texture *g_sdl_preview = nullptr;
std::uint64_t g_sdl_version = 0u;

void sync_preview_texture() {
    std::lock_guard lock(g_mutex);
    if (g_sdl_version == g_preview_version) return;
    g_sdl_version = g_preview_version;
    if (g_sdl_preview != nullptr) SDL_DestroyTexture(g_sdl_preview);
    g_sdl_preview = nullptr;
    SDL_Renderer *renderer = menu_renderer();
    if (renderer == nullptr || g_preview_rgba.empty()) return;
    // ABGR8888 on little endian = bytes R, G, B, A.
    g_sdl_preview = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC,
                                      static_cast<int>(g_preview_w), static_cast<int>(g_preview_h));
    if (g_sdl_preview == nullptr) return;
    SDL_SetTextureBlendMode(g_sdl_preview, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(g_sdl_preview, SDL_ScaleModeNearest);
    SDL_UpdateTexture(g_sdl_preview, nullptr, g_preview_rgba.data(), static_cast<int>(g_preview_w * 4u));
}

void dump_selected(const DrawInfo &info) {
    std::lock_guard lock(g_mutex);
    std::error_code ec;
    std::filesystem::create_directories("texture_dumps", ec);
    char base[96];
    std::snprintf(base, sizeof base, "texture_dumps/tex_%08X_clut_%08X", info.address, info.clut_address);
    const std::string text = describe(info);
    if (std::FILE *f = std::fopen((std::string(base) + ".txt").c_str(), "w")) {
        std::fprintf(f, "%s\n", text.c_str());
        std::fclose(f);
    }
    if (g_preview_key == key_of(info.address, info.clut_address) && !g_preview_rgba.empty()) {
        if (SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormatFrom(
                g_preview_rgba.data(), static_cast<int>(g_preview_w), static_cast<int>(g_preview_h), 32,
                static_cast<int>(g_preview_w * 4u), SDL_PIXELFORMAT_ABGR8888)) {
            SDL_SaveBMP(surface, (std::string(base) + ".bmp").c_str());
            SDL_FreeSurface(surface);
        }
    }
    std::cerr << "[texinspect] dumped " << base << " " << text << "\n";
}

}  // namespace

bool active() noexcept { return g_active.load(std::memory_order_relaxed); }

bool on_textured_draw(const DrawInfo &draw, bool &want_preview) {
    want_preview = false;
    const std::uint64_t key = key_of(draw.address, draw.clut_address);
    std::lock_guard lock(g_mutex);
    bool drop = g_hidden.count(key) != 0u;
    if (g_solo && *g_solo != key && !(g_solo_keeps_2d && draw.through)) drop = true;
    if (g_blink && *g_blink == key && ((g_frame / 15u) & 1u) != 0u) drop = true;
    if (g_window_open) {
        Entry &entry = g_current[key];
        entry.info = draw;
        ++entry.draws;
        entry.vertices += draw.vertices;
        entry.hidden_now = entry.hidden_now || drop;
        if (g_preview_request == key) {
            want_preview = true;
            g_preview_request = 0u;
        }
    }
    return drop;
}

void deliver_preview(std::uint64_t key, std::uint32_t width, std::uint32_t height,
                     std::vector<std::uint8_t> rgba) {
    std::lock_guard lock(g_mutex);
    g_preview_key = key;
    g_preview_w = width;
    g_preview_h = height;
    g_preview_rgba = std::move(rgba);
    ++g_preview_version;
}

void end_frame() {
    if (!active()) return;
    std::lock_guard lock(g_mutex);
    ++g_frame;
    // Frames with no textured draws (loading, menus) keep the previous list.
    if (g_current.empty()) return;
    g_last.assign(g_current.begin(), g_current.end());
    g_current.clear();
}

void window(bool *open) {
    {
        std::lock_guard lock(g_mutex);
        g_window_open = *open;
        if (!*open) g_current.clear();
    }
    refresh_active();
    if (!*open) return;

    ImGui::SetNextWindowPos(ImVec2(40.0f, 60.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(760.0f, 560.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Textures", open)) {
        ImGui::End();
        return;
    }

    GameControl &game = game_control();
    if (game.pause_with_menu.load() || game.paused.load()) {
        ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "The game is paused: hiding a texture shows up on the next frame.");
        ImGui::SameLine();
        if (ImGui::SmallButton("Keep running")) {
            game.pause_with_menu = false;
            game.paused = false;
        }
    }

    static bool only_3d = true;
    static bool only_clut = false;
    static char filter_text[16] = "";
    ImGui::Checkbox("3D only", &only_3d);
    ImGui::SameLine();
    ImGui::Checkbox("Palette (CLUT) only", &only_clut);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(90.0f);
    ImGui::InputTextWithHint("##addr", "address", filter_text, sizeof filter_text,
                             ImGuiInputTextFlags_CharsHexadecimal);
    ImGui::SameLine();
    {
        std::lock_guard lock(g_mutex);
        if (ImGui::Button("Show all")) {
            g_hidden.clear();
            g_solo.reset();
            g_blink.reset();
        }
        ImGui::SameLine();
        ImGui::Checkbox("Solo keeps HUD", &g_solo_keeps_2d);
    }

    std::vector<std::pair<std::uint64_t, Entry>> rows;
    std::size_t hidden_count = 0u;
    {
        std::lock_guard lock(g_mutex);
        rows = g_last;
        hidden_count = g_hidden.size();
    }
    const std::uint32_t filter_address =
        filter_text[0] != '\0' ? static_cast<std::uint32_t>(std::strtoul(filter_text, nullptr, 16)) : 0u;
    std::erase_if(rows, [&](const auto &row) {
        const DrawInfo &d = row.second.info;
        if (only_3d && d.through) return true;
        if (only_clut && !is_clut(d.format)) return true;
        if (filter_address != 0u) {
            char hex[12];
            std::snprintf(hex, sizeof hex, "%08X", d.address);
            if (std::string(hex).find(filter_text) == std::string::npos) return true;
        }
        return false;
    });
    std::sort(rows.begin(), rows.end(),
              [](const auto &a, const auto &b) { return a.second.vertices > b.second.vertices; });
    ImGui::TextDisabled("%zu textures in the last frame, %zu hidden. Click a row for preview and details; "
                        "Blink makes a texture flash on screen.", rows.size(), hidden_count);

    const float details_height = 200.0f;
    if (ImGui::BeginTable("textures", 9,
                          ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                              ImGuiTableFlags_SizingFixedFit,
                          ImVec2(0.0f, -details_height))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Hide");
        ImGui::TableSetupColumn("Solo");
        ImGui::TableSetupColumn("Blink");
        ImGui::TableSetupColumn("Address");
        ImGui::TableSetupColumn("CLUT");
        ImGui::TableSetupColumn("Format");
        ImGui::TableSetupColumn("Size");
        ImGui::TableSetupColumn("Draws");
        ImGui::TableSetupColumn("Verts", ImGuiTableColumnFlags_WidthStretch);
        ImGui::TableHeadersRow();
        for (const auto &[key, entry] : rows) {
            const DrawInfo &d = entry.info;
            ImGui::PushID(static_cast<int>(key ^ (key >> 32u)));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            {
                std::lock_guard lock(g_mutex);
                bool hidden = g_hidden.count(key) != 0u;
                if (ImGui::Checkbox("##hide", &hidden)) {
                    if (hidden) g_hidden.insert(key);
                    else g_hidden.erase(key);
                }
                ImGui::TableNextColumn();
                bool solo = g_solo && *g_solo == key;
                if (ImGui::Checkbox("##solo", &solo)) {
                    if (solo) g_solo = key;
                    else g_solo.reset();
                }
                ImGui::TableNextColumn();
                bool blink = g_blink && *g_blink == key;
                if (ImGui::Checkbox("##blink", &blink)) {
                    if (blink) g_blink = key;
                    else g_blink.reset();
                }
            }
            ImGui::TableNextColumn();
            char label[16];
            std::snprintf(label, sizeof label, "%08X", d.address);
            const bool selected = g_has_selected && g_selected == key;
            if (ImGui::Selectable(label, selected, ImGuiSelectableFlags_SpanAllColumns |
                                                       ImGuiSelectableFlags_AllowOverlap)) {
                g_selected = key;
                g_has_selected = true;
                std::lock_guard lock(g_mutex);
                g_preview_request = key;
            }
            ImGui::TableNextColumn();
            if (is_clut(d.format)) ImGui::Text("%08X", d.clut_address);
            else ImGui::TextDisabled("-");
            ImGui::TableNextColumn();
            ImGui::Text("%s", format_name(d.format));
            ImGui::TableNextColumn();
            ImGui::Text("%ux%u", d.width, d.height);
            ImGui::TableNextColumn();
            ImGui::Text("%u", entry.draws);
            ImGui::TableNextColumn();
            ImGui::Text("%u", entry.vertices);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    // Details of the selected texture.
    ImGui::BeginChild("details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    const Entry *selected = nullptr;
    for (const auto &row : rows)
        if (g_has_selected && row.first == g_selected) selected = &row.second;
    if (selected == nullptr) {
        ImGui::TextDisabled(g_has_selected ? "The selected texture was not drawn in the last frame."
                                           : "Select a texture.");
    } else {
        sync_preview_texture();
        const DrawInfo &d = selected->info;
        bool preview_matches;
        {
            std::lock_guard lock(g_mutex);
            preview_matches = g_preview_key == g_selected;
        }
        if (g_sdl_preview != nullptr && preview_matches) {
            const float scale = std::min(180.0f / static_cast<float>(g_preview_h),
                                         240.0f / static_cast<float>(g_preview_w));
            const ImVec2 size(static_cast<float>(g_preview_w) * scale, static_cast<float>(g_preview_h) * scale);
            const ImVec2 p = ImGui::GetCursorScreenPos();
            // Checkerboard behind so alpha is visible.
            ImDrawList *dl = ImGui::GetWindowDrawList();
            for (float y = 0.0f; y < size.y; y += 8.0f)
                for (float x = 0.0f; x < size.x; x += 8.0f)
                    dl->AddRectFilled(ImVec2(p.x + x, p.y + y),
                                      ImVec2(p.x + std::min(x + 8.0f, size.x), p.y + std::min(y + 8.0f, size.y)),
                                      ((static_cast<int>(x / 8.0f) + static_cast<int>(y / 8.0f)) & 1)
                                          ? IM_COL32(90, 90, 90, 255) : IM_COL32(140, 140, 140, 255));
            ImGui::Image(static_cast<ImTextureID>(reinterpret_cast<intptr_t>(g_sdl_preview)), size);
            ImGui::SameLine();
        } else {
            ImGui::TextDisabled("(waiting for a draw to decode the preview)");
        }
        ImGui::BeginGroup();
        ImGui::Text("Address %08X  %s %ux%u  bufw %u  %s  mips %u", d.address, format_name(d.format), d.width,
                    d.height, d.buffer_width, d.swizzled ? "swizzled" : "linear", d.mip_levels);
        if (is_clut(d.format))
            ImGui::Text("CLUT %08X  %s  shift %u mask %02X start %u", d.clut_address,
                        clut_format_name(d.clut_format), (d.clut_control >> 2u) & 0x1Fu,
                        (d.clut_control >> 8u) & 0xFFu, ((d.clut_control >> 16u) & 0x1Fu) << 4u);
        ImGui::Text("tfunc %u (alpha %u, double %u)  uvgen %u  wrap %06X  filter %06X", d.tfunc & 7u,
                    (d.tfunc >> 8u) & 1u, (d.tfunc >> 16u) & 1u, d.uvgen, d.wrap, d.filter);
        ImGui::Text("blend %s %06X  alpha test %s  lighting %s  prim %u", d.blend_enabled ? "on" : "off", d.blend,
                    d.alpha_test ? "on" : "off", d.lighting ? "on" : "off", d.primitive);
        ImGui::Text("%u draws, %u vertices this frame", selected->draws, selected->vertices);
        if (ImGui::Button("Refresh preview")) {
            std::lock_guard lock(g_mutex);
            g_preview_request = g_selected;
        }
        ImGui::SameLine();
        if (ImGui::Button("Dump (.bmp + .txt)")) dump_selected(d);
        ImGui::SameLine();
        if (ImGui::Button("Copy info")) ImGui::SetClipboardText(describe(d).c_str());
        ImGui::EndGroup();
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace spongebob::texinspect
