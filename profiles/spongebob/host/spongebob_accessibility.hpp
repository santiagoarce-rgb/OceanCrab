#pragma once
// Accessibility ([Accessibility], F1 > Settings > Accessibility): filters for
// color blindness (daltonization: the colors a viewer cannot tell apart are
// pushed toward ones they can) and a high-contrast mode (stronger colors and
// dark outlines). The Vulkan presenter draws them in the post-processing pass
// (host/vulkan/post.frag), even with the other effects off.

#include "spongebob_render_config.hpp"

#include <string>

namespace spongebob {

// One [Accessibility] key (lowercase). False if unknown or out of range.
bool apply_accessibility_key(AccessibilityConfiguration &settings, const std::string &key, const std::string &value);

// Whether a filter changes the picture.
[[nodiscard]] bool accessibility_filters_active(const AccessibilityConfiguration &settings) noexcept;

// F1 > Settings > Accessibility.
void accessibility_menu();

}  // namespace spongebob
