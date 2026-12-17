#include "spongebob_photo.hpp"

#include "spongebob_post_process.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_world.hpp"

#include <SDL.h>
#include <imgui.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iostream>
#include <mutex>
#include <vector>

namespace spongebob {
namespace {

namespace fs = std::filesystem;

// PSP buttons (pspctrl.h).
constexpr std::uint32_t kSelect = 0x0001u, kStart = 0x0008u, kUp = 0x0010u, kRight = 0x0020u, kDown = 0x0040u,
                        kLeft = 0x0080u, kLTrigger = 0x0100u, kRTrigger = 0x0200u, kTriangle = 0x1000u,
                        kCross = 0x4000u, kSquare = 0x8000u;

// Host scratch memory (CLAUDE.md): the frame-time trampoline.
constexpr std::uint32_t kFreezeTrampoline = 0x08B6F400u;
constexpr std::uint32_t kApplicationTimer = 0x38Cu;  // CApplication: the frame timer object
constexpr std::uint32_t kTimerElapsedSlot = 2u;      // its vfunc_02: seconds since the last frame (f0)

struct Camera {
    float position[3]{};  // in the game camera's view space
    float yaw{}, pitch{}, roll{};
    float zoom{1.0f};
};

struct Photo {
    std::mutex mutex;
    std::atomic<bool> active{false};
    std::atomic<bool> hide_hud{true};
    std::atomic<bool> freeze{true};
    Camera camera;
    float speed{4.0f};  // units a second
    HostInputState input{};
    std::uint32_t last_buttons{};
    bool use_filters{false};
    PostProcessConfiguration filters{};
    bool filters_ready{false};
    // Photos.
    std::atomic<bool> shot_requested{false};
    bool shooting{false};
    std::string shot_path;
    std::string message;
    // The world freeze.
    std::atomic<bool> world_frozen{false};
    std::uint32_t timer_slot{};
    std::uint32_t timer_original{};
};

Photo &photo() {
    static Photo state;
    return state;
}

void freeze_trampoline(psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
    Photo &p = photo();
    if (p.world_frozen) {
        ctx.fpr[0] = 0.0f;  // no time has passed
        ctx.pc = ctx.gpr[31];
        return;
    }
    ctx.pc = p.timer_original;
}

void reset_camera(Camera &camera) { camera = Camera{}; }

// R = Ry(yaw) Rx(pitch) Rz(roll), the photo camera's axes in the game camera's
// view space; column-major 3x3.
std::array<float, 9> rotation(const Camera &c) {
    const float cy = std::cos(c.yaw), sy = std::sin(c.yaw);
    const float cp = std::cos(c.pitch), sp = std::sin(c.pitch);
    const float cr = std::cos(c.roll), sr = std::sin(c.roll);
    // Rx(pitch) Rz(roll)
    const std::array<float, 9> xz = {cr, cp * sr, sp * sr, -sr, cp * cr, sp * cr, 0.0f, -sp, cp};
    // Ry(yaw) * xz
    std::array<float, 9> r{};
    for (int col = 0; col < 3; ++col) {
        const float x = xz[col * 3 + 0], y = xz[col * 3 + 1], z = xz[col * 3 + 2];
        r[col * 3 + 0] = cy * x + sy * z;
        r[col * 3 + 1] = y;
        r[col * 3 + 2] = -sy * x + cy * z;
    }
    return r;
}

std::string timestamp() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#ifdef _WIN32
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char text[32];
    std::strftime(text, sizeof text, "%Y-%m-%d_%H-%M-%S", &local);
    return text;
}

// --- PNG: stored (uncompressed) deflate blocks, so no zlib is needed ---
std::uint32_t crc32(const std::uint8_t *data, std::size_t size, std::uint32_t crc = 0u) {
    static const std::array<std::uint32_t, 256> table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t n = 0u; n < 256u; ++n) {
            std::uint32_t c = n;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? 0xEDB88320u ^ (c >> 1u) : c >> 1u;
            t[n] = c;
        }
        return t;
    }();
    crc = ~crc;
    for (std::size_t i = 0u; i < size; ++i) crc = table[(crc ^ data[i]) & 0xFFu] ^ (crc >> 8u);
    return ~crc;
}

void put32(std::vector<std::uint8_t> &out, std::uint32_t value) {
    for (int shift = 24; shift >= 0; shift -= 8) out.push_back(static_cast<std::uint8_t>(value >> shift));
}

void chunk(std::vector<std::uint8_t> &out, const char *type, const std::vector<std::uint8_t> &data) {
    put32(out, static_cast<std::uint32_t>(data.size()));
    const std::size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());
    put32(out, crc32(out.data() + start, out.size() - start));
}

}  // namespace

