#pragma once
// Post-processing settings ([PostProcess], F1 > Settings > Graphics): motion
// blur, bloom, color grading, vignette, FXAA, sharpening, film grain,
// scanlines, chromatic aberration, tint, warp and a heartbeat vignette. The Vulkan presenter applies them
// (ge_gpu_backend_vulkan.cpp, host/vulkan/post.frag); with PSPRECOMP_PRESENT=sdl
// nothing changes. Photo mode (spongebob_photo.hpp) uses them as its filters.

#include "spongebob_render_config.hpp"

#include <string>

namespace spongebob {

// One [PostProcess] key (lowercase) of the .ini. False if unknown or out of range.
bool apply_post_process_key(PostProcessConfiguration &post, const std::string &key, const std::string &value);

// Whether any effect changes the picture.
[[nodiscard]] bool post_process_active(const PostProcessConfiguration &post) noexcept;

// The settings the presenter uses this frame: the saved ones, or photo mode's.
[[nodiscard]] const PostProcessConfiguration &post_process_effective() noexcept;
// Photo mode: use these instead of the saved settings until cleared.
void post_process_override(const PostProcessConfiguration *post) noexcept;

// Named looks: Off, Vivid, Cinematic, Dreamy, Retro TV, Noir, and the scary ones
// (Nightmare, Haunted VHS, Ashen Fog, Blood Moon, Drowned, Night Vision).
struct PostProcessPreset {
    const char *name;
    PostProcessConfiguration settings;
    bool scary{false};
};
[[nodiscard]] const PostProcessPreset *post_process_presets(std::size_t &count) noexcept;

// The editor (sliders and presets). `save`: write each change to the .ini.
// True if anything changed.
bool post_process_editor(PostProcessConfiguration &post, bool save);

// Every key to the .ini (after a preset).
void post_process_save(const PostProcessConfiguration &post);

}  // namespace spongebob
