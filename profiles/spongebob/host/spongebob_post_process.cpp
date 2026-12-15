#include "spongebob_post_process.hpp"

#include <imgui.h>

#include <algorithm>
#include <cstdio>
#include <array>
#include <cstdlib>
#include <iterator>

namespace spongebob {
namespace {

struct Field {
    const char *key;    // .ini key, lowercase when compared
    const char *label;  // in the menu
    std::int32_t PostProcessConfiguration::*value;
    std::int32_t minimum, maximum;
    const char *tip;
};

constexpr std::array kFields{
    Field{"MotionBlur", "Motion blur", &PostProcessConfiguration::motion_blur, 0, 90,
          "Blends each frame with the ones before it."},
    Field{"Bloom", "Bloom", &PostProcessConfiguration::bloom, 0, 200, "Bright parts glow."},
    Field{"BloomThreshold", "Bloom threshold", &PostProcessConfiguration::bloom_threshold, 0, 100,
          "How bright a part must be to glow."},
    Field{"Vignette", "Vignette", &PostProcessConfiguration::vignette, 0, 100, "Darker corners."},
    Field{"Saturation", "Saturation", &PostProcessConfiguration::saturation, 0, 200, "0 = black and white."},
    Field{"Contrast", "Contrast", &PostProcessConfiguration::contrast, 50, 150, nullptr},
    Field{"Brightness", "Brightness", &PostProcessConfiguration::brightness, -50, 50, nullptr},
    Field{"Gamma", "Gamma", &PostProcessConfiguration::gamma, 50, 200, "Above 100 lifts the shadows."},
    Field{"Warmth", "Warmth", &PostProcessConfiguration::warmth, -100, 100, "Negative = cooler (bluer)."},
    Field{"Sharpen", "Sharpen", &PostProcessConfiguration::sharpen, 0, 100, nullptr},
    Field{"Grain", "Film grain", &PostProcessConfiguration::grain, 0, 100, nullptr},
    Field{"Scanlines", "Scanlines", &PostProcessConfiguration::scanlines, 0, 100, "Lines of an old TV."},
    Field{"ChromaticAberration", "Chromatic aberration", &PostProcessConfiguration::chromatic, 0, 100,
          "Colors split toward the edges, like a cheap lens."},
    Field{"Tint", "Tint", &PostProcessConfiguration::tint, 0, 100, "Washes the picture in the tint color."},
    Field{"Warp", "Warp", &PostProcessConfiguration::warp, 0, 100, "The picture wobbles, as if under water or in a fever."},
    Field{"Pulse", "Heartbeat", &PostProcessConfiguration::pulse, 0, 100, "The corners darken with a heartbeat."},
    Field{"AmbientOcclusion", "Ambient occlusion", &PostProcessConfiguration::ambient_occlusion, 0, 100,
          "Shade in corners, under ledges and where things touch, worked out from the depth of each pixel.\n"
          "Drawn under the HUD."},
    Field{"LightRays", "Light rays", &PostProcessConfiguration::light_rays, 0, 100,
          "Shafts of sunlight from the surface; rocks and buildings cast them aside."},
};

// Drawn inside the frame (before the HUD), not by the post-processing passes.
bool in_frame_effect(std::int32_t PostProcessConfiguration::*field) {
    return field == &PostProcessConfiguration::ambient_occlusion || field == &PostProcessConfiguration::light_rays;
}

std::string lowercase(std::string text) {
    for (char &c : text) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
    return text;
}

bool parse_bool(const std::string &value, bool &out) {
    const std::string v = lowercase(value);
    if (v == "1" || v == "true" || v == "on" || v == "yes") out = true;
    else if (v == "0" || v == "false" || v == "off" || v == "no") out = false;
    else return false;
    return true;
}

PostProcessConfiguration make(std::initializer_list<std::pair<std::int32_t PostProcessConfiguration::*, std::int32_t>> values,
                              bool fxaa = false, std::uint32_t tint_color = 0x8A0000u) {
    PostProcessConfiguration post{};
    post.enabled = true;
    post.fxaa = fxaa;
    post.tint_color = tint_color;
    for (const auto &[field, value] : values) post.*field = value;
    return post;
}

using P = PostProcessConfiguration;
const std::array kPresets{
    PostProcessPreset{"Off", PostProcessConfiguration{}},
    PostProcessPreset{"Vivid", make({{&P::saturation, 130}, {&P::contrast, 108}, {&P::bloom, 40}, {&P::sharpen, 35}}, true)},
    PostProcessPreset{"Cinematic", make({{&P::motion_blur, 35}, {&P::bloom, 60}, {&P::bloom_threshold, 55},
                                         {&P::vignette, 45}, {&P::contrast, 112}, {&P::saturation, 90},
                                         {&P::warmth, 25}, {&P::grain, 20}}, true)},
    PostProcessPreset{"Dreamy", make({{&P::motion_blur, 55}, {&P::bloom, 120}, {&P::bloom_threshold, 35},
                                      {&P::saturation, 115}, {&P::brightness, 5}, {&P::vignette, 25}})},
    PostProcessPreset{"Retro TV", make({{&P::scanlines, 70}, {&P::chromatic, 45}, {&P::vignette, 55},
                                        {&P::grain, 35}, {&P::saturation, 85}, {&P::bloom, 30}})},
    PostProcessPreset{"Noir", make({{&P::saturation, 0}, {&P::contrast, 135}, {&P::vignette, 70},
                                    {&P::grain, 45}, {&P::gamma, 90}})},
    // Scary looks.
    PostProcessPreset{"Nightmare", make({{&P::saturation, 35}, {&P::contrast, 125}, {&P::gamma, 85}, {&P::tint, 60},
                                         {&P::vignette, 55}, {&P::pulse, 60}, {&P::grain, 35}, {&P::chromatic, 35},
                                         {&P::warp, 25}, {&P::motion_blur, 30}}, false, 0x8A0000u), true},
    PostProcessPreset{"Haunted VHS", make({{&P::scanlines, 75}, {&P::chromatic, 70}, {&P::grain, 55},
                                           {&P::saturation, 50}, {&P::tint, 30}, {&P::vignette, 50}, {&P::warp, 35},
                                           {&P::contrast, 115}, {&P::brightness, -5}}, false, 0x2F6B3Au), true},
    PostProcessPreset{"Ashen Fog", make({{&P::saturation, 20}, {&P::contrast, 70}, {&P::brightness, 12},
                                         {&P::gamma, 120}, {&P::bloom, 90}, {&P::bloom_threshold, 30}, {&P::tint, 25},
                                         {&P::grain, 45}, {&P::vignette, 35}, {&P::motion_blur, 25}}, false, 0xB0A890u), true},
    PostProcessPreset{"Blood Moon", make({{&P::tint, 75}, {&P::contrast, 135}, {&P::gamma, 80}, {&P::saturation, 60},
                                          {&P::vignette, 80}, {&P::bloom, 60}, {&P::bloom_threshold, 40},
                                          {&P::grain, 20}, {&P::pulse, 30}}, false, 0xB00010u), true},
    PostProcessPreset{"Drowned", make({{&P::tint, 55}, {&P::warp, 70}, {&P::motion_blur, 50}, {&P::saturation, 45},
                                       {&P::gamma, 85}, {&P::vignette, 60}, {&P::chromatic, 25}, {&P::brightness, -8}},
                                      false, 0x0E5A5Au), true},
    PostProcessPreset{"Night Vision", make({{&P::tint, 90}, {&P::saturation, 0}, {&P::contrast, 130}, {&P::gamma, 140},
                                            {&P::grain, 70}, {&P::scanlines, 40}, {&P::vignette, 75}, {&P::bloom, 60},
                                            {&P::bloom_threshold, 45}}, false, 0x30FF60u), true},
};

const PostProcessConfiguration *g_override = nullptr;

std::string tint_text(std::uint32_t color) {
    char text[8];
    std::snprintf(text, sizeof text, "%06X", color & 0xFFFFFFu);
    return text;
}

// One row of preset buttons, wrapping at the window's edge.
bool preset_row(const char *label, bool scary, PostProcessConfiguration &post, bool save) {
    bool changed = false;
    ImGui::TextUnformatted(label);
    const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
    for (const PostProcessPreset &preset : kPresets) {
        if (preset.scary != scary) continue;
        const float width = ImGui::CalcTextSize(preset.name).x + ImGui::GetStyle().FramePadding.x * 2.0f;
        ImGui::SameLine();
        if (ImGui::GetCursorScreenPos().x + width > right) ImGui::NewLine();
        if (scary) ImGui::PushStyleColor(ImGuiCol_Button, IM_COL32(110, 18, 18, 255));
        if (ImGui::SmallButton(preset.name)) {
            // A look leaves the custom shader alone.
            const std::string shader = post.shader;
            const auto params = post.shader_params;
            const std::int32_t occlusion = post.ambient_occlusion, rays = post.light_rays;
            post = preset.settings;
            post.shader = shader;
            post.shader_params = params;
            post.ambient_occlusion = occlusion;
            post.light_rays = rays;
            if (save) post_process_save(post);
            changed = true;
        }
        if (scary) ImGui::PopStyleColor();
    }
    return changed;
}

}  // namespace

bool apply_post_process_key(PostProcessConfiguration &post, const std::string &key, const std::string &value) {
    if (key == "enabled") return parse_bool(value, post.enabled);
    if (key == "fxaa") return parse_bool(value, post.fxaa);
    if (key == "shader") {
        post.shader = value;
        return value.find_first_of("/\\") == std::string::npos;  // a file name, not a path
    }
    if (key.rfind("shaderparam", 0u) == 0u && key.size() == 12u && key[11] >= '1' && key[11] <= '4') {
        char *end = nullptr;
        const long number = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str() || *end != '\0' || number < 0 || number > 100) return false;
        post.shader_params[static_cast<std::size_t>(key[11] - '1')] = static_cast<std::int32_t>(number);
        return true;
    }
    if (key == "tintcolor") {
        char *end = nullptr;
        const unsigned long color = std::strtoul(value.c_str(), &end, 16);
        if (end == value.c_str() || *end != '\0' || color > 0xFFFFFFul) return false;
        post.tint_color = static_cast<std::uint32_t>(color);
        return true;
    }
    for (const Field &field : kFields) {
        if (key != lowercase(field.key)) continue;
        char *end = nullptr;
        const long number = std::strtol(value.c_str(), &end, 10);
        if (end == value.c_str() || *end != '\0' || number < field.minimum || number > field.maximum) return false;
        post.*field.value = static_cast<std::int32_t>(number);
        return true;
    }
    return false;
}