bool write_png(const fs::path &path, const std::uint8_t *pixels, std::uint32_t width, std::uint32_t height,
               std::uint32_t pitch, bool bgra, bool alpha) {
    // Rows of RGB (or RGBA) with a filter byte (0) each.
    std::vector<std::uint8_t> raw;
    raw.reserve(static_cast<std::size_t>(width * (alpha ? 4u : 3u) + 1u) * height);
    for (std::uint32_t y = 0u; y < height; ++y) {
        raw.push_back(0u);
        const std::uint8_t *row = pixels + static_cast<std::size_t>(y) * pitch;
        for (std::uint32_t x = 0u; x < width; ++x) {
            const std::uint8_t *p = row + x * 4u;
            raw.push_back(bgra ? p[2] : p[0]);
            raw.push_back(p[1]);
            raw.push_back(bgra ? p[0] : p[2]);
            if (alpha) raw.push_back(p[3]);
        }
    }
    std::vector<std::uint8_t> zlib = {0x78u, 0x01u};
    for (std::size_t at = 0u; at < raw.size() || at == 0u;) {
        const std::size_t size = std::min<std::size_t>(65535u, raw.size() - at);
        const bool last = at + size >= raw.size();
        zlib.push_back(last ? 1u : 0u);
        zlib.push_back(static_cast<std::uint8_t>(size));
        zlib.push_back(static_cast<std::uint8_t>(size >> 8u));
        zlib.push_back(static_cast<std::uint8_t>(~size));
        zlib.push_back(static_cast<std::uint8_t>(~size >> 8u));
        zlib.insert(zlib.end(), raw.begin() + static_cast<std::ptrdiff_t>(at),
                    raw.begin() + static_cast<std::ptrdiff_t>(at + size));
        at += size;
        if (last) break;
    }
    std::uint32_t a = 1u, b = 0u;
    for (const std::uint8_t byte : raw) {
        a = (a + byte) % 65521u;
        b = (b + a) % 65521u;
    }
    put32(zlib, (b << 16u) | a);

    std::vector<std::uint8_t> file = {0x89u, 'P', 'N', 'G', '\r', '\n', 0x1Au, '\n'};
    std::vector<std::uint8_t> header;
    put32(header, width);
    put32(header, height);
    header.insert(header.end(), {8u, alpha ? std::uint8_t{6u} : std::uint8_t{2u}, 0u, 0u, 0u});  // 8 bits, RGB(A)
    chunk(file, "IHDR", header);
    chunk(file, "IDAT", zlib);
    chunk(file, "IEND", {});
    std::error_code ignored;
    fs::create_directories(path.parent_path(), ignored);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char *>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(out);
}

fs::path photo_folder() {
    const auto has_text = [](const char *text) { return text != nullptr && *text != '\0'; };
    if (const char *path = std::getenv("PSPRECOMP_PHOTOS"); has_text(path)) return fs::path(path);
#ifdef _WIN32
    if (const char *data = std::getenv("LOCALAPPDATA"); has_text(data)) return fs::path(data) / "OceanCrab" / "photos";
#endif
    if (const char *data = std::getenv("XDG_DATA_HOME"); has_text(data)) return fs::path(data) / "oceancrab" / "photos";
    if (const char *home = std::getenv("HOME"); has_text(home))
        return fs::path(home) / ".local" / "share" / "oceancrab" / "photos";
    return fs::path("photos");
}

bool photo_mode_active() noexcept { return photo().active; }

void photo_mode_toggle() {
    Photo &p = photo();
    const std::lock_guard<std::mutex> lock(p.mutex);
    const bool on = !p.active;
    if (on) {
        reset_camera(p.camera);
        if (!p.filters_ready) {
            p.filters = spongebob_render_configuration().post;  // start from the saved look
            p.filters_ready = true;
        }
        p.last_buttons = ~0u;  // a button held when entering does not count as a press
        p.message.clear();
    }
    p.active = on;
    post_process_override(on && p.use_filters ? &p.filters : nullptr);
    std::cerr << "[photo] " << (on ? "on" : "off") << "\n";
}

bool photo_wants_freeze() noexcept { return photo().active && photo().freeze; }

void photo_feed_input(const HostInputState &input) {
    Photo &p = photo();
    const std::lock_guard<std::mutex> lock(p.mutex);
    p.input = input;
}

