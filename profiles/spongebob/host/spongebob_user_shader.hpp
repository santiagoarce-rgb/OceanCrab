#pragma once
// Shaders of the player's own (F1 > Settings > Graphics > Custom shader): GLSL
// fragment shaders in <data>/shaders (PSPRECOMP_SHADERS), compiled at run time
// with glslang and drawn by the Vulkan presenter as one more pass after Ocean
// Crab's own effects. The chosen file is watched: saving it recompiles it, and
// a shader that does not compile leaves the last good one on screen.
//
// A shader sees (the preamble declares them; see kReadme in the .cpp):
//   u_frame (sampler2D)    the picture, after the built-in effects
//   u_previous (sampler2D) what this shader drew the frame before (feedback)
//   v_uv (vec2)            0..1, top left = 0,0
//   o_color (vec4)         the output
//   oc.resolution (vec2), oc.time (seconds), oc.frame (int), oc.params (vec4, the four sliders, 0..1)
// Shadertoy code works as is: mainImage(out vec4, in vec2), iChannel0 (the picture),
// iChannel1 (the feedback), iResolution, iTime, iFrame.

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace spongebob {

// The folder (created on first use, with a few examples and a README).
[[nodiscard]] std::filesystem::path user_shader_folder();
// The shader files in it (.frag and .glsl), sorted.
[[nodiscard]] std::vector<std::string> user_shader_files();

// A compiled shader, as the presenter receives it.
struct UserShaderProgram {
    std::uint64_t generation{};  // changes with every successful compile
    std::string name;            // file name
    std::vector<std::uint32_t> spirv;
};

// Called by the presenter once a frame: picks up a new choice or a saved file
// (checked twice a second) and compiles it. Returns the program to draw, or
// null when no shader is chosen or none has compiled yet.
[[nodiscard]] std::shared_ptr<const UserShaderProgram> user_shader_poll();

// The presenter could not use a compiled program (pipeline creation failed).
void user_shader_report(const std::string &error);

// For the menu: the last compile's outcome ("" when fine) and a forced reload.
[[nodiscard]] std::string user_shader_status(bool &failed);
void user_shader_reload();

// A whole GLSL fragment shader (with its own #version) to SPIR-V, for the
// presenter's run-time shaders too (the depth effects).
[[nodiscard]] bool compile_glsl_fragment(const std::string &source, std::vector<std::uint32_t> &spirv, std::string &log);

// The F1 menu part (inside Settings > Graphics).
void user_shader_editor();

}  // namespace spongebob
