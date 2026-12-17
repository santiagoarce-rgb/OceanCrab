#include "spongebob_accessibility.hpp"

#include <imgui.h>

#include <cstdlib>

namespace spongebob {
namespace {

constexpr const char *kFilters[] = {"Off", "Protanopia (red-blind)", "Deuteranopia (green-blind)",
                                    "Tritanopia (blue-blind)"};
constexpr const char *kFilterKeys[] = {"off", "protanopia", "deuteranopia", "tritanopia"};

bool parse_percent(const std::string &value, std::int32_t &out) {
    char *end = nullptr;
    const long number = std::strtol(value.c_str(), &end, 10);
    if (end == value.c_str() || *end != '\0' || number < 0 || number > 100) return false;
    out = static_cast<std::int32_t>(number);
    return true;
}

}  // namespace

bool apply_accessibility_key(AccessibilityConfiguration &settings, const std::string &key, const std::string &value) {
    if (key == "colorfilter") {
        std::string v = value;
        for (char &c : v) c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
        for (std::int32_t i = 0; i < 4; ++i)
            if (v == kFilterKeys[i]) {
                settings.color_filter = i;
                return true;
            }
        return false;
    }
    if (key == "colorfilterstrength") return parse_percent(value, settings.color_filter_strength);
    if (key == "highcontrast") return parse_percent(value, settings.high_contrast);
    return false;
}

bool accessibility_filters_active(const AccessibilityConfiguration &settings) noexcept {
    return (settings.color_filter != 0 && settings.color_filter_strength > 0) || settings.high_contrast > 0;
}

void accessibility_menu() {
    AccessibilityConfiguration &settings = spongebob_render_configuration_mutable().accessibility;
    ImGui::SeparatorText("Color");
    int filter = settings.color_filter;
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::Combo("Color blindness filter", &filter, kFilters, 4)) {
        settings.color_filter = filter;
        save_spongebob_setting("Accessibility", "ColorFilter", kFilterKeys[filter]);
    }
    ImGui::SetItemTooltip("Shifts the colors you cannot tell apart toward ones you can.\n"
                          "Works with the other effects off (Vulkan window only).");
    ImGui::BeginDisabled(settings.color_filter == 0);
    int strength = settings.color_filter_strength;
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::SliderInt("Filter strength", &strength, 0, 100, "%d%%")) settings.color_filter_strength = strength;
    if (ImGui::IsItemDeactivatedAfterEdit())
        save_spongebob_setting("Accessibility", "ColorFilterStrength", std::to_string(settings.color_filter_strength));
    ImGui::EndDisabled();
    int contrast = settings.high_contrast;
    ImGui::SetNextItemWidth(240.0f);
    if (ImGui::SliderInt("High contrast", &contrast, 0, 100, "%d%%")) settings.high_contrast = contrast;
    ImGui::SetItemTooltip("Stronger colors and dark outlines around shapes, so platforms,\n"
                          "enemies and edges stand out from the background.");
    if (ImGui::IsItemDeactivatedAfterEdit())
        save_spongebob_setting("Accessibility", "HighContrast", std::to_string(settings.high_contrast));
}

}  // namespace spongebob