void photo_tick() {
    Photo &p = photo();
    // Wall-clock time: the camera moves the same with the world frozen or not.
    static auto last = std::chrono::steady_clock::now();
    const auto now = std::chrono::steady_clock::now();
    const float dt = std::clamp(std::chrono::duration<float>(now - last).count(), 0.0f, 0.1f);
    last = now;
    // PSPRECOMP_PHOTO_TEST=<frame>: photo mode on there, the camera 3 units back,
    // 1.5 up and turned, a photo 40 frames later, off after 80 (headless runs).
    static const long test_at = std::getenv("PSPRECOMP_PHOTO_TEST") ? std::atol(std::getenv("PSPRECOMP_PHOTO_TEST")) : -1;
    if (test_at >= 0) {
        const auto frame = static_cast<long>(world_frame());
        if (frame == test_at && !p.active) {
            photo_mode_toggle();
            const std::lock_guard<std::mutex> lock(p.mutex);
            p.camera.position[1] = 1.5f;
            p.camera.position[2] = 3.0f;
            p.camera.yaw = 0.6f;
            p.camera.pitch = -0.2f;
            p.camera.roll = 0.1f;
        }
        if (frame == test_at + 40) p.shot_requested = true;
        if (frame == test_at + 80 && p.active) photo_mode_toggle();
    }
    bool toggle = false;
    {
        const std::lock_guard<std::mutex> lock(p.mutex);
        if (!p.active) return;
        const HostInputState in = p.input;
        const std::uint32_t pressed = in.buttons & ~p.last_buttons;
        p.last_buttons = in.buttons;
        Camera &c = p.camera;
        // Look: right stick or mouse (camera_x/y, -127..127).
        constexpr float kTurn = 1.6f;  // radians a second at full tilt
        c.yaw -= static_cast<float>(in.camera_x) / 127.0f * kTurn * dt / c.zoom;
        c.pitch = std::clamp(c.pitch + static_cast<float>(in.camera_y) / 127.0f * kTurn * dt / c.zoom, -1.55f, 1.55f);
        if (in.buttons & kLeft) c.roll += 0.9f * dt;
        if (in.buttons & kRight) c.roll -= 0.9f * dt;
        if (in.buttons & kUp) c.zoom = std::min(c.zoom * (1.0f + 1.2f * dt), 6.0f);
        if (in.buttons & kDown) c.zoom = std::max(c.zoom / (1.0f + 1.2f * dt), 0.4f);
        // Move: left stick along the photo camera's own axes; R up, L down.
        const float sx = (static_cast<float>(in.analog_x) - 128.0f) / 127.0f;
        const float sy = (static_cast<float>(in.analog_y) - 128.0f) / 127.0f;
        const float forward = std::fabs(sy) > 0.15f ? -sy : 0.0f;
        const float strafe = std::fabs(sx) > 0.15f ? sx : 0.0f;
        const float lift = ((in.buttons & kRTrigger) ? 1.0f : 0.0f) - ((in.buttons & kLTrigger) ? 1.0f : 0.0f);
        const std::array<float, 9> r = rotation(c);
        for (int i = 0; i < 3; ++i)
            c.position[i] += (r[0 + i] * strafe - r[6 + i] * forward + (i == 1 ? lift : 0.0f)) * p.speed * dt;
        if (pressed & kSquare) reset_camera(c);
        if (pressed & kTriangle) p.hide_hud = !p.hide_hud;
        if (pressed & kSelect) p.freeze = !p.freeze;
        if (pressed & kCross) p.shot_requested = true;
        toggle = (pressed & kStart) != 0u;
    }
    if (toggle) photo_mode_toggle();
}

bool photo_hides_hud() noexcept {
    const Photo &p = photo();
    return p.active && (p.hide_hud || p.shooting);
}

void photo_adjust_view(std::array<float, 12> &view) noexcept {
    Photo &p = photo();
    if (!p.active) return;
    Camera c;
    {
        const std::lock_guard<std::mutex> lock(p.mutex);
        c = p.camera;
    }
    const std::array<float, 9> r = rotation(c);
    // M = [R^T | -R^T p]; view = M * view (4x3, column-major).
    std::array<float, 9> rt{};
    for (int row = 0; row < 3; ++row)
        for (int col = 0; col < 3; ++col) rt[col * 3 + row] = r[row * 3 + col];
    float t[3];
    for (int row = 0; row < 3; ++row)
        t[row] = -(rt[0 + row] * c.position[0] + rt[3 + row] * c.position[1] + rt[6 + row] * c.position[2]);
    std::array<float, 12> out{};
    for (int col = 0; col < 4; ++col)
        for (int row = 0; row < 3; ++row) {
            float sum = rt[0 + row] * view[col * 3 + 0] + rt[3 + row] * view[col * 3 + 1] + rt[6 + row] * view[col * 3 + 2];
            if (col == 3) sum += t[row];
            out[col * 3 + row] = sum;
        }
    view = out;
}

