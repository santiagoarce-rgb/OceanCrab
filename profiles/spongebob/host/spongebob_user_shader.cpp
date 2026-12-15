#include "spongebob_user_shader.hpp"

#include "ge_gpu_backend.hpp"
#include "spongebob_render_config.hpp"

#include <SDL.h>
#include <imgui.h>

#include <glslang/Public/ResourceLimits.h>
#include <glslang/Public/ShaderLang.h>
#if __has_include(<glslang/SPIRV/GlslangToSpv.h>)
#include <glslang/SPIRV/GlslangToSpv.h>
#else
#include <SPIRV/GlslangToSpv.h>
#endif

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <mutex>
#include <regex>
#include <sstream>

namespace spongebob {
namespace fs = std::filesystem;
namespace {

// Declared before every shader. "#line 1" makes errors point at the player's own lines.
constexpr const char *kPreamble = R"(#version 450
layout(set = 0, binding = 0) uniform sampler2D u_frame;
layout(set = 0, binding = 1) uniform sampler2D u_previous;
layout(location = 0) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(push_constant) uniform OceanCrab { vec2 resolution; float time; int frame; vec4 params; } oc;
#define iChannel0 u_frame
#define iChannel1 u_previous
#define iResolution vec3(oc.resolution, 1.0)
#define iTime oc.time
#define iFrame oc.frame
#line 1
)";

// Shadertoy's entry point, when the file has mainImage and no main.
constexpr const char *kShadertoyMain = R"(
void main() {
    mainImage(o_color, v_uv * oc.resolution);
    o_color.a = 1.0;
}
)";

constexpr const char *kReadme = R"(Ocean Crab: your own shaders
============================

Put GLSL fragment shaders (.frag or .glsl) in this folder and choose one in
F1 > Settings > Graphics > Custom shader. It runs after Ocean Crab's own effects,
on the game's picture at the internal resolution. Save the file and the game
recompiles it at once; if it does not compile, the error shows in the menu and
the last good version stays on screen.

What a shader can use (already declared; do not write #version):

  u_frame        sampler2D  the picture
  u_previous     sampler2D  what this shader drew the frame before (trails, echoes)
  v_uv           vec2       where this pixel is, 0..1 (top left is 0,0)
  o_color        vec4       write the pixel's color here
  oc.resolution  vec2       size of the picture in pixels
  oc.time        float      seconds
  oc.frame       int        frames drawn
  oc.params      vec4       the four Param sliders in the menu, 0..1

The smallest shader:

  void main() {
      o_color = texture(u_frame, v_uv).bgra;   // swap red and blue
  }

Shadertoy code works as is: write mainImage(out vec4 fragColor, in vec2 fragCoord)
and use iChannel0 (the picture), iChannel1 (the previous frame), iResolution,
iTime and iFrame. fragCoord counts from the top left here, so
texture(iChannel0, fragCoord / iResolution.xy) is the picture the right way up
(gradients made from fragCoord.y come out upside down).

The examples (crt.frag, comic.frag, possessed.frag, underwater.frag) are yours
to change. Delete one and it stays deleted; delete the whole folder and they come back.
)";

struct Example {
    const char *name;
    const char *code;
};

