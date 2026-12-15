#include "spongebob_post_process.hpp"

#include <imgui.h>

#include <algorithm>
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
};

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
                              bool fxaa = false) {
    PostProcessConfiguration post{};
    post.enabled = true;
    post.fxaa = fxaa;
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
};

const PostProcessConfiguration *g_override = nullptr;

}  // namespace

bool apply_post_process_key(PostProcessConfiguration &post, const std::string &key, const std::string &value) {
    if (key == "enabled") return parse_bool(value, post.enabled);
    if (key == "fxaa") return parse_bool(value, post.fxaa);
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
        if (field.value != &PostProcessConfiguration::bloom_threshold && post.*field.value != neutral.*field.value)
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
    for (const Field &field : kFields) save_spongebob_setting("PostProcess", field.key, std::to_string(post.*field.value));
}

bool post_process_editor(PostProcessConfiguration &post, bool save) {
    bool changed = false;
    ImGui::PushID(&post);
    ImGui::TextUnformatted("Look:");
    for (const PostProcessPreset &preset : kPresets) {
        ImGui::SameLine();
        if (ImGui::SmallButton(preset.name)) {
            post = preset.settings;
            if (save) post_process_save(post);
            changed = true;
        }
    }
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
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return changed;
}

}  // namespace spongebob