void photo_adjust_projection(std::array<float, 16> &projection) noexcept {
    Photo &p = photo();
    if (!p.active || projection[15] != 0.0f) return;  // perspective only
    float zoom;
    {
        const std::lock_guard<std::mutex> lock(p.mutex);
        zoom = p.camera.zoom;
    }
    projection[0] *= zoom;
    projection[5] *= zoom;
}

void photo_install(psprecomp::Runtime &rt) { rt.register_function(kFreezeTrampoline, &freeze_trampoline, "photo_freeze"); }

void photo_set_world_frozen(psprecomp::Runtime &rt, bool frozen, std::uint32_t application) {
    Photo &p = photo();
    p.world_frozen = frozen;
    if (!frozen || application == 0u) return;
    auto &mem = rt.memory();
    const std::uint32_t timer = mem.load32(application + kApplicationTimer);
    if (timer == 0u || mem.raw_pointer(timer, 4u) == nullptr) return;
    const std::uint32_t slot = mem.load32(timer) + kTimerElapsedSlot * 4u;
    if (mem.raw_pointer(slot, 4u) == nullptr) return;
    if (const std::uint32_t current = mem.load32(slot); current != kFreezeTrampoline) {
        p.timer_slot = slot;
        p.timer_original = current;
        mem.store32(slot, kFreezeTrampoline);
        std::cerr << "[photo] frame timer hooked (slot " << std::hex << slot << std::dec << ")\n";
    }
}

namespace {
std::atomic<std::uint32_t> g_photos_saved{0u};  // this run (achievements)
}  // namespace

std::string photo_begin_shot() {
    Photo &p = photo();
    if (!p.shot_requested.exchange(false)) return {};
    const fs::path path = photo_folder() / ("OceanCrab_" + timestamp() + ".png");
    std::error_code ignored;
    fs::create_directories(path.parent_path(), ignored);
    const std::lock_guard<std::mutex> lock(p.mutex);
    p.shooting = true;
    p.shot_path = path.string();
    return p.shot_path;
}

void photo_end_shot(bool saved) {
    Photo &p = photo();
    const std::lock_guard<std::mutex> lock(p.mutex);
    if (!p.shooting) return;
    p.shooting = false;
    p.message = saved ? "Saved " + fs::path(p.shot_path).filename().string() : "Could not save the photo.";
    if (saved) g_photos_saved.fetch_add(1u);
}

std::uint32_t photo_saved_count() noexcept { return g_photos_saved.load(); }

void photo_overlay() {
    Photo &p = photo();
    if (!p.active) return;
    const std::lock_guard<std::mutex> lock(p.mutex);
    if (p.shooting) return;  // not in the picture
    const ImGuiViewport *view = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos({view->Pos.x + 12.0f, view->Pos.y + view->Size.y - 12.0f}, ImGuiCond_Always, {0.0f, 1.0f});
    ImGui::SetNextWindowBgAlpha(0.72f);
    ImGui::Begin("Photo mode", nullptr,
                 ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoMove);
    ImGui::TextDisabled("Left stick / WASD move, right stick / mouse look");
    ImGui::TextDisabled("R / L up and down, D-pad: zoom and tilt");
    ImGui::TextDisabled("Cross: photo   Triangle: HUD   Square: reset   Select: freeze   Start / F2: exit");
    bool hide = p.hide_hud;
    if (ImGui::Checkbox("Hide HUD", &hide)) p.hide_hud = hide;
    ImGui::SameLine();
    bool freeze = p.freeze;
    if (ImGui::Checkbox("Freeze the world", &freeze)) p.freeze = freeze;
    ImGui::SetItemTooltip("Online, it freezes the game for both players.");
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Speed", &p.speed, 0.5f, 30.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(160.0f);
    ImGui::SliderFloat("Zoom", &p.camera.zoom, 0.4f, 6.0f, "%.2fx", ImGuiSliderFlags_Logarithmic);
    if (ImGui::Checkbox("Photo filters", &p.use_filters))
        post_process_override(p.use_filters ? &p.filters : nullptr);
    ImGui::SetItemTooltip("A look of their own for photos; Settings > Graphics keeps yours.");
    if (p.use_filters && ImGui::TreeNode("Filters")) {
        post_process_editor(p.filters, false);
        ImGui::TreePop();
    }
    if (ImGui::Button("Take photo")) p.shot_requested = true;
    ImGui::SameLine();
    if (ImGui::Button("Reset camera")) reset_camera(p.camera);
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) {
        std::error_code ignored;
        fs::create_directories(photo_folder(), ignored);
        SDL_OpenURL(("file://" + photo_folder().generic_string()).c_str());
    }
    if (!p.message.empty()) ImGui::TextUnformatted(p.message.c_str());
    ImGui::End();
}

}  // namespace spongebob