constexpr Example kExamples[] = {
    {"crt.frag", R"(// An old CRT television: curved glass, scanlines, a shadow mask and a soft glow.
// Param 1: curvature. Param 2: scanlines. Param 3: shadow mask. Param 4: glow.

vec2 curve(vec2 uv, float amount) {
    uv = uv * 2.0 - 1.0;
    vec2 offset = abs(uv.yx) / mix(14.0, 3.0, amount);
    uv += uv * offset * offset;
    return uv * 0.5 + 0.5;
}

void main() {
    vec2 uv = curve(v_uv, oc.params.x);
    if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {
        o_color = vec4(0.0, 0.0, 0.0, 1.0);
        return;
    }
    vec3 color = texture(u_frame, uv).rgb;

    // Glow: a wide blur added on top.
    vec2 step = 3.0 / oc.resolution * (oc.resolution.y / 272.0);
    vec3 glow = vec3(0.0);
    for (int x = -2; x <= 2; ++x)
        for (int y = -2; y <= 2; ++y)
            glow += texture(u_frame, uv + vec2(x, y) * step).rgb;
    color += glow / 25.0 * oc.params.w * 0.6;

    // Scanlines: the PSP's 272 lines.
    float line = 0.5 + 0.5 * sin(uv.y * 272.0 * 6.2831853);
    color *= mix(1.0, 0.55 + 0.45 * line, oc.params.y);

    // Shadow mask: red, green and blue stripes.
    vec3 mask = vec3(0.7);
    mask[int(gl_FragCoord.x) % 3] = 1.35;
    color *= mix(vec3(1.0), mask, oc.params.z);

    // Darker toward the rim of the glass.
    vec2 d = uv - 0.5;
    color *= 1.0 - smoothstep(0.18, 0.5, dot(d, d)) * 0.6;
    o_color = vec4(color, 1.0);
}
)"},
    {"comic.frag", R"(// A comic book: ink outlines around everything and flat, posterized colors.
// Param 1: line thickness. Param 2: color steps. Param 3: how many lines.

float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main() {
    vec2 px = mix(0.6, 2.0, oc.params.x) * (oc.resolution.y / 272.0) / oc.resolution;
    float tl = luma(texture(u_frame, v_uv + px * vec2(-1.0, -1.0)).rgb);
    float t  = luma(texture(u_frame, v_uv + px * vec2( 0.0, -1.0)).rgb);
    float tr = luma(texture(u_frame, v_uv + px * vec2( 1.0, -1.0)).rgb);
    float l  = luma(texture(u_frame, v_uv + px * vec2(-1.0,  0.0)).rgb);
    float r  = luma(texture(u_frame, v_uv + px * vec2( 1.0,  0.0)).rgb);
    float bl = luma(texture(u_frame, v_uv + px * vec2(-1.0,  1.0)).rgb);
    float b  = luma(texture(u_frame, v_uv + px * vec2( 0.0,  1.0)).rgb);
    float br = luma(texture(u_frame, v_uv + px * vec2( 1.0,  1.0)).rgb);
    float gx = (tr + 2.0 * r + br) - (tl + 2.0 * l + bl);
    float gy = (bl + 2.0 * b + br) - (tl + 2.0 * t + tr);
    float edge = length(vec2(gx, gy));

    vec3 color = texture(u_frame, v_uv).rgb;
    float steps = mix(3.0, 10.0, oc.params.y);
    color = floor(color * steps + 0.5) / steps;
    float threshold = mix(1.1, 0.25, oc.params.z);
    float ink = smoothstep(threshold, threshold + 0.15, edge);
    o_color = vec4(color * (1.0 - ink), 1.0);
}
)"},
    {"possessed.frag", R"(// Something is wrong. Red ghosts trail everything, the picture tears and flickers.
// Param 1: tearing. Param 2: how long the ghosts stay. Param 3: color left.

float hash(float n) { return fract(sin(n) * 43758.5453); }
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }

void main() {
    vec2 uv = v_uv;
    float t = oc.time;
    // Some rows jump sideways for a moment.
    float row = floor(uv.y * 48.0);
    float tear = step(0.992 - 0.05 * oc.params.x, hash(row + floor(t * 11.0)));
    uv.x += tear * (hash(row * 7.0 + t) - 0.5) * 0.1;

    vec3 color = texture(u_frame, uv).rgb;
    vec3 grim = mix(vec3(luma(color)) * vec3(1.0, 0.86, 0.84), color, oc.params.z * 0.6);

    // Last frame, drifting up and turning red: it fades a little each frame.
    vec3 ghost = texture(u_previous, v_uv + vec2(0.0, 0.0025)).rgb;
    grim = max(grim, ghost * vec3(0.93, 0.32, 0.30) * mix(0.55, 0.96, oc.params.y));

    vec2 d = v_uv - 0.5;
    grim *= 1.0 - smoothstep(0.15, 0.75, dot(d, d) * 2.2) * 0.92;
    grim *= 0.88 + 0.12 * hash(floor(t * 24.0));
    o_color = vec4(grim, 1.0);
}
)"},
    {"underwater.frag", R"(// Written the Shadertoy way (mainImage, iChannel0, iTime): code from shadertoy.com
// works the same. The picture sways and caustic light plays over Bikini Bottom.

void mainImage(out vec4 fragColor, in vec2 fragCoord) {
    vec2 uv = fragCoord / iResolution.xy;
    uv.x += sin(uv.y * 18.0 + iTime * 1.4) * 0.0025;
    uv.y += cos(uv.x * 14.0 + iTime * 1.1) * 0.0025;
    vec3 color = texture(iChannel0, uv).rgb;

    vec2 p = uv * vec2(9.0, 5.0);
    float light = 0.0;
    for (int i = 0; i < 4; ++i) {
        p += vec2(sin(p.y + iTime * 0.7), cos(p.x + iTime * 0.55));
        light += 0.5 + 0.5 * sin(p.x + p.y);
    }
    light = pow(light / 4.0, 5.0);
    color += light * 0.3 * vec3(0.65, 0.95, 1.0);
    fragColor = vec4(color, 1.0);
}
)"},
};