bool post_process_active(const PostProcessConfiguration &post) noexcept {
    if (!post.enabled) return false;
    if (post.fxaa) return true;
    const PostProcessConfiguration neutral{};
    for (const Field &field : kFields)
        if (field.value != &PostProcessConfiguration::bloom_threshold && !in_frame_effect(field.value) &&
            post.*field.value != neutral.*field.value)
            return true;
    return false;
}

const PostProcessConfiguration &post_process_effective() noexcept {
    return g_override != nullptr ? *g_override : spongebob_render_configuration().post;
}

void post_process_override(const PostProcessConfiguration *post) noexcept { g_override = post; }

const PostProcessPreset *post_process_presets(std::size_t &count) noexcept {
    count = kPresets.size();
    return kPresets.data();
}

void post_process_save(const PostProcessConfiguration &post) {
    save_spongebob_setting("PostProcess", "Enabled", post.enabled ? "true" : "false");
    save_spongebob_setting("PostProcess", "FXAA", post.fxaa ? "true" : "false");
    save_spongebob_setting("PostProcess", "TintColor", tint_text(post.tint_color));
    for (const Field &field : kFields) save_spongebob_setting("PostProcess", field.key, std::to_string(post.*field.value));
}

bool post_process_editor(PostProcessConfiguration &post, bool save) {
    bool changed = false;
    ImGui::PushID(&post);
    changed |= preset_row("Look:", false, post, save);
    changed |= preset_row("Scary:", true, post, save);
    if (ImGui::Checkbox("Effects on", &post.enabled)) {
        changed = true;
        if (save) save_spongebob_setting("PostProcess", "Enabled", post.enabled ? "true" : "false");
    }
    ImGui::BeginDisabled(!post.enabled);
    if (ImGui::Checkbox("FXAA (smooths jagged edges)", &post.fxaa)) {
        changed = true;
        if (save) save_spongebob_setting("PostProcess", "FXAA", post.fxaa ? "true" : "false");
    }
    for (const Field &field : kFields) {
        int value = post.*field.value;
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::SliderInt(field.label, &value, field.minimum, field.maximum, "%d%%")) {
            post.*field.value = static_cast<std::int32_t>(value);
            changed = true;
        }
        if (field.tip != nullptr) ImGui::SetItemTooltip("%s", field.tip);
        if (save && ImGui::IsItemDeactivatedAfterEdit())
            save_spongebob_setting("PostProcess", field.key, std::to_string(post.*field.value));
        if (field.value == &PostProcessConfiguration::tint) {
            ImGui::SameLine();
            float rgb[3];
            for (int i = 0; i < 3; ++i) rgb[i] = static_cast<float>((post.tint_color >> (16 - 8 * i)) & 0xFFu) / 255.0f;
            if (ImGui::ColorEdit3("##tint_color", rgb, ImGuiColorEditFlags_NoInputs)) {
                post.tint_color = 0u;
                for (int i = 0; i < 3; ++i)
                    post.tint_color |= static_cast<std::uint32_t>(std::clamp(rgb[i], 0.0f, 1.0f) * 255.0f + 0.5f) << (16 - 8 * i);
                changed = true;
            }
            if (save && ImGui::IsItemDeactivatedAfterEdit())
                save_spongebob_setting("PostProcess", "TintColor", tint_text(post.tint_color));
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

}  // namespace spongebob