struct State {
    std::mutex mutex;
    bool started{};
    std::string chosen;  // file name, "" = none
    std::string name;    // what was compiled last
    fs::file_time_type stamp{};
    std::uintmax_t size{};
    bool force{};
    std::chrono::steady_clock::time_point checked{};
    std::shared_ptr<const UserShaderProgram> program;
    std::uint64_t generation{};
    std::string status;
    bool failed{};
    std::vector<std::string> files;  // for the menu
};

State &state() {
    static State s;
    return s;
}

bool compile(const std::string &file_text, std::vector<std::uint32_t> &spirv, std::string &log) {
    std::string code = file_text;
    // The preamble already says #version: keep the line, as a comment, so line numbers hold.
    if (code.rfind("#version", 0u) == 0u) code.insert(0u, "// ");
    static const std::regex has_main(R"(void\s+main\s*\()");
    if (code.find("mainImage") != std::string::npos && !std::regex_search(code, has_main)) code += kShadertoyMain;
    return compile_glsl_fragment(std::string(kPreamble) + code, spirv, log);
}

}  // namespace

bool compile_glsl_fragment(const std::string &source, std::vector<std::uint32_t> &spirv, std::string &log) {
    static std::mutex mutex;  // glslang's process state is shared
    std::lock_guard lock(mutex);
    static const bool initialized = glslang::InitializeProcess();
    (void)initialized;
    glslang::TShader shader(EShLangFragment);
    const char *text = source.c_str();
    shader.setStrings(&text, 1);
    shader.setEnvInput(glslang::EShSourceGlsl, EShLangFragment, glslang::EShClientVulkan, 100);
    shader.setEnvClient(glslang::EShClientVulkan, glslang::EShTargetVulkan_1_0);
    shader.setEnvTarget(glslang::EShTargetSpv, glslang::EShTargetSpv_1_0);
    const auto messages = static_cast<EShMessages>(EShMsgSpvRules | EShMsgVulkanRules);
    if (!shader.parse(GetDefaultResources(), 450, false, messages)) {
        log = shader.getInfoLog();
        return false;
    }
    glslang::TProgram program;
    program.addShader(&shader);
    if (!program.link(messages)) {
        log = program.getInfoLog();
        return false;
    }
    spirv.clear();
    glslang::GlslangToSpv(*program.getIntermediate(EShLangFragment), spirv);
    return !spirv.empty();
}

namespace {

// glslang's "ERROR: 0:12: ..." as "line 12: ...", without its closing summary.
std::string tidy_log(const std::string &log) {
    std::istringstream in(log);
    std::string line, out;
    int kept = 0;
    while (std::getline(in, line) && kept < 12) {
        if (line.empty() || line.find("compilation errors") != std::string::npos) continue;
        for (const char *prefix : {"ERROR: 0:", "WARNING: 0:"})
            if (line.rfind(prefix, 0u) == 0u) line = "line " + line.substr(std::char_traits<char>::length(prefix));
        out += line + "\n";
        ++kept;
    }
    return out.empty() ? log : out;
}

void write_examples(const fs::path &folder) {
    std::error_code error;
    fs::create_directories(folder, error);
    if (error) return;
    std::ofstream(folder / "README.txt", std::ios::binary) << kReadme;
    for (const Example &example : kExamples) std::ofstream(folder / example.name, std::ios::binary) << example.code;
}

}  // namespace

fs::path user_shader_folder() {
    const auto has_text = [](const char *text) { return text != nullptr && *text != '\0'; };
    fs::path folder;
    if (const char *path = std::getenv("PSPRECOMP_SHADERS"); has_text(path)) folder = path;
#ifdef _WIN32
    else if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) folder = fs::path(data) / "OceanCrab" / "shaders";
#endif
    else if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) folder = fs::path(data) / "oceancrab" / "shaders";
    else if (const char *home = std::getenv("HOME"); has_text(home)) folder = fs::path(home) / ".local" / "share" / "oceancrab" / "shaders";
    else folder = "shaders";
    static bool checked = false;
    if (!checked) {
        checked = true;
        std::error_code error;
        if (!fs::exists(folder, error)) write_examples(folder);
    }
    return folder;
}

std::vector<std::string> user_shader_files() {
    std::vector<std::string> files;
    std::error_code error;
    for (fs::directory_iterator it(user_shader_folder(), error), end; !error && it != end; it.increment(error)) {
        const std::string extension = it->path().extension().string();
        if (it->is_regular_file(error) && (extension == ".frag" || extension == ".glsl"))
            files.push_back(it->path().filename().string());
    }
    std::sort(files.begin(), files.end());
    return files;
}

std::shared_ptr<const UserShaderProgram> user_shader_poll() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    if (!s.started) {
        s.started = true;
        s.chosen = spongebob_render_configuration().post.shader;
    }
    if (s.chosen.empty()) {
        s.program.reset();
        s.name.clear();
        s.status.clear();
        s.failed = false;
        return nullptr;
    }
    const auto now = std::chrono::steady_clock::now();
    const bool switched = s.chosen != s.name;
    if (!switched && !s.force && now - s.checked < std::chrono::milliseconds(500)) return s.program;
    s.checked = now;
    const fs::path path = user_shader_folder() / s.chosen;
    std::error_code error;
    const auto stamp = fs::last_write_time(path, error);
    const auto size = error ? 0u : fs::file_size(path, error);
    if (error) {
        if (switched) s.program.reset();
        s.name = s.chosen;
        s.status = "Cannot read " + path.string();
        s.failed = true;
        return s.program;
    }
    if (!switched && !s.force && stamp == s.stamp && size == s.size) return s.program;
    s.force = false;
    s.name = s.chosen;
    s.stamp = stamp;
    s.size = size;
    std::ifstream in(path, std::ios::binary);
    std::stringstream text;
    text << in.rdbuf();
    auto program = std::make_shared<UserShaderProgram>();
    std::string log;
    const auto started = std::chrono::steady_clock::now();
    if (!compile(text.str(), program->spirv, log)) {
        if (switched) s.program.reset();  // a new choice that fails shows nothing, not the old one
        s.status = tidy_log(log);
        s.failed = true;
        std::cerr << "[shader] " << s.name << " does not compile:\n" << s.status;
        return s.program;
    }
    program->generation = ++s.generation;
    program->name = s.name;
    s.program = std::move(program);
    s.status.clear();
    s.failed = false;
    std::cerr << "[shader] " << s.name << " compiled ("
              << std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count()
              << " ms)\n";
    return s.program;
}

void user_shader_report(const std::string &error) {
    State &s = state();
    std::lock_guard lock(s.mutex);
    s.status = error;
    s.failed = true;
    s.program.reset();
    std::cerr << "[shader] " << error << "\n";
}

std::string user_shader_status(bool &failed) {
    State &s = state();
    std::lock_guard lock(s.mutex);
    failed = s.failed;
    return s.status;
}

void user_shader_reload() {
    State &s = state();
    std::lock_guard lock(s.mutex);
    s.force = true;
}

void user_shader_editor() {
    State &s = state();
    PostProcessConfiguration &post = spongebob_render_configuration_mutable().post;
    std::string chosen;
    {
        std::lock_guard lock(s.mutex);
        if (!s.started) {
            s.started = true;
            s.chosen = post.shader;
        }
        chosen = s.chosen;
    }
    const auto choose = [&](const std::string &name) {
        {
            std::lock_guard lock(s.mutex);
            s.chosen = name;
        }
        post.shader = name;
        save_spongebob_setting("PostProcess", "Shader", name);
    };

    ImGui::SetNextItemWidth(200.0f);
    if (ImGui::BeginCombo("Custom shader", chosen.empty() ? "None" : chosen.c_str())) {
        if (ImGui::IsWindowAppearing()) s.files = user_shader_files();
        if (ImGui::Selectable("None", chosen.empty())) choose("");
        for (const std::string &file : s.files)
            if (ImGui::Selectable(file.c_str(), file == chosen)) choose(file);
        ImGui::EndCombo();
    }
    ImGui::SetItemTooltip("GLSL shaders of your own, in the folder that \"Open folder\" shows.\n"
                          "Saving the file reloads it while you play. README.txt there explains how.");
    ImGui::SameLine();
    if (ImGui::SmallButton("Open folder"))
        SDL_OpenURL(("file://" + user_shader_folder().generic_string()).c_str());
    ImGui::SameLine();
    if (ImGui::SmallButton("Reload")) user_shader_reload();
    if (!ge_gpu_backend_presents_directly()) return;

    bool failed = false;
    const std::string status = user_shader_status(failed);
    if (failed) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
        ImGui::TextWrapped("%s", status.c_str());
        ImGui::PopStyleColor();
    } else if (!chosen.empty()) {
        ImGui::TextDisabled("Running. Save the file to see your changes.");
    }
    if (chosen.empty()) return;
    for (int i = 0; i < 4; ++i) {
        int value = post.shader_params[static_cast<std::size_t>(i)];
        const std::string label = "Param " + std::to_string(i + 1);
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::SliderInt(label.c_str(), &value, 0, 100, "%d%%"))
            post.shader_params[static_cast<std::size_t>(i)] = value;
        ImGui::SetItemTooltip("oc.params.%c in the shader (0..1).", "xyzw"[i]);
        if (ImGui::IsItemDeactivatedAfterEdit())
            save_spongebob_setting("PostProcess", "ShaderParam" + std::to_string(i + 1), std::to_string(value));
    }
}

}  // namespace spongebob
