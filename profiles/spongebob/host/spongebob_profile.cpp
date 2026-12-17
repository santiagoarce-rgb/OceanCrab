#include "spongebob_profile.hpp"
#include "spongebob_sas.hpp"
#include "spongebob_camera_stick.hpp"
#include "spongebob_audio_output.hpp"
#include "display_window.hpp"
#include "ge_gpu_backend.hpp"
#include "ge_renderer.hpp"
#include "ge_diag.hpp"
#include "spongebob_frame_limit.hpp"
#include "spongebob_symbols.hpp"
#include "spongebob_render_config.hpp"
#include "game/spongebob_player.hpp"
#include "game/spongebob_enemy.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_difficulty.hpp"
#include "spongebob_speedrun.hpp"
#include "spongebob_achievements.hpp"
#include "spongebob_gamepad.hpp"
#include "spongebob_game_control.hpp"
#include "spongebob_world.hpp"
#include "spongebob_stats.hpp"
#include "spongebob_coop.hpp"
#include "spongebob_discord.hpp"
#include "spongebob_guest_call.hpp"
#include "spongebob_input_script.hpp"
#include "spongebob_shared_world.hpp"
#include "spongebob_appearance.hpp"
#include "spongebob_fly.hpp"
#include "spongebob_savedata.hpp"
#include "spongebob_adhoc.hpp"
#include "spongebob_puppet.hpp"
#include "spongebob_cut_levels.hpp"
#include "spongebob_level.hpp"
#include "spongebob_photo.hpp"
#include "game/spongebob_enemy.hpp"

#include "psprecomp/common.hpp"
#include "psprecomp/guest_memory.hpp"
#include "psprecomp/runtime.hpp"

#include <algorithm>
#include <bit>
#include <thread>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <string>
#include <system_error>
#include <unordered_map>
#include <utility>
#include <vector>

namespace spongebob {
namespace {

// GE display-list execution state (mirrors the VCS GeListRecord/GeListTable).
enum class GeListState : std::uint32_t {
    None = 0u, Queued = 1u, Running = 2u, Completed = 3u, Stalled = 4u, Error = 5u,
};

struct GeState {
    std::array<std::uint32_t, 256> commands{};
    GeTransformState transform{};
    std::uint32_t offset_address{};
    std::uint32_t vertex_address{};
    std::uint32_t index_address{};
    bool bounding_box_result{true};
};

struct GeListRecord {
    std::uint32_t guest_id{};
    std::uint32_t list_address{};
    std::uint32_t stall_address{};
    std::uint32_t pc{};
    std::int32_t callback_id{-1};
    GeListState state{GeListState::None};
    bool has_saved_context{};
    std::array<std::uint32_t, 256> saved_commands{};
    GeTransformState saved_transform{};
};

struct GeListTable {
    std::uint32_t next_raw_id{1u};
    std::unordered_map<std::uint32_t, GeListRecord> lists;
    std::vector<std::uint32_t> queue;
};

// Host-backed file handles for the minimal IoFileMgr (Fase C). Each fd maps to a
// std::fstream open against the extracted game assets.
struct FileTable {
    std::int32_t next_fd{3};
    std::unordered_map<std::int32_t, std::fstream> files;
};

GeState ge_state{};
GeListTable ge_list_table{};
FileTable file_table{};

// fd -> native path, so the read tracer can flag .bik streaming chunks.
std::unordered_map<std::int32_t, std::string> file_table_paths;

// Minimal sceAudio state: one hardware channel per slot (VCS AudioChannelState).
struct AudioChannelState {
    bool reserved{};
    std::uint32_t sample_count{};
    std::uint32_t format{};      // 0 = stereo, 0x10 = mono
    std::uint32_t frequency{44100u};
    std::uint32_t left_volume{};
    std::uint32_t right_volume{};
    std::uint64_t busy_until_us{};
    std::uint64_t queued_frames{};
};
std::array<AudioChannelState, 8> audio_channels{};
// sceAudioOutput2 ("SRC") channel, always stereo s16. Mixed as host channel 8.
AudioChannelState audio_output2_channel{};
// PSPRECOMP_AUDIO_DIAG: blocks/peak submitted per Output2 reservation.
std::uint64_t output2_blocks{};
std::int32_t output2_peak{};
constexpr std::uint32_t kOutput2MixerChannel = kAudioVideoChannel;

constexpr std::uint32_t kEdramBase = 0x04000000u;  // PSP VRAM base.
constexpr std::uint32_t kEdramSize = 0x00200000u;  // 2 MB.

// GE display-list command opcodes (the high byte of each 32-bit list word).
constexpr std::uint32_t kGeCommandNop = 0x00u;
constexpr std::uint32_t kGeCommandVertexAddress = 0x01u;
constexpr std::uint32_t kGeCommandIndexAddress = 0x02u;
constexpr std::uint32_t kGeCommandPrimitive = 0x04u;
constexpr std::uint32_t kGeCommandBoundingBox = 0x07u;
constexpr std::uint32_t kGeCommandJump = 0x08u;
constexpr std::uint32_t kGeCommandBoundingBoxJump = 0x09u;
constexpr std::uint32_t kGeCommandCall = 0x0Au;
constexpr std::uint32_t kGeCommandReturn = 0x0Bu;
constexpr std::uint32_t kGeCommandEnd = 0x0Cu;
constexpr std::uint32_t kGeCommandSignal = 0x0Eu;
constexpr std::uint32_t kGeCommandFinish = 0x0Fu;
constexpr std::uint32_t kGeCommandBase = 0x10u;
constexpr std::uint32_t kGeCommandOffsetAddress = 0x13u;
constexpr std::uint32_t kGeCommandOrigin = 0x14u;

// PSP relative address: (base << 20) | data24, added to the current offset.
std::uint32_t ge_relative_address(std::uint32_t data) {
    const std::uint32_t base_extended = ((ge_state.commands[kGeCommandBase] & 0x000F0000u) << 8u) |
                                        (data & 0x00FFFFFFu);
    return (ge_state.offset_address + base_extended) & 0x0FFFFFFFu;
}

// Instrumentation counters (diagnostics): how often the guest drives the GE and
// display, and whether it is actually presenting frames or spinning in place.
std::uint64_t ge_enqueue_count{};
std::uint64_t ge_list_sync_count{};
std::uint64_t ge_draw_sync_count{};
std::uint64_t frame_present_count{};
// PSPRECOMP_FRAME_PROFILE=1: where each frame's wall time goes. Every 120
// presented frames prints the average ms per frame for GE list translation,
// Vulkan finish + readback, window present (SDL scaling + menu), frame-pacing
// sleep, and the rest ("game": translated code, HLE, audio).
struct FrameProfile {
    bool enabled = std::getenv("PSPRECOMP_FRAME_PROFILE") != nullptr;
    std::uint64_t ge_ns{}, finish_ns{}, present_ns{}, sleep_ns{}, frames{};
    std::uint64_t ge_commands{}, ge_runs{}, ge_prim_ns{};
    std::chrono::steady_clock::time_point window_start{std::chrono::steady_clock::now()};
    // Stability: the average hides stutter, so keep the worst frame and how
    // many missed the 60 Hz slot. last_tick outlives the window reset.
    double worst_ms{};
    std::uint64_t late{};
};
FrameProfile frame_profile;
std::chrono::steady_clock::time_point frame_profile_last_tick{};
// F1 > Developer > Stats overlay: collect even without PSPRECOMP_FRAME_PROFILE.
bool frame_stats_live = false;
FrameStats last_frame_stats{};
bool frame_profile_active() { return frame_profile.enabled || frame_stats_live; }
struct ProfileScope {
    std::uint64_t *sink;
    std::chrono::steady_clock::time_point start;
    // No clock read while nothing collects: on a machine whose clock source is
    // HPET (the kernel distrusts the TSC) one read costs over a microsecond.
    explicit ProfileScope(std::uint64_t &target)
        : sink(frame_profile_active() ? &target : nullptr),
          start(sink != nullptr ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{}) {}
    ~ProfileScope() {
        if (sink != nullptr)
            *sink += static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                std::chrono::steady_clock::now() - start).count());
    }
};
void frame_profile_tick() {
    if (!frame_profile_active()) return;
    const auto tick = std::chrono::steady_clock::now();
    if (frame_profile_last_tick.time_since_epoch().count() != 0) {
        const double ms = std::chrono::duration<double, std::milli>(tick - frame_profile_last_tick).count();
        frame_profile.worst_ms = std::max(frame_profile.worst_ms, ms);
        if (ms > 20.0) ++frame_profile.late;
    }
    frame_profile_last_tick = tick;
    // Printing averages 120 frames; the overlay alone refreshes every 30.
    if (++frame_profile.frames < (frame_profile.enabled ? 120u : 30u)) return;
    const auto now = std::chrono::steady_clock::now();
    const double wall = std::chrono::duration<double, std::milli>(now - frame_profile.window_start).count();
    const double n = static_cast<double>(frame_profile.frames);
    const auto ms = [&](std::uint64_t ns) { return static_cast<double>(ns) / 1e6 / n; };
    const double frame = wall / n;
    const double game = frame - ms(frame_profile.ge_ns) - ms(frame_profile.finish_ns) -
                        ms(frame_profile.present_ns) - ms(frame_profile.sleep_ns);
    last_frame_stats.valid = true;
    last_frame_stats.frame_ms = frame;
    last_frame_stats.game_ms = game;
    last_frame_stats.ge_ms = ms(frame_profile.ge_ns);
    last_frame_stats.vulkan_ms = ms(frame_profile.finish_ns);
    last_frame_stats.present_ms = ms(frame_profile.present_ns);
    last_frame_stats.sleep_ms = ms(frame_profile.sleep_ns);
    last_frame_stats.gpu_ms = ge_gpu_backend_active() ? ge_gpu_backend_take_gpu_ms() : 0.0;
    last_frame_stats.ge_commands = static_cast<double>(frame_profile.ge_commands) / n;
    if (!frame_profile.enabled) {
        frame_profile = FrameProfile{};
        frame_profile.window_start = now;
        return;
    }
    char line[400];
    std::snprintf(line, sizeof line,
                  "[frame-profile] %.2f ms/frame (%.0f fps): game %.2f | ge-lists %.2f | vulkan+readback %.2f | "
                  "present %.2f | pacing-sleep %.2f | gpu %.2f || ge: %.0f cmds %.1f runs, prims %.2f ms /frame || worst %.1f ms, late %llu",
                  frame, 1000.0 / frame, game, ms(frame_profile.ge_ns), ms(frame_profile.finish_ns),
                  ms(frame_profile.present_ns), ms(frame_profile.sleep_ns), last_frame_stats.gpu_ms,
                  static_cast<double>(frame_profile.ge_commands) / n, static_cast<double>(frame_profile.ge_runs) / n,
                  ms(frame_profile.ge_prim_ns), frame_profile.worst_ms,
                  static_cast<unsigned long long>(frame_profile.late));
    std::cerr << line << "\n";
    static const bool ge_phase_diag = std::getenv("PSPRECOMP_GE_PHASE_DIAG") != nullptr;
    if (ge_phase_diag) {  // PSPRECOMP_GE_PHASE_DIAG: split of the ge-lists time
        const GePhaseTotals t = ge_phase_totals();
        std::snprintf(line, sizeof line,
                      "[frame-profile]   ge: draw-setup %.2f | texture-upload %.2f | vertex-decode %.2f | "
                      "gpu-stage %.2f | tri-prep %.2f | gpu-accumulate %.2f | %.0f prims %.0f verts /frame",
                      ms(t.draw_setup_ns), ms(t.texture_upload_ns), ms(t.vertex_decode_ns), ms(t.gpu_stage_ns),
                      ms(t.triangle_prep_ns), ms(t.gpu_accumulate_ns), static_cast<double>(t.primitives) / n,
                      static_cast<double>(t.vertices) / n);
        std::cerr << line << "\n";
        reset_ge_phase_totals();
    }
    frame_profile = FrameProfile{};
    frame_profile.window_start = now;
}

// PSPRECOMP_VERBOSE=1: per-frame / per-thread-switch trace lines. Off by default:
// ~100 lines per frame to a terminal cost real CPU (unbuffered writes plus the
// terminal rendering them).
bool verbose_log() {
    static const bool enabled = std::getenv("PSPRECOMP_VERBOSE") != nullptr;
    return enabled;
}

// Last perspective projection used by a 3D draw (PSPRECOMP_PLAYER_LOG).
std::array<float, 16> last_perspective_projection{};

// Last pad state handed to the game (for PSPRECOMP_PLAYER_RECORD).
std::uint32_t last_pad_buttons{};
std::uint8_t last_pad_lx{128u}, last_pad_ly{128u};
std::uint64_t vblank_wait_count{};
std::uint32_t last_frame_buffer{0u};
bool has_last_frame_buffer{false};
std::uint64_t starvation_tick_total{};
std::uint32_t busywait_tracked_pc{0u};
std::uint64_t busywait_same_pc_count{0u};
std::uint64_t frame_report_ticks{0u};

// Generic HLE stub: returns 0 in v0.
void register_generic_stub(psprecomp::Runtime &rt, const char *library, std::uint32_t nid) {
    rt.register_hle(library, nid, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
        ctx.set_gpr(2, 0u);
    });
}

void save_ge_list_context(GeListRecord &record) {
    record.has_saved_context = true;
    record.saved_commands = ge_state.commands;
    record.saved_transform = ge_state.transform;
}

void restore_ge_list_context(const GeListRecord &record) {
    if (!record.has_saved_context) return;
    ge_state.commands = record.saved_commands;
    ge_state.transform = record.saved_transform;
}

// Split screen (spongebob_shared_world.hpp): the HUD is drawn with an
// orthographic projection in screen pixels (world = identity, vertices in
// pixels). Each frame shows only its middle half, so a HUD draw lying in the
// outer third of the screen is moved a quarter of the width inwards (returned
// in pixels, applied to the viewport centre), staying in the half on show.
float float24(std::uint32_t command) { return std::bit_cast<float>((command & 0x00FFFFFFu) << 8u); }
std::uint32_t float24_command(std::uint32_t command, float value) {
    return (command & 0xFF000000u) | (std::bit_cast<std::uint32_t>(value) >> 8u);
}

float split_hud_shift(const psprecomp::GuestMemory &mem, const std::array<std::uint32_t, 256> &commands,
                      const GeTransformState &t, std::uint32_t vertex_address, std::uint32_t index_address,
                      std::uint32_t primitive_data) {
    const auto &P = t.projection;
    const std::uint32_t vtype = commands[0x12u] & 0x00FFFFFFu;
    if (P[3] != 0.0f || P[7] != 0.0f || P[11] != 0.0f || (vtype & (1u << 23u)) != 0u) return 0.0f;  // 3D, or 2D through mode
    const std::uint32_t tc = vtype & 3u, color = (vtype >> 2u) & 7u, normal = (vtype >> 5u) & 3u;
    const std::uint32_t position = (vtype >> 7u) & 3u, weight = (vtype >> 9u) & 3u, index = (vtype >> 11u) & 3u;
    const std::uint32_t morphs = ((vtype >> 18u) & 7u) + 1u;
    if (weight != 0u || morphs != 1u || position != 3u || index == 3u) return 0.0f;  // only float positions
    std::uint32_t size = 0u, align = 1u;
    const auto field = [&](std::uint32_t bytes, std::uint32_t alignment) {
        size = (size + alignment - 1u) & ~(alignment - 1u);
        const std::uint32_t at = size;
        size += bytes;
        align = std::max(align, alignment);
        return at;
    };
    constexpr std::uint32_t kSizes[4] = {0u, 1u, 2u, 4u};
    if (tc != 0u) field(2u * kSizes[tc], kSizes[tc]);
    if (color != 0u) field(color == 7u ? 4u : 2u, color == 7u ? 4u : 2u);
    if (normal != 0u) field(3u * kSizes[normal], kSizes[normal]);
    const std::uint32_t at = field(12u, 4u);
    const std::uint32_t stride = (size + align - 1u) & ~(align - 1u);
    const std::uint32_t count = std::min<std::uint32_t>(primitive_data & 0xFFFFu, 512u);
    // x on screen: clip = P * view * world * position (ortho: w is constant).
    const float cx = commands[0x45u] != 0u ? float24(commands[0x45u]) : 0.0f, sx = float24(commands[0x42u]);
    const float offset = static_cast<float>(commands[0x4Cu] & 0xFFFFu) / 16.0f;
    float lo = 1e9f, hi = -1e9f;
    for (std::uint32_t i = 0u; i < count; ++i) {
        std::uint32_t n = i;
        if (index == 1u) n = mem.load8(index_address + i);
        else if (index == 2u) n = mem.load16(index_address + i * 2u);
        const std::uint32_t v = vertex_address + n * stride + at;
        if (mem.raw_pointer(v, 12u) == nullptr) return 0.0f;
        float p[3];
        for (std::uint32_t k = 0u; k < 3u; ++k) p[k] = std::bit_cast<float>(mem.load32(v + k * 4u));
        float w[3];  // world
        for (std::uint32_t r = 0u; r < 3u; ++r)
            w[r] = t.world[r] * p[0] + t.world[3u + r] * p[1] + t.world[6u + r] * p[2] + t.world[9u + r];
        float e[3];  // view
        for (std::uint32_t r = 0u; r < 3u; ++r)
            e[r] = t.view[r] * w[0] + t.view[3u + r] * w[1] + t.view[6u + r] * w[2] + t.view[9u + r];
        const float clip_x = P[0] * e[0] + P[4] * e[1] + P[8] * e[2] + P[12];
        const float clip_w = P[15];
        if (clip_w == 0.0f) return 0.0f;
        const float x = cx + clip_x / clip_w * sx - offset;
        lo = std::min(lo, x);
        hi = std::max(hi, x);
    }
    if (lo > hi) return 0.0f;
    std::uint32_t width = 480u, height = 272u;
    ge_gpu_backend_display_logical_size(width, height);
    const float screen = static_cast<float>(width);
    if (hi - lo >= 0.9f * screen) return 0.0f;  // full width: a fade or a backdrop
    const float centre = 0.5f * (lo + hi);
    return centre < screen / 3.0f ? screen / 4.0f : centre > screen * 2.0f / 3.0f ? -screen / 4.0f : 0.0f;
}

// Rendering.DrawDistance / ObjectDistance as they apply now (online: the host's).
std::uint32_t scenery_distance_scale() {
    return coop_online() ? coop_draw_distance() : spongebob_render_configuration().rendering.draw_distance_scale;
}
std::uint32_t object_distance_scale() {
    if (coop_online()) return coop_object_distance();
    const RenderingConfiguration &rendering = spongebob_render_configuration().rendering;
    return rendering.object_distance_scale != 0u ? rendering.object_distance_scale : rendering.draw_distance_scale;
}
float scenery_base_far();
float scenery_written_far();

bool execute_ge_list(psprecomp::Runtime &rt, GeListRecord &list) {
    struct JoinVertexJobs { ~JoinVertexJobs() { join_ge_vertex_jobs(); } } join_on_return;
    constexpr std::uint32_t kMaximumCommandsPerRun = 4'000'000u;
    // One lookup per command: load32 resolved the address once per byte.
    const auto read_command = [&](std::uint32_t address, std::uint32_t &value) -> bool {
        const std::uint8_t *bytes = rt.memory().raw_pointer(address, 4u);
        if (bytes == nullptr) return false;
        value = static_cast<std::uint32_t>(bytes[0]) | (static_cast<std::uint32_t>(bytes[1]) << 8u) |
                (static_cast<std::uint32_t>(bytes[2]) << 16u) | (static_cast<std::uint32_t>(bytes[3]) << 24u);
        return true;
    };
    struct CallFrame { std::uint32_t return_pc{}; std::uint32_t offset_address{}; std::uint32_t base{}; };
    std::vector<CallFrame> call_stack;

    list.state = GeListState::Running;
    ++frame_profile.ge_runs;
    std::uint32_t executed = 0u;
    while (executed < kMaximumCommandsPerRun) {
        const std::uint32_t pc = list.pc;
        if ((pc & 3u) != 0u) { list.state = GeListState::Error; return false; }
        std::uint32_t op{};
        if (!read_command(pc, op)) { list.state = GeListState::Error; return false; }

        const std::uint32_t command = op >> 24u;
        const std::uint32_t data = op & 0x00FFFFFFu;
        ++frame_profile.ge_commands;
        // PSPRECOMP_GE_LIST_DIAG: opcode and PC-page histogram, printed every 2M commands.
        static const bool list_diag = std::getenv("PSPRECOMP_GE_LIST_DIAG") != nullptr;
        if (list_diag) {
            static std::array<std::uint64_t, 256> opcode_hist{};
            static std::unordered_map<std::uint32_t, std::uint64_t> page_hist;
            static std::uint64_t seen = 0u;
            ++opcode_hist[command];
            ++page_hist[pc & ~0xFFFu];
            if (++seen % 2000000u == 0u) {
                std::cerr << "[ge-list] top opcodes:";
                for (int k = 0; k < 6; ++k) {
                    const auto top = std::max_element(opcode_hist.begin(), opcode_hist.end());
                    std::cerr << " 0x" << std::hex << (top - opcode_hist.begin()) << std::dec << "=" << *top;
                    *top = 0u;
                }
                std::cerr << " | top pages:";
                for (int k = 0; k < 4 && !page_hist.empty(); ++k) {
                    auto top = std::max_element(page_hist.begin(), page_hist.end(),
                                                [](const auto &a, const auto &b) { return a.second < b.second; });
                    std::cerr << " " << psprecomp::hex32(top->first) << "=" << top->second;
                    page_hist.erase(top);
                }
                std::cerr << "\n";
                opcode_hist.fill(0u);
                page_hist.clear();
            }
        }

        ge_state.commands[command] = op;
        // 0x2A-0x41: bone, world, view, projection and texture (0x40 TMS / 0x41
        // TMD) matrices. Stopping at 0x3F dropped the texture matrix, leaving
        // it all zeros: uvgen=1 surfaces (water, stomach acid) sampled one texel.
        if (command >= 0x2Au && command <= 0x41u)
            update_ge_transform_state(ge_state.transform, command, data);

        ++executed;
        std::uint32_t next_pc = (pc + 4u) & 0x0FFFFFFFu;

        switch (command) {
        case kGeCommandNop:
            break;
        case kGeCommandVertexAddress:
            ge_state.vertex_address = ge_relative_address(data);
            break;
        case kGeCommandIndexAddress:
            ge_state.index_address = ge_relative_address(data);
            break;
        case kGeCommandPrimitive: {
            ProfileScope prim_scope(frame_profile.ge_prim_ns);
            if (ge_state.transform.projection[11] != 0.0f)  // perspective (w = -z)
                last_perspective_projection = ge_state.transform.projection;
            GeRenderStats stats{};
            std::string error;
            // Draw distance (Rendering.DrawDistance / F1 menu): push the far plane of
            // perspective projections out by an integer factor, for rendering only.
            // The projection is OpenGL-style: m22 = -(f+n)/(f-n), m32 = -2fn/(f-n).
            const std::uint32_t far_scale = scenery_distance_scale();
            const auto &projection = ge_state.transform.projection;
            const bool perspective = projection[11] != 0.0f && projection[10] != -1.0f && projection[10] != 1.0f;
            bool extend_far = far_scale > 1u && perspective;
            // Distant detail: skip small meshes beyond the engine's own view distance.
            if (extend_far && spongebob_render_configuration().rendering.distant_detail != 0u) {
                static constexpr std::array<float, 3> kMinPixels{0.0f, 4.0f, 10.0f};
                const float min_pixels = kMinPixels[std::min(spongebob_render_configuration().rendering.distant_detail, 2u)];
                std::uint32_t next_vertex = 0u, next_index = 0u;
                if (ge_draw_is_distant_detail(rt.memory(), ge_state.commands, ge_state.transform, ge_state.vertex_address,
                                              ge_state.index_address, data, scenery_base_far(), min_pixels,
                                              next_vertex, next_index)) {
                    ge_state.vertex_address = next_vertex;
                    ge_state.index_address = next_index;
                    break;
                }
            }
            GeTransformState extended;
            // Fog hides the original far cut (geometry reaches full fog right at
            // the old far plane), so stretch it by the same factor:
            // fog = (z + end) * slope  ->  end * N, slope / N.
            std::array<std::uint32_t, 256> fog_commands;
            bool extend_fog = false;
            if (extend_far && (ge_state.commands[0x1Fu] & 1u) != 0u) {
                fog_commands = ge_state.commands;
                const auto f24 = [](std::uint32_t command) {
                    const std::uint32_t bits = (command & 0x00FFFFFFu) << 8u;
                    float value;
                    std::memcpy(&value, &bits, sizeof value);
                    return value;
                };
                const auto to24 = [](std::uint32_t op, float value) {
                    std::uint32_t bits;
                    std::memcpy(&bits, &value, sizeof bits);
                    return (op & 0xFF000000u) | (bits >> 8u);
                };
                const float scale = static_cast<float>(far_scale);
                fog_commands[0xCDu] = to24(fog_commands[0xCDu], f24(fog_commands[0xCDu]) * scale);
                fog_commands[0xCEu] = to24(fog_commands[0xCEu], f24(fog_commands[0xCEu]) / scale);
                extend_fog = true;
            }
            if (extend_far) {
                extended = ge_state.transform;
                const float a = projection[10], b = projection[14];
                const float near_plane = b / (a - 1.0f), far_plane = b / (a + 1.0f);
                // A projection the viewport rebuilt after its far plane was moved is extended already.
                const float written = scenery_written_far();
                const bool extended_already = written > 0.0f && std::fabs(far_plane - written) <= written * 0.01f &&
                                              written > scenery_base_far() * 1.01f;
                if (near_plane > 0.0f && far_plane > near_plane && std::isfinite(far_plane) && !extended_already) {
                    const float new_far = far_plane * static_cast<float>(far_scale);
                    extended.projection[10] = -(new_far + near_plane) / (new_far - near_plane);
                    extended.projection[14] = -2.0f * new_far * near_plane / (new_far - near_plane);
                }
            }
            // Split screen: HUD pieces near an edge move into the half on show.
            std::array<std::uint32_t, 256> split_commands;
            const float split_shift = ge_renderer_split_hud() ? split_hud_shift(rt.memory(), ge_state.commands,
                                                                                  ge_state.transform, ge_state.vertex_address,
                                                                                  ge_state.index_address, data)
                                                              : 0.0f;
            if (split_shift != 0.0f) {
                split_commands = extend_fog ? fog_commands : ge_state.commands;
                split_commands[0x45u] = float24_command(split_commands[0x45u], float24(split_commands[0x45u]) + split_shift);
            }
            if (!render_ge_primitive(rt.memory(), split_shift != 0.0f ? split_commands : extend_fog ? fog_commands : ge_state.commands,
                                     extend_far ? extended : ge_state.transform,
                                     ge_state.vertex_address, ge_state.index_address,
                                     data, stats, error)) {
                list.state = GeListState::Error;
                std::cerr << "[ge] rasterizer failed pc=" << psprecomp::hex32(pc)
                          << ": " << error << "\n";
                return false;
            }
            ge_state.vertex_address = stats.next_vertex_address;
            ge_state.index_address = stats.next_index_address;
            break;
        }
        case kGeCommandBoundingBox: {
            GeBoundingBoxResult result{};
            std::string error;
            if (!test_ge_bounding_box(rt.memory(), ge_state.commands, ge_state.transform,
                                      ge_state.vertex_address, ge_state.index_address,
                                      data & 0xFFFFu, result, error)) {
                list.state = GeListState::Error;
                return false;
            }
            ge_state.bounding_box_result = result.visible;
            ge_state.vertex_address = result.next_vertex_address;
            ge_state.index_address = result.next_index_address;
            break;
        }
        case kGeCommandJump:
            next_pc = ge_relative_address(data & 0x00FFFFFCu);
            break;
        case kGeCommandBoundingBoxJump:
            if (!ge_state.bounding_box_result)
                next_pc = ge_relative_address(data & 0x00FFFFFCu);
            break;
        case kGeCommandCall:
            call_stack.push_back(CallFrame{next_pc, ge_state.offset_address,
                                           ge_state.commands[kGeCommandBase]});
            next_pc = ge_relative_address(data & 0x00FFFFFCu);
            break;
        case kGeCommandReturn:
            if (call_stack.empty()) { list.state = GeListState::Error; return false; }
            {
                const CallFrame frame = call_stack.back();
                call_stack.pop_back();
                ge_state.offset_address = frame.offset_address;
                ge_state.commands[kGeCommandBase] = frame.base;
                next_pc = frame.return_pc & 0x0FFFFFFFu;
            }
            break;
        case kGeCommandOffsetAddress:
            ge_state.offset_address = op << 8u;
            break;
        case kGeCommandOrigin:
            ge_state.offset_address = pc;
            break;
        case kGeCommandEnd: {
            std::uint32_t previous{};
            if (pc >= 4u && read_command(pc - 4u, previous) &&
                (previous >> 24u) == kGeCommandFinish) {
                static const bool diag = std::getenv("PSPRECOMP_GE_LIST_DIAG") != nullptr;
                static int shown = 0;
                if (diag && shown < 8) {
                    ++shown;
                    std::cerr << "[ge-list] FINISH+END list=" << psprecomp::hex32(list.list_address)
                              << " end_pc=" << psprecomp::hex32(pc) << " executed=" << executed
                              << " bytes_from_start=" << (pc - list.list_address) << "\n";
                }
                list.state = GeListState::Completed;
                list.pc = next_pc;
                return true;
            }
            const std::uint32_t link = ge_relative_address(data);
            {
                static const bool diag = std::getenv("PSPRECOMP_GE_LIST_DIAG") != nullptr;
                static int shown = 0;
                if (diag && link != 0u && link != pc && shown < 12) {
                    ++shown;
                    std::cerr << "[ge-list] END links: pc=" << psprecomp::hex32(pc) << " end_data="
                              << psprecomp::hex32(data) << " prev=" << psprecomp::hex32(previous)
                              << " -> " << psprecomp::hex32(link) << " list=" << psprecomp::hex32(list.list_address)
                              << " stall=" << psprecomp::hex32(list.stall_address) << "\n";
                }
            }
            if (link == 0u || link == pc) {
                static const bool diag = std::getenv("PSPRECOMP_GE_LIST_DIAG") != nullptr;
                if (diag)
                    std::cerr << "[ge-list] list=" << psprecomp::hex32(list.list_address)
                              << " stall=" << psprecomp::hex32(list.stall_address) << " end_pc=" << psprecomp::hex32(pc)
                              << " executed=" << executed << "\n";
                list.state = GeListState::Completed;
                return true;
            }
            next_pc = link;
            break;
        }
        case kGeCommandSignal:
        case kGeCommandFinish:
            break;
        default:
            break;
        }
        {
            // PSPRECOMP_GE_LIST_DIAG: trace control flow of one list run (the 300th).
            static const bool diag = std::getenv("PSPRECOMP_GE_LIST_DIAG") != nullptr;
            static std::uint64_t run_id = 0u;
            constexpr std::uint64_t traced_run = 300u;
            if (diag && executed == 1u) ++run_id;
            if (diag && run_id == traced_run && next_pc != ((pc + 4u) & 0x0FFFFFFFu) && executed < 200000u)
                std::cerr << "[ge-flow] pc=" << psprecomp::hex32(pc) << " op=" << psprecomp::hex32(op)
                          << " -> " << psprecomp::hex32(next_pc) << " base=" << psprecomp::hex32(ge_state.commands[kGeCommandBase])
                          << " offset=" << psprecomp::hex32(ge_state.offset_address) << " depth=" << call_stack.size() << "\n";
        }
        list.pc = next_pc;
    }

    list.state = GeListState::Error;
    std::cerr << "[ge] display list exceeded command safety limit pc="
              << psprecomp::hex32(list.pc) << "\n";
    return false;
}

void ge_list_enqueue(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    const std::uint32_t list_address = ctx.gpr[4];
    const std::uint32_t stall_address = ctx.gpr[5];
    const std::uint32_t callback_id = ctx.gpr[6];
    ++ge_enqueue_count;
    if (verbose_log())
        std::cerr << "[ge] enqueue list=" << psprecomp::hex32(list_address)
                  << " pc=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
    GeListRecord record{};
    record.guest_id = ge_list_table.next_raw_id++;
    record.list_address = list_address;
    record.stall_address = stall_address;
    record.pc = list_address;
    record.callback_id = static_cast<std::int32_t>(callback_id);
    record.state = GeListState::Queued;
    const std::uint32_t guest_id = record.guest_id;
    ge_list_table.lists[guest_id] = std::move(record);
    ge_list_table.queue.push_back(guest_id);
    ctx.set_gpr(2, guest_id);
    {
        ProfileScope scope(frame_profile.ge_ns);
        (void)execute_ge_list(rt, ge_list_table.lists[guest_id]);
    }
}

void ge_list_sync(psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
    const std::uint32_t list_id = ctx.gpr[4];
    ++ge_list_sync_count;
    if (verbose_log())
        std::cerr << "[ge] sync list=" << psprecomp::hex32(list_id)
                  << " count=" << ge_list_sync_count
                  << " pc=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
    const auto it = ge_list_table.lists.find(list_id);
    if (it != ge_list_table.lists.end()) it->second.state = GeListState::Completed;
    ctx.set_gpr(2, 0u);
}

void ge_draw_sync(psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
    ++ge_draw_sync_count;
    if (verbose_log())
        std::cerr << "[ge] draw_sync count=" << ge_draw_sync_count
                  << " pc=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
    ctx.set_gpr(2, 0u);
}

void register_ge_hle(psprecomp::Runtime &rt) {
    rt.register_hle("sceGe_user", 0xE47E40E4u, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, kEdramBase); });  // sceGeEdramGetAddr
    rt.register_hle("sceGe_user", 0x1F6752ADu, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, kEdramSize); });  // sceGeEdramGetSize
    rt.register_hle("sceGe_user", 0xB77905EAu, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeEdramSetAddrTranslation
    rt.register_hle("sceGe_user", 0xAB49E76Au, ge_list_enqueue);  // sceGeListEnQueue
    rt.register_hle("sceGe_user", 0x1C0D95A6u, ge_list_enqueue);  // sceGeListEnQueueHead
    rt.register_hle("sceGe_user", 0xE0D68148u, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeListUpdateStallAddr
    rt.register_hle("sceGe_user", 0x03444EB4u, ge_list_sync);     // sceGeListSync
    rt.register_hle("sceGe_user", 0xB287BD61u, ge_draw_sync);     // sceGeDrawSync
    rt.register_hle("sceGe_user", 0x4C06E472u, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeContinue
    rt.register_hle("sceGe_user", 0xA4FC06A4u, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeSetCallback
    rt.register_hle("sceGe_user", 0x05DB22CEu, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeUnsetCallback
    rt.register_hle("sceGe_user", 0xDC93CFEFu, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeGetCmd
    rt.register_hle("sceGe_user", 0x438A385Au, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeSaveContext
    rt.register_hle("sceGe_user", 0x0BF608FBu, [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });          // sceGeRestoreContext
}

// sceAtrac3plus (8) — stubs (Opción A: sin FFmpeg).
void register_atrac3_stubs(psprecomp::Runtime &rt) {
    register_generic_stub(rt, "sceAtrac3plus", 0x5D268707u);
    register_generic_stub(rt, "sceAtrac3plus", 0x61EB33F5u);
    register_generic_stub(rt, "sceAtrac3plus", 0x6A8C3CD5u);
    register_generic_stub(rt, "sceAtrac3plus", 0x7A20E7AFu);
    register_generic_stub(rt, "sceAtrac3plus", 0x7DB31251u);
    register_generic_stub(rt, "sceAtrac3plus", 0x868120B5u);
    register_generic_stub(rt, "sceAtrac3plus", 0x9AE849A7u);
    register_generic_stub(rt, "sceAtrac3plus", 0xE88F759Bu);
}

struct ImportStub { const char *library; std::uint32_t nid; };
static constexpr ImportStub kOtherStubs[] = {
    {"IoFileMgrForUser", 0x06A70004u}, {"IoFileMgrForUser", 0x109F50BCu}, {"IoFileMgrForUser", 0x1117C65Fu},
    {"IoFileMgrForUser", 0x27EB27B8u}, {"IoFileMgrForUser", 0x3251EA56u}, {"IoFileMgrForUser", 0x42EC03ACu},
    {"IoFileMgrForUser", 0x54F5FB11u}, {"IoFileMgrForUser", 0x6A638D83u}, {"IoFileMgrForUser", 0x779103A0u},
    {"IoFileMgrForUser", 0x810C4BC3u}, {"IoFileMgrForUser", 0xA0B5A7C2u}, {"IoFileMgrForUser", 0xACE946E8u},
    {"IoFileMgrForUser", 0xB29DDF9Cu}, {"IoFileMgrForUser", 0xE3EB004Cu}, {"IoFileMgrForUser", 0xEB092469u},
    {"IoFileMgrForUser", 0xF27A9C51u},
    {"Kernel_Library", 0x092968F4u}, {"Kernel_Library", 0x3B84732Du}, {"Kernel_Library", 0x5F10D406u},
    {"LoadExecForUser", 0x05572A5Fu}, {"LoadExecForUser", 0x4AC57943u},
    {"ModuleMgrForUser", 0x2E0911AAu}, {"ModuleMgrForUser", 0x8F2DF740u}, {"ModuleMgrForUser", 0xD1FF982Au},
    {"ModuleMgrForUser", 0xD8B73127u}, {"ModuleMgrForUser", 0xF0A26395u},
    {"sceAudio", 0x01562BA3u}, {"sceAudio", 0x136CAF51u}, {"sceAudio", 0x13F592BCu}, {"sceAudio", 0x2D53F36Eu},
    {"sceAudio", 0x43196845u}, {"sceAudio", 0x5EC81C55u}, {"sceAudio", 0x647CEF33u}, {"sceAudio", 0x6FC46853u},
    {"sceAudio", 0x95FD0C2Du}, {"sceAudio", 0xB011922Fu}, {"sceAudio", 0xB7E1D8E7u}, {"sceAudio", 0xCB2E439Eu},
    {"sceAudio", 0xE2D56B2Du},
    {"sceCtrl", 0x1F4011E6u}, {"sceCtrl", 0x1F803938u}, {"sceCtrl", 0x3A622550u},
    {"sceImpose", 0x36AA6E91u},
    {"sceNet", 0x0BF0A3AEu}, {"sceNet", 0x281928A9u}, {"sceNet", 0x39AF39A6u},
    {"sceNetAdhoc", 0x6F92741Bu}, {"sceNetAdhoc", 0x7F27BB5Eu}, {"sceNetAdhoc", 0xA62C6F57u},
    {"sceNetAdhoc", 0xABED3790u}, {"sceNetAdhoc", 0xDFE53E03u}, {"sceNetAdhoc", 0xE1D621D7u},
    {"sceNetAdhocctl", 0x08FFF7A0u}, {"sceNetAdhocctl", 0x20B317A0u}, {"sceNetAdhocctl", 0x34401D65u},
    {"sceNetAdhocctl", 0x5E7F79C9u}, {"sceNetAdhocctl", 0x6402490Bu}, {"sceNetAdhocctl", 0x81AEE1BEu},
    {"sceNetAdhocctl", 0x9D689E13u}, {"sceNetAdhocctl", 0xE162CB14u}, {"sceNetAdhocctl", 0xE26F226Eu},
    {"sceNetAdhocctl", 0xEC0635C1u},
    {"scePower", 0x04B7766Eu}, {"scePower", 0xDFA8BAF8u},
    {"sceSuspendForUser", 0x090CCB3Fu},
    {"sceUmdUser", 0x46EBB729u}, {"sceUmdUser", 0x8EF08FCEu}, {"sceUmdUser", 0xC6183D47u},
    {"sceUtility", 0x2A2B3DE0u}, {"sceUtility", 0x2AD8E239u}, {"sceUtility", 0x34B78343u}, {"sceUtility", 0x50C4CD57u},
    {"sceUtility", 0x67AF3428u}, {"sceUtility", 0x8874DBE0u}, {"sceUtility", 0x95FC253Bu}, {"sceUtility", 0x9790B33Cu},
    {"sceUtility", 0x9A1C91D7u}, {"sceUtility", 0xA5DA2406u}, {"sceUtility", 0xD4B95FFBu}, {"sceUtility", 0xE49BFE92u},
    {"sceWlanDrv", 0xD7763699u},
    {"StdioForUser", 0x172D316Eu}, {"StdioForUser", 0xA6BAB2E9u}, {"StdioForUser", 0xF78BA90Au},
    {"UtilsForUser", 0x27CC57F0u}, {"UtilsForUser", 0x3EE30821u}, {"UtilsForUser", 0x71EC4271u},
    {"UtilsForUser", 0x79D1C3FAu}, {"UtilsForUser", 0x91E4F6A7u},
};

void register_other_stubs(psprecomp::Runtime &rt) {
    for (const ImportStub &stub : kOtherStubs) {
        register_generic_stub(rt, stub.library, stub.nid);
    }

    // sceUmdGetDriveStat — the boot polls this until it reports "disc inserted"
    // (state 2) with a 100 ms delay in between. Returning 0 (the generic stub)
    // made that poll spin forever. Report the disc as inserted so the boot can
    // advance past the UMD wait.
    rt.register_hle("sceUmdUser", 0x6B4A146Cu,  // sceUmdGetDriveStat
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            static std::uint32_t calls = 0u;
            ++calls;
            if (calls <= 40u)
                std::cerr << "[umd] GetDriveStat #" << calls << " uid="
                          << psprecomp::runtime_thread_uid() << " -> 0x32\n";
            ctx.set_gpr(2, 0x32u);
        });
    rt.register_hle("sceUmdUser", 0x46EBB729u,  // sceUmdCheckMedium
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            static std::uint32_t calls = 0u;
            ++calls;
            if (calls <= 40u)
                std::cerr << "[umd] CheckMedium #" << calls << " uid="
                          << psprecomp::runtime_thread_uid() << " -> 1\n";
            ctx.set_gpr(2, 1u);
        });
    rt.register_hle("sceUmdUser", 0x8EF08FCEu,  // sceUmdWaitDriveStat
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            static std::uint32_t calls = 0u;
            ++calls;
            if (calls <= 40u)
                std::cerr << "[umd] WaitDriveStat #" << calls << " uid="
                          << psprecomp::runtime_thread_uid() << " a0="
                          << psprecomp::hex32(ctx.gpr[4]) << " -> 0\n";
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceUmdUser", 0xC6183D47u,  // sceUmdActivate
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            static std::uint32_t calls = 0u;
            ++calls;
            if (calls <= 40u)
                std::cerr << "[umd] Activate #" << calls << " uid="
                          << psprecomp::runtime_thread_uid() << " a0="
                          << psprecomp::hex32(ctx.gpr[4]) << " -> 0\n";
            ctx.set_gpr(2, 0u);
        });

    // Minimal sceCtrl (input): expose the host keyboard/gamepad as the PSP pad.
    rt.register_hle("sceCtrl", 0x1F4011E6u,  // sceCtrlSetSamplingMode
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    const auto write_pad = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
        const std::uint32_t destination = ctx.gpr[4];
        const std::uint32_t count = ctx.gpr[5];
        if (count == 0u) { ctx.set_gpr(2, 0u); return; }
        constexpr std::uint32_t kSampleSize = 16u;
        if (count > 64u ||
            rt.memory().raw_pointer(destination, static_cast<std::size_t>(count) * kSampleSize) == nullptr) {
            ctx.set_gpr(2, 0x80000103u);
            return;
        }
        const bool online = coop_online();  // both players' controls come from the session
        const HostInputState input = online ? coop_player1_input() : display_window_input();
        // Headless testing: OR in a synthetic button so the game can advance
        // past "press any button" without a real keyboard.
        std::uint32_t buttons = input.buttons;
        if (const char *sim = std::getenv("PSPRECOMP_SIMULATE_BUTTON"))
            buttons |= static_cast<std::uint32_t>(std::strtoul(sim, nullptr, 0));
        // PSPRECOMP_INPUT_SCRIPT (spongebob_input_script.hpp): so menus see press/release edges.
        static const std::vector<ScriptedPress> script = parse_input_script(std::getenv("PSPRECOMP_INPUT_SCRIPT"));
        std::uint8_t analog_x = input.analog_x, analog_y = input.analog_y;
        // The right stick (spongebob_camera_stick.hpp), PSP style: 128 = centre, y down.
        std::uint8_t camera_x = static_cast<std::uint8_t>(128 + std::clamp(input.camera_x, -127, 127));
        std::uint8_t camera_y = static_cast<std::uint8_t>(128 - std::clamp(input.camera_y, -127, 127));
        if (!online) apply_input_script(script, frame_present_count, buttons, analog_x, analog_y, &camera_x, &camera_y);
        for (std::uint32_t i = 0u; i < count; ++i) {
            const std::uint32_t sample = destination + i * kSampleSize;
            rt.memory().store32(sample, 0u);              // TimeStamp
            rt.memory().store32(sample + 4u, buttons);    // Buttons (PSP bitmask)
            rt.memory().store8(sample + 8u, analog_x);  // Lx
            rt.memory().store8(sample + 9u, analog_y);  // Ly
            rt.memory().store8(sample + 10u, camera_x);       // rx (the game never reads it)
            rt.memory().store8(sample + 11u, camera_y);       // ry
            rt.memory().zero(sample + 12u, 4u);               // Rsrv
        }
        // PSPRECOMP_INPUT_RECORD=<file> / PSPRECOMP_INPUT_REPLAY=<file>: record every
        // pad read the game makes (live play), and feed it back read for read in a
        // later run (headless), so a play session to any level can be reproduced.
        // Records are {u32 read index, u32 frame, u32 buttons, u8 lx, u8 ly, u8 rx^0x80, u8 ry^0x80}:
        // older recordings have 0 there, the right stick at rest.
        // Virtual time makes the game deterministic for the same input; replay
        // checks the frame of each read and warns once if it drifts.
        {
            static std::uint64_t read_index = 0u;
            struct PadRecord { std::uint32_t index, frame, buttons; std::uint8_t lx, ly, rx, ry; };
            static std::FILE *record = [] {
                const char *path = std::getenv("PSPRECOMP_INPUT_RECORD");
                std::FILE *f = path != nullptr ? std::fopen(path, "wb") : nullptr;
                if (f != nullptr) std::cerr << "[input] recording pad reads to " << path << "\n";
                return f;
            }();
            static std::vector<PadRecord> replay = [] {
                std::vector<PadRecord> list;
                const char *path = std::getenv("PSPRECOMP_INPUT_REPLAY");
                if (std::FILE *f = path != nullptr ? std::fopen(path, "rb") : nullptr) {
                    PadRecord r{};
                    while (std::fread(&r, sizeof r, 1u, f) == 1u) list.push_back(r);
                    std::fclose(f);
                    std::cerr << "[input] replaying " << list.size() << " pad reads from " << path << "\n";
                }
                return list;
            }();
            if (read_index < replay.size()) {
                const PadRecord &r = replay[read_index];
                static bool warned = false;
                if (!warned && r.frame != static_cast<std::uint32_t>(frame_present_count)) {
                    warned = true;
                    std::cerr << "[input] WARNING replay drift at read " << read_index << ": recorded frame "
                              << r.frame << ", now " << frame_present_count << "\n";
                }
                buttons = r.buttons;
                analog_x = r.lx;
                analog_y = r.ly;
                camera_x = static_cast<std::uint8_t>(r.rx ^ 0x80u);
                camera_y = static_cast<std::uint8_t>(r.ry ^ 0x80u);
                if (read_index + 1u == replay.size())
                    std::cerr << "[input] replay finished at frame " << frame_present_count << "\n";
                for (std::uint32_t i = 0u; i < count; ++i) {
                    const std::uint32_t sample = destination + i * kSampleSize;
                    rt.memory().store32(sample + 4u, buttons);
                    rt.memory().store8(sample + 8u, analog_x);
                    rt.memory().store8(sample + 9u, analog_y);
                    rt.memory().store8(sample + 10u, camera_x);
                    rt.memory().store8(sample + 11u, camera_y);
                }
            }
            if (record != nullptr) {
                const PadRecord r{static_cast<std::uint32_t>(read_index), static_cast<std::uint32_t>(frame_present_count),
                                  buttons, analog_x, analog_y,
                                  static_cast<std::uint8_t>(camera_x ^ 0x80u), static_cast<std::uint8_t>(camera_y ^ 0x80u)};
                std::fwrite(&r, sizeof r, 1u, record);
                std::fflush(record);  // 1-2 reads per frame; nothing lost on Ctrl+C or a crash
            }
            ++read_index;
        }
        last_pad_buttons = buttons;
        last_pad_lx = analog_x;
        last_pad_ly = analog_y;
        camera_stick_set(camera_x, camera_y);
        ctx.set_gpr(2, count);
    };
    rt.register_hle("sceCtrl", 0x3A622550u,  // sceCtrlPeekBufferPositive
        [write_pad](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) { write_pad(rt, ctx); });
    rt.register_hle("sceCtrl", 0x1F803938u,  // sceCtrlReadBufferPositive
        [write_pad](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) { write_pad(rt, ctx); });

    // sceIoGetstat: the boot polls this 444k times while the asset loader waits
    // for files. The generic stub returned 0 with an uninitialised SceIoStat, so
    // the guest read garbage and re-polled forever. Fill a real SceIoStat and
    // return ENOENT for files that are not present on the host.
    rt.register_hle("IoFileMgrForUser", 0xACE946E8u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            static std::size_t traced = 0u;
            const std::string path = rt.memory().read_c_string(ctx.gpr[4]);
            const std::filesystem::path stand_in = cut_level_file(rt, path);
            if (traced < 30u) {
                ++traced;
                std::cerr << "[io] getstat uid=" << psprecomp::runtime_thread_uid()
                          << " path=\"" << path << "\" ra=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
            }
            const std::uint32_t stat_address = ctx.gpr[5];
            if (stat_address == 0u || rt.memory().raw_pointer(stat_address, 0x58u) == nullptr) {
                ctx.set_gpr(2, 0x80010016u);  // EINVAL
                return;
            }
            try {
                std::error_code error;
                const std::filesystem::path native = stand_in.empty() ? rt.translate_path(path) : stand_in;
                const bool directory = std::filesystem::is_directory(native, error);
                const bool regular = std::filesystem::is_regular_file(native, error);
                if (!directory && !regular) {
                    std::cerr << "[io] getstat \"" << path << "\" -> not found\n";
                    ctx.set_gpr(2, 0x80010002u);  // ENOENT
                    return;
                }
                rt.memory().zero(stat_address, 0x58u);
                rt.memory().store32(stat_address + 0x00u, (directory ? 0x1000u : 0x2000u) | 0x01FFu);
                rt.memory().store32(stat_address + 0x04u, directory ? 0x0010u : 0x0020u);
                const std::uint64_t size = regular
                    ? static_cast<std::uint64_t>(std::filesystem::file_size(native, error)) : 0u;
                rt.memory().store32(stat_address + 0x08u, static_cast<std::uint32_t>(size));
                rt.memory().store32(stat_address + 0x0Cu, static_cast<std::uint32_t>(size >> 32u));
                ctx.set_gpr(2, 0u);
            } catch (...) {
                ctx.set_gpr(2, 0x80010002u);  // ENOENT
            }
        });

    // sceIoOpen: open a host file for the guest and hand back a real fd.
    rt.register_hle("IoFileMgrForUser", 0x109F50BCu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::string path = rt.memory().read_c_string(ctx.gpr[4]);
            const std::uint32_t flags = ctx.gpr[5];
            const std::filesystem::path stand_in = cut_level_file(rt, path);
            std::ios::openmode mode = std::ios::binary;
            const bool read = (flags & 0x0001u) != 0u || (flags & 0x0004u) != 0u;
            const bool write = (flags & 0x0002u) != 0u || (flags & 0x0004u) != 0u ||
                               (flags & 0x0008u) != 0u;
            if (read) mode |= std::ios::in;
            if (write) mode |= std::ios::out;

            try {
                static std::size_t traced = 0u;
                const std::filesystem::path native = stand_in.empty() ? rt.translate_path(path) : stand_in;
                std::fstream stream(native, mode);
                const bool ok = static_cast<bool>(stream);
                if (traced < 30u || !ok) {
                    ++traced;
                    std::cerr << "[io] open \"" << path << "\" -> \"" << native.string()
                              << "\" " << (ok ? "OK" : "FAIL") << "\n";
                }
                if (!ok) { ctx.set_gpr(2, 0x80010002u); return; }  // ENOENT
                const std::int32_t fd = file_table.next_fd++;
                file_table.files.emplace(fd, std::move(stream));
                file_table_paths[fd] = native.string();
                ctx.set_gpr(2, static_cast<std::uint32_t>(fd));
            } catch (...) {
                ctx.set_gpr(2, 0x80010002u);  // ENOENT
            }
        });

    // sceIoRead: copy bytes from a host file into guest memory.
    rt.register_hle("IoFileMgrForUser", 0x6A638D83u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            static std::size_t traced = 0u;
            const std::int32_t fd = static_cast<std::int32_t>(ctx.gpr[4]);
            const std::uint32_t dst = ctx.gpr[5];
            const std::uint32_t size = ctx.gpr[6];
            const auto it = file_table.files.find(fd);
            if (it == file_table.files.end()) { ctx.set_gpr(2, 0x80010009u); return; }  // EBADF
            const auto path_it = file_table_paths.find(fd);
            const bool is_bik = path_it != file_table_paths.end() &&
                path_it->second.size() >= 4u &&
                (path_it->second.compare(path_it->second.size() - 4u, 4u, ".bik") == 0 ||
                 path_it->second.compare(path_it->second.size() - 4u, 4u, ".BIK") == 0);

            std::uint8_t *guest = rt.memory().raw_pointer(dst, size);
            if (guest == nullptr) { ctx.set_gpr(2, 0x80010009u); return; }  // EBADF

            it->second.read(reinterpret_cast<char *>(guest), static_cast<std::streamsize>(size));
            const std::streamsize nread = it->second.gcount();
            const std::uint32_t result = nread >= 0 ? static_cast<std::uint32_t>(nread) : 0u;
            if (traced < 30u) {
                ++traced;
                std::cerr << "[io] read fd=" << fd << " size=" << size << " -> " << result
                          << (is_bik ? " [bik chunk]" : "") << "\n";
            }
            ctx.set_gpr(2, result);
        });

    // sceIoLseek (64-bit offset): the Bink decoder seeks through .bik files.
    rt.register_hle("IoFileMgrForUser", 0x27EB27B8u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            static std::size_t traced = 0u;
            const auto fd = static_cast<std::int32_t>(ctx.gpr[4]);
            const std::uint64_t raw_offset = static_cast<std::uint64_t>(ctx.gpr[6]) |
                (static_cast<std::uint64_t>(ctx.gpr[7]) << 32u);
            const auto offset = static_cast<std::int64_t>(raw_offset);
            const auto whence = static_cast<std::int32_t>(ctx.gpr[8]);
            const auto it = file_table.files.find(fd);
            if (it == file_table.files.end() || whence < 0 || whence > 2) {
                if (traced < 30u) { ++traced; std::cerr << "[io] lseek reject fd=" << fd << " whence=" << whence << "\n"; }
                ctx.set_gpr(2, 0x80010009u);  // EBADF
                ctx.set_gpr(3, 0xFFFFFFFFu);
                return;
            }
            std::ios_base::seekdir direction = std::ios::beg;
            if (whence == 1) direction = std::ios::cur;
            if (whence == 2) direction = std::ios::end;
            it->second.clear();
            it->second.seekg(static_cast<std::streamoff>(offset), direction);
            if (!it->second) {
                ctx.set_gpr(2, 0x80010016u);  // EINVAL
                ctx.set_gpr(3, 0xFFFFFFFFu);
                return;
            }
            const auto position = static_cast<std::int64_t>(it->second.tellg());
            if (position < 0) {
                ctx.set_gpr(2, 0x80010016u);  // EINVAL
                ctx.set_gpr(3, 0xFFFFFFFFu);
                return;
            }
            const auto result = static_cast<std::uint64_t>(position);
            ctx.set_gpr(2, static_cast<std::uint32_t>(result));
            ctx.set_gpr(3, static_cast<std::uint32_t>(result >> 32u));
            if (traced < 30u) {
                ++traced;
                std::cerr << "[io] lseek fd=" << fd << " offset=" << offset
                          << " whence=" << whence << " -> " << position << "\n";
            }
        });

    // sceIoClose: close and drop the host file handle.
    rt.register_hle("IoFileMgrForUser", 0x810C4BC3u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::int32_t fd = static_cast<std::int32_t>(ctx.gpr[4]);
            const bool closed = file_table.files.erase(fd) == 1u;
            ctx.set_gpr(2, closed ? 0u : 0x80010009u);  // EBADF
        });

    // sceIoWrite: copy bytes from guest memory into a host file.
    rt.register_hle("IoFileMgrForUser", 0x42EC03ACu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::int32_t fd = static_cast<std::int32_t>(ctx.gpr[4]);
            const std::uint32_t src = ctx.gpr[5];
            const std::uint32_t size = ctx.gpr[6];
            const auto it = file_table.files.find(fd);
            if (it == file_table.files.end()) { ctx.set_gpr(2, 0x80010009u); return; }
            const std::uint8_t *guest = rt.memory().raw_pointer(src, size);
            if (guest == nullptr) { ctx.set_gpr(2, 0x80010009u); return; }
            it->second.write(reinterpret_cast<const char *>(guest), static_cast<std::streamsize>(size));
            ctx.set_gpr(2, size);
        });
}

// ---------------------------------------------------------------------------
// Fase A: minimal SysMem + ThreadMan HLE.
// ---------------------------------------------------------------------------

enum class ThreadState : std::uint8_t { Ready, Running, Waiting, Completed };

struct ThreadRecord {
    std::uint32_t uid{};
    std::string name;
    std::uint32_t entry{};
    std::uint32_t stack_base{};
    std::uint32_t stack_size{};
    std::uint32_t kernel_context{};  // k0 (gpr[26]): thread control block, stack_top - 0x100.
    psprecomp::AllegrexContext context{};
    ThreadState state{ThreadState::Ready};
    std::uint32_t exit_status{};
    std::uint64_t wake_at_us{};  // 0 == not waiting; else virtual-time wake deadline.
    std::uint32_t waiting_on_thread{0u};  // 0 == not waiting on a thread; else uid being waited on.
    std::uint32_t waiting_on_mutex{0u};   // 0 == not blocked in LockMutex; else mutex uid.
    std::uint32_t mutex_lock_count{0u};   // count requested by the blocked LockMutex.
    std::uint32_t timeout_ptr{0u};        // guest SceUInt* of a timed wait (0 == none).
    std::uint32_t priority{0x20u};        // PSP priority: lower number runs first.
};

struct ThreadTable {
    std::uint32_t current_uid{1u};              // uid 1 == module_start thread.
    std::uint32_t next_uid{2u};
    std::uint32_t next_stack_top{0x0A000000u};  // PSP user RAM top; stacks grow down.
    // Stacks of deleted threads, reused before carving new ones: Bink creates
    // two short-lived 32 KiB threads per movie.
    std::vector<std::pair<std::uint32_t, std::uint32_t>> free_stacks;  // {base, size}
    std::map<std::uint32_t, ThreadRecord> threads;
    std::vector<std::uint32_t> ready_queue;
};

ThreadTable thread_table{};

// Kernel mutexes (sceKernelCreateMutex & co). Bink's audio helper thread uses
// one as its stop signal: it polls LockMutex with a 5 ms timeout and keeps
// decoding while it gets WAIT_TIMEOUT; acquiring it means "movie over, exit".
// A stub that always succeeds made the thread exit at once (silent movies).
struct KernelMutex {
    std::string name;
    std::uint32_t attr{};
    std::uint32_t owner{0u};  // thread uid, 0 == unlocked.
    std::uint32_t count{0u};
    std::vector<std::uint32_t> waiters;  // FIFO of blocked thread uids.
};
std::map<std::uint32_t, KernelMutex> kernel_mutexes;
std::uint32_t next_mutex_uid = 0x100u;

constexpr std::uint32_t kErrorWaitTimeout = 0x800201A8u;
constexpr std::uint32_t kErrorWaitDelete = 0x800201B5u;
constexpr std::uint32_t kErrorUnknownMutex = 0x800201C3u;
constexpr std::uint32_t kErrorMutexLocked = 0x800201C4u;
constexpr std::uint32_t kErrorMutexUnlockUnderflow = 0x800201C7u;
constexpr std::uint32_t kErrorMutexRecursive = 0x800201C8u;
constexpr std::uint32_t kMutexAttrRecursive = 0x200u;
// Guest memory for writing back *timeout when a timed wait expires inside the
// scheduler (no Runtime there). Set by register_mutex_hle.
psprecomp::GuestMemory *g_mutex_memory = nullptr;

struct PartitionBlock {
    std::string name;
    std::uint32_t address{};
    std::uint32_t size{};
};

struct PartitionTable {
    std::uint32_t next_uid{1u};
    // User partition arena: starts just past the loaded module and grows up
    // toward the thread stacks. ULUS-10478's image (text+data+bss) ends at
    // 0x08B60DE4; [0x08B61000, 0x08B70000) is reserved for host-owned guest
    // objects (currently unused).
    std::uint32_t next_address{0x08B70000u};
    std::map<std::uint32_t, PartitionBlock> blocks;
};

PartitionTable partition_table{};

struct FplPool {
    std::string name;
    std::uint32_t block_size{};
    std::uint32_t num_blocks{};
    std::uint32_t base_address{};
    std::vector<std::uint32_t> free_list;  // block addresses, LIFO.
};
std::map<std::uint32_t, FplPool> fpl_pools;
std::uint32_t next_fpl_uid = 1u;

// Execution-driven virtual time (mirrors VCS's virtual_time_us). Advanced by the
// runtime starvation hook and jumped directly to the next wakeup deadline when
// the scheduler would otherwise idle.
std::uint64_t virtual_time_us{};

constexpr std::uint64_t kVblankPeriodUs = 16683u;       // ~59.94 Hz PSP refresh.
constexpr std::uint64_t kTickMicroseconds = 64u;        // virtual time per starvation tick.
constexpr std::uint64_t kTickDispatchInterval = 256u;   // dispatches between ticks.

// Consecutive same-PC starvation ticks before the spin detector forces a
// cooperative yield (default 4 ticks ~= 1024 dispatches). Overridable at runtime
// via PSPRECOMP_SPIN_YIELD_TICKS so it can be tuned without rebuilding.
const std::uint64_t kSpinYieldTicks = []() {
    const char *env = std::getenv("PSPRECOMP_SPIN_YIELD_TICKS");
    if (env == nullptr || *env == '\0') return std::uint64_t{4};
    char *end = nullptr;
    const unsigned long long value = std::strtoull(env, &end, 0);
    return (end != nullptr && *end == '\0') ? static_cast<std::uint64_t>(value)
                                            : std::uint64_t{4};
}();

struct DisplayState {
    std::uint32_t mode{0u};
    std::uint32_t width{480u};
    std::uint32_t height{272u};
    std::uint32_t frame_buffer{0u};
    std::uint32_t buffer_width{512u};
    std::uint32_t pixel_format{3u};
};

DisplayState display_state{};

[[nodiscard]] std::uint64_t guest_time_us() {
    using namespace std::chrono;
    static const auto start = steady_clock::now();
    return static_cast<std::uint64_t>(
        duration_cast<microseconds>(steady_clock::now() - start).count());
}

// Guest system time is virtual time. Each poll nudges it forward by 1 us, so a
// spinner on sceKernelGetSystemTime* always sees the clock move. It used to add
// the wall-clock delta on top of virtual time, which counted real time twice.
std::uint64_t advance_system_time() {
    virtual_time_us += 1u;
    return virtual_time_us;
}

// Frame pacing: keep virtual time from running ahead of the wall clock.
// Virtual time jumps straight to the next VBlank when every thread is waiting,
// so without this the game runs as fast as the host executes it. Called at each
// VBlank wait with that VBlank's virtual time, so deadlines form an even grid. If the host falls behind by more than kMaxLagUs, re-anchor
// instead of racing to catch up. PSPRECOMP_NO_FRAME_PACING=1 disables it, for
// fast headless runs; PSPRECOMP_PACE_DIAG=1 prints the virtual/wall ratio.
void pace_virtual_time_to_wall_clock(std::uint64_t target_us) {
    static const bool disabled = std::getenv("PSPRECOMP_NO_FRAME_PACING") != nullptr;
    static const bool diag = std::getenv("PSPRECOMP_PACE_DIAG") != nullptr;
    constexpr std::int64_t kMaxLagUs = 100000;
    // Anchor: virtual time anchor_virt was on schedule at wall time anchor_wall;
    // after it, virtual time should advance at `speed` x the wall clock
    // (F1 > Game > Game speed; 1.0 = real time).
    static std::int64_t anchor_virt = 0, anchor_wall = 0;
    static std::uint32_t anchored_speed = 100u;
    static std::uint64_t calls = 0u, diag_virtual = 0u, diag_wall = 0u, slept_us = 0u;
    const auto wall = static_cast<std::int64_t>(guest_time_us());
    const auto virt = static_cast<std::int64_t>(target_us);
    const std::uint32_t speed = std::clamp<std::uint32_t>(game_control().speed_percent.load(), 10u, 1000u);
    const auto reanchor = [&] { anchor_virt = virt; anchor_wall = wall; anchored_speed = speed; };
    if (calls++ == 0u || speed != anchored_speed) reanchor();
    const std::int64_t ahead = anchor_wall + (virt - anchor_virt) * 100 / speed - wall;
    if (disabled || game_control().unlimited) {
        reanchor();  // keep the anchor current so enabling later would not stall.
    } else if (cheats().turbo_enabled && cheats().turbo_held) {
        reanchor();  // turbo: run unpaced, re-anchor so release is smooth
    } else if (ahead > 0) {
        ProfileScope scope(frame_profile.sleep_ns);
        precise_sleep_until(std::chrono::steady_clock::now() + std::chrono::microseconds(ahead));
        slept_us += static_cast<std::uint64_t>(ahead);
    } else if (-ahead > kMaxLagUs) {
        reanchor();  // host too slow (or the game was paused): drop the debt, do not sprint.
    }
    if (diag && calls % 300u == 0u) {
        const std::uint64_t now_wall = guest_time_us();
        const double dv = static_cast<double>(virtual_time_us - diag_virtual) / 1e6;
        const double dw = static_cast<double>(now_wall - diag_wall) / 1e6;
        std::cerr << "[pace] virtual=" << dv << "s wall=" << dw << "s speed=" << (dw > 0.0 ? dv / dw : 0.0)
                  << "x slept=" << static_cast<double>(slept_us) / 1e6 << "s\n";
        diag_virtual = virtual_time_us;
        diag_wall = now_wall;
        slept_us = 0u;
    }
}

std::uint32_t allocate_stack(std::uint32_t size) {
    std::uint32_t aligned = (size + 0xFFu) & ~0xFFu;
    if (aligned < 0x1000u) aligned = 0x1000u;
    for (auto it = thread_table.free_stacks.begin(); it != thread_table.free_stacks.end(); ++it) {
        if (it->second == aligned) {
            const std::uint32_t base = it->first;
            thread_table.free_stacks.erase(it);
            return base;
        }
    }
    if (thread_table.next_stack_top - aligned < partition_table.next_address) {
        std::cerr << "[thread] WARN: stack of " << aligned << " bytes collides with the user arena\n";
    }
    thread_table.next_stack_top -= aligned;
    return thread_table.next_stack_top;  // stack base (bottom).
}

void release_stack(std::uint32_t base, std::uint32_t size) {
    if (size == 0u) return;
    std::uint32_t aligned = (size + 0xFFu) & ~0xFFu;
    if (aligned < 0x1000u) aligned = 0x1000u;
    thread_table.free_stacks.emplace_back(base, aligned);
}

// Free user memory as the guest sees it: the gap between the partition arena
// (growing up) and the thread stacks (growing down). The engine sizes its main
// heap as sceKernelMaxFreeMemSize() - 1 MiB, so a fixed value starves it.
std::uint32_t user_free_memory() {
    return thread_table.next_stack_top > partition_table.next_address
        ? thread_table.next_stack_top - partition_table.next_address : 0u;
}

// Wake any Waiting thread whose virtual-time deadline has passed.
void promote_expired_delays() {
    for (auto &[uid, record] : thread_table.threads) {
        if (record.state == ThreadState::Waiting && record.wake_at_us != 0u &&
            record.wake_at_us <= virtual_time_us) {
            if (record.waiting_on_mutex != 0u) {
                // Timed LockMutex expired: leave the wait queue, report timeout.
                if (auto m = kernel_mutexes.find(record.waiting_on_mutex); m != kernel_mutexes.end())
                    std::erase(m->second.waiters, uid);
                record.waiting_on_mutex = 0u;
                record.context.gpr[2] = kErrorWaitTimeout;
            }
            if (record.timeout_ptr != 0u) {
                if (g_mutex_memory != nullptr) g_mutex_memory->store32(record.timeout_ptr, 0u);
                record.timeout_ptr = 0u;
            }
            record.state = ThreadState::Ready;
            record.wake_at_us = 0u;
            thread_table.ready_queue.push_back(uid);
        }
    }
}

const char *thread_state_name(ThreadState state) {
    switch (state) {
    case ThreadState::Ready: return "Ready";
    case ThreadState::Running: return "Running";
    case ThreadState::Waiting: return "Waiting";
    case ThreadState::Completed: return "Completed";
    }
    return "?";
}

void dump_thread_state() {
    std::cerr << "[thread] === FINAL STATE ===\n";
    for (auto &[uid, rec] : thread_table.threads) {
        std::cerr << "[thread] uid=" << uid
                  << " state=" << thread_state_name(rec.state)
                  << " entry=" << psprecomp::hex32(rec.entry)
                  << " exit=" << rec.exit_status << "\n";
    }
    std::cerr << "[thread] current_uid=" << thread_table.current_uid << "\n";
}

bool activate_next_thread(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx);

// Cooperative yield: park the current thread back on the Ready queue (resuming
// at the exact guest PC) and switch to the next runnable thread. This is the
// Wii "blr yield" analogue — without it, a spinner that never blocks would drain
// the Ready queue and leave every thread stranded in "Running" state.
// Host -> guest calls (spongebob_guest_call.hpp) freeze thread switching.
int g_host_call_depth = 0;  // nested host calls (a trampoline inside a host call)
bool g_host_call_active = false;
bool g_host_call_blocked = false;

void yield_current_thread(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    if (g_host_call_active) return;  // keep running the host call on this thread
    if (auto it = thread_table.threads.find(thread_table.current_uid);
        it != thread_table.threads.end()) {
        // Called from the starvation hook, i.e. at an arbitrary guest point
        // (dispatch/chain boundary), not from an HLE import: ctx.pc is the exact
        // resume point. Resuming at $ra instead forced a premature return from
        // the current function (e.g. Bink's decoder loop, ending in a jump to 0).
        it->second.context = ctx;
        it->second.state = ThreadState::Ready;
        thread_table.ready_queue.push_back(it->second.uid);
    }
    (void)activate_next_thread(rt, ctx);
}

// Priority preemption, as on the PSP kernel: when a Ready thread has a better
// (lower) priority than the running one, it takes the CPU at once instead of
// waiting for the runner to block. Without it the main thread (priority 32)
// starved the audio threads (14-19) while it spun on the system clock in the
// original 38 fps frame cap, leaving a gap in the SAS output almost every
// frame (a third of the audio lost). Called from the starvation hook, i.e. at
// an arbitrary guest point: the preempted thread resumes at ctx.pc, right
// after the preempting one in the queue.
void preempt_for_higher_priority(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    if (g_host_call_active) return;
    const auto current = thread_table.threads.find(thread_table.current_uid);
    if (current == thread_table.threads.end() || current->second.state != ThreadState::Running) return;
    auto &queue = thread_table.ready_queue;
    auto best = queue.end();
    std::uint32_t best_priority = current->second.priority;
    for (auto it = queue.begin(); it != queue.end(); ++it) {
        const auto record = thread_table.threads.find(*it);
        if (record == thread_table.threads.end() || record->second.state != ThreadState::Ready) continue;
        if (record->second.priority < best_priority) {
            best_priority = record->second.priority;
            best = it;
        }
    }
    if (best == queue.end()) return;
    const std::uint32_t next_uid = *best;
    queue.erase(best);
    current->second.context = ctx;
    current->second.state = ThreadState::Ready;
    queue.insert(queue.begin(), {next_uid, current->second.uid});
    (void)activate_next_thread(rt, ctx);
}

// Restore the next Ready thread's full context into `ctx` and switch the
// runtime thread identity. Stops the runtime when no thread is left runnable.
bool activate_next_thread(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    if (g_host_call_active) {
        std::cerr << "[guest-call] ERROR: the called function tried to switch threads at "
                  << psprecomp::hex32(ctx.pc) << "\n";
        g_host_call_blocked = true;
        return false;
    }
    promote_expired_delays();
    // Nothing runnable: jump virtual time straight to the earliest wakeup
    // deadline so a VBlank/delay waiter comes due (mirrors VCS's idle path).
    while (thread_table.ready_queue.empty()) {
        std::uint64_t earliest = ~std::uint64_t{0};
        for (const auto &[uid, record] : thread_table.threads) {
            (void)uid;
            if (record.state == ThreadState::Waiting && record.wake_at_us != 0u &&
                record.wake_at_us < earliest)
                earliest = record.wake_at_us;
        }
        if (earliest == ~std::uint64_t{0}) {
            dump_thread_state();
            std::cerr << "[thread] NO READY THREADS, stopping\n";
            rt.stop("all PSP threads completed");
            return false;
        }
        if (earliest > virtual_time_us) virtual_time_us = earliest;
        promote_expired_delays();
    }
    while (!thread_table.ready_queue.empty()) {
        const std::uint32_t uid = thread_table.ready_queue.front();
        thread_table.ready_queue.erase(thread_table.ready_queue.begin());
        const auto it = thread_table.threads.find(uid);
        if (it == thread_table.threads.end() || it->second.state != ThreadState::Ready) continue;
        ThreadRecord &record = it->second;
        record.state = ThreadState::Running;
        thread_table.current_uid = uid;
        ctx = record.context;
        psprecomp::set_runtime_thread_identity(static_cast<std::int32_t>(uid), record.name);
        if (verbose_log()) {
            std::cerr << "[thread] switch to uid=" << uid
                      << " state=" << thread_state_name(record.state) << "\n";
            std::cerr << "[thread] now running uid=" << thread_table.current_uid
                      << " pc=" << psprecomp::hex32(ctx.pc) << "\n";
        }
        return true;
    }
    dump_thread_state();
    std::cerr << "[thread] NO READY THREADS, stopping\n";
    rt.stop("all PSP threads completed");
    return false;
}

// Wake every thread that was blocked in sceKernelWaitThreadEnd on the just-
// completed thread. These waiters have no wake_at_us deadline, so the idle path
// never promotes them — this is the only thing that can unblock them.
// sceKernelWaitThreadEnd returns the target's exit status in v0.
void wake_thread_end_waiters(psprecomp::Runtime &rt, std::uint32_t completed_uid,
                             std::uint32_t exit_status) {
    for (auto &[uid, rec] : thread_table.threads) {
        if (rec.state == ThreadState::Waiting && rec.waiting_on_thread == completed_uid) {
            rec.state = ThreadState::Ready;
            rec.waiting_on_thread = 0u;
            rec.context.gpr[2] = exit_status;
            thread_table.ready_queue.push_back(uid);
            std::cerr << "[thread] wake uid=" << uid
                      << " (was waiting on " << completed_uid << ")\n";
        }
    }
    (void)rt;
}

void complete_current_thread(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
    const std::uint32_t completed_uid = thread_table.current_uid;
    std::cerr << "[jal0] called from ra=" << psprecomp::hex32(ctx.gpr[31])
              << " current_uid=" << thread_table.current_uid
              << " a0=" << psprecomp::hex32(ctx.gpr[4]) << "\n";
    if (const auto it = thread_table.threads.find(thread_table.current_uid);
        it != thread_table.threads.end()) {
        it->second.state = ThreadState::Completed;
        it->second.exit_status = ctx.gpr[4];  // a0 == exit status.
        std::cerr << "[thread] complete uid=" << thread_table.current_uid
                  << " exit_status=" << ctx.gpr[4] << "\n";
    } else {
        std::cerr << "[thread] WARN: complete for untracked uid=" << thread_table.current_uid << "\n";
    }
    wake_thread_end_waiters(rt, completed_uid, ctx.gpr[4]);
    (void)activate_next_thread(rt, ctx);
}

// Park the current thread until `wake_at_us` of virtual time. Saves the
// suspended context (resuming at $ra, like VCS's make_wait_context) so the
// thread continues after the HLE call once its deadline expires.
void suspend_for_wakeup(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx,
                        std::uint64_t wake_at_us) {
    if (g_host_call_active) {
        // A host call cannot wait: return 0 at once and remember it went wrong.
        g_host_call_blocked = true;
        ctx.pc = ctx.gpr[31];
        ctx.set_gpr(2, 0u);
        return;
    }
    if (const auto it = thread_table.threads.find(thread_table.current_uid);
        it != thread_table.threads.end()) {
        ThreadRecord &record = it->second;
        record.context = ctx;
        record.context.pc = ctx.gpr[31];  // resume after the HLE call.
        record.context.set_gpr(2, 0u);    // return value.
        record.state = ThreadState::Waiting;
        record.wake_at_us = wake_at_us;
    }
    (void)activate_next_thread(rt, ctx);
}

void register_sysmem_hle(psprecomp::Runtime &rt) {
    // 0x91DE343C (unknown) — no-op.
    rt.register_hle("SysMemUserForUser", 0x91DE343Cu,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    // sceKernelSetCompilerVersion — no-op.
    rt.register_hle("SysMemUserForUser", 0xF77D77CBu,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    // sceKernelMaxFreeMemSize / sceKernelTotalFreeMemSize: the real gap
    // between the user arena and the thread stacks (one contiguous block).
    rt.register_hle("SysMemUserForUser", 0xA291F107u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, user_free_memory());
            std::cerr << "[sysmem] MaxFreeMemSize -> " << psprecomp::hex32(user_free_memory()) << "\n";
        });
    rt.register_hle("SysMemUserForUser", 0xF919F628u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, user_free_memory()); });
    // sceKernelAllocPartitionMemory — simple upward arena.
    rt.register_hle("SysMemUserForUser", 0x237DBD4Fu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t size = ctx.gpr[7];  // a3.
            const std::uint32_t aligned = (size + 0xFFu) & ~0xFFu;
            if (aligned == 0u) { ctx.set_gpr(2, 0x800200D9u); return; }
            PartitionBlock block{};
            block.name = ctx.gpr[5] != 0u ? rt.memory().read_c_string(ctx.gpr[5], 128u) : "partition";
            block.address = partition_table.next_address;
            block.size = aligned;
            partition_table.next_address += aligned;
            const std::uint32_t uid = partition_table.next_uid++;
            std::cerr << "[sysmem] alloc \"" << block.name << "\" size=" << psprecomp::hex32(aligned)
                      << " -> " << psprecomp::hex32(block.address) << ".." << psprecomp::hex32(block.address + aligned)
                      << " uid=" << uid << "\n";
            partition_table.blocks[uid] = std::move(block);
            ctx.set_gpr(2, uid);
        });
    // sceKernelGetBlockHeadAddr.
    rt.register_hle("SysMemUserForUser", 0x9D9A5BA1u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto it = partition_table.blocks.find(ctx.gpr[4]);
            ctx.set_gpr(2, it != partition_table.blocks.end() ? it->second.address : 0u);
        });
    // sceKernelFreePartitionMemory.
    rt.register_hle("SysMemUserForUser", 0xB6D61D02u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            partition_table.blocks.erase(ctx.gpr[4]);
            ctx.set_gpr(2, 0u);
        });
    // sceKernelPrintf — minimal: print the format string, ignore varargs.
    rt.register_hle("SysMemUserForUser", 0x13A5ABEFu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            std::cout << rt.memory().read_c_string(ctx.gpr[4], 512u);
            ctx.set_gpr(2, 0u);
        });
}

// sceKernel*Mutex. Semantics follow the PSP kernel (and PPSSPP): FIFO waiters,
// ownership handed to the first waiter on the final unlock, recursion only with
// attr 0x200, and a timed lock returns WAIT_TIMEOUT with *timeout set to 0.
bool try_take_mutex(KernelMutex &m, std::uint32_t uid, std::uint32_t count, std::uint32_t &error) {
    if (m.owner == 0u) {
        m.owner = uid;
        m.count = count;
        return true;
    }
    if (m.owner == uid) {
        if ((m.attr & kMutexAttrRecursive) == 0u) { error = kErrorMutexRecursive; return false; }
        m.count += count;
        return true;
    }
    error = kErrorMutexLocked;
    return false;
}

void hand_off_mutex(KernelMutex &m) {
    m.owner = 0u;
    m.count = 0u;
    while (!m.waiters.empty()) {
        const std::uint32_t uid = m.waiters.front();
        m.waiters.erase(m.waiters.begin());
        const auto it = thread_table.threads.find(uid);
        if (it == thread_table.threads.end() || it->second.state != ThreadState::Waiting) continue;
        ThreadRecord &rec = it->second;
        m.owner = uid;
        m.count = rec.mutex_lock_count;
        rec.waiting_on_mutex = 0u;
        rec.wake_at_us = 0u;
        rec.timeout_ptr = 0u;  // *timeout keeps its value; good enough (time left is unused).
        rec.context.gpr[2] = 0u;
        rec.state = ThreadState::Ready;
        thread_table.ready_queue.push_back(uid);
        return;
    }
}

void register_mutex_hle(psprecomp::Runtime &rt) {
    g_mutex_memory = &rt.memory();
    static const bool diag = std::getenv("PSPRECOMP_MUTEX_DIAG") != nullptr;
    // sceKernelCreateMutex(name, attr, initCount, option).
    rt.register_hle("ThreadManForUser", 0xB7D098C6u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            KernelMutex m{};
            m.name = ctx.gpr[4] != 0u ? rt.memory().read_c_string(ctx.gpr[4], 32u) : "mutex";
            m.attr = ctx.gpr[5];
            const auto init = static_cast<std::int32_t>(ctx.gpr[6]);
            if (init > 0) {
                m.owner = thread_table.current_uid;
                m.count = static_cast<std::uint32_t>(init);
            }
            const std::uint32_t uid = next_mutex_uid++;
            if (diag)
                std::cerr << "[mutex] create \"" << m.name << "\" uid=" << psprecomp::hex32(uid)
                          << " attr=" << psprecomp::hex32(m.attr) << " init=" << init
                          << " thread=" << thread_table.current_uid << "\n";
            kernel_mutexes[uid] = std::move(m);
            ctx.set_gpr(2, uid);
        });
    // sceKernelDeleteMutex: waiters wake with WAIT_DELETE.
    rt.register_hle("ThreadManForUser", 0xF8170FBEu,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto it = kernel_mutexes.find(ctx.gpr[4]);
            if (it == kernel_mutexes.end()) { ctx.set_gpr(2, kErrorUnknownMutex); return; }
            for (const std::uint32_t uid : it->second.waiters) {
                if (auto t = thread_table.threads.find(uid);
                    t != thread_table.threads.end() && t->second.state == ThreadState::Waiting) {
                    t->second.waiting_on_mutex = 0u;
                    t->second.wake_at_us = 0u;
                    t->second.timeout_ptr = 0u;
                    t->second.context.gpr[2] = kErrorWaitDelete;
                    t->second.state = ThreadState::Ready;
                    thread_table.ready_queue.push_back(uid);
                }
            }
            kernel_mutexes.erase(it);
            ctx.set_gpr(2, 0u);
        });
    // sceKernelLockMutex(uid, count, timeout*).
    rt.register_hle("ThreadManForUser", 0xB011B11Fu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto it = kernel_mutexes.find(ctx.gpr[4]);
            if (it == kernel_mutexes.end()) {
                if (diag)
                    std::cerr << "[mutex] lock unknown uid=" << psprecomp::hex32(ctx.gpr[4]) << " thread="
                              << thread_table.current_uid << " ra=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
                ctx.set_gpr(2, kErrorUnknownMutex);
                return;
            }
            const std::uint32_t count = ctx.gpr[5] != 0u ? ctx.gpr[5] : 1u;
            const std::uint32_t timeout_ptr = ctx.gpr[6];
            std::uint32_t error = 0u;
            if (try_take_mutex(it->second, thread_table.current_uid, count, error)) {
                if (diag)
                    std::cerr << "[mutex] lock uid=" << psprecomp::hex32(ctx.gpr[4]) << " thread="
                              << thread_table.current_uid << " ok ra=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
                ctx.set_gpr(2, 0u);
                return;
            }
            if (error != kErrorMutexLocked) { ctx.set_gpr(2, error); return; }
            const std::uint32_t timeout_us = timeout_ptr != 0u ? rt.memory().load32(timeout_ptr) : 0u;
            if (diag)
                std::cerr << "[mutex] lock uid=" << psprecomp::hex32(ctx.gpr[4]) << " thread="
                          << thread_table.current_uid << " blocks (owner=" << it->second.owner
                          << " timeout=" << (timeout_ptr != 0u ? std::to_string(timeout_us) : "inf")
                          << ")\n";
            const auto cur = thread_table.threads.find(thread_table.current_uid);
            if (cur == thread_table.threads.end()) { ctx.set_gpr(2, kErrorMutexLocked); return; }
            ThreadRecord &rec = cur->second;
            rec.context = ctx;
            rec.context.pc = ctx.gpr[31];
            rec.state = ThreadState::Waiting;
            rec.waiting_on_mutex = ctx.gpr[4];
            rec.mutex_lock_count = count;
            rec.timeout_ptr = timeout_ptr;
            // Timed wait: the scheduler's deadline path reports WAIT_TIMEOUT.
            // A zero timeout still yields once (deadline == now).
            rec.wake_at_us = timeout_ptr != 0u ? virtual_time_us + std::max<std::uint32_t>(timeout_us, 1u) : 0u;
            it->second.waiters.push_back(rec.uid);
            (void)activate_next_thread(rt, ctx);
        });
    // sceKernelTryLockMutex(uid, count).
    rt.register_hle("ThreadManForUser", 0x0DDCD2C9u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto it = kernel_mutexes.find(ctx.gpr[4]);
            if (it == kernel_mutexes.end()) { ctx.set_gpr(2, kErrorUnknownMutex); return; }
            std::uint32_t error = 0u;
            const std::uint32_t count = ctx.gpr[5] != 0u ? ctx.gpr[5] : 1u;
            ctx.set_gpr(2, try_take_mutex(it->second, thread_table.current_uid, count, error) ? 0u : error);
        });
    // sceKernelUnlockMutex(uid, count).
    rt.register_hle("ThreadManForUser", 0x6B30100Fu,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto it = kernel_mutexes.find(ctx.gpr[4]);
            if (it == kernel_mutexes.end()) { ctx.set_gpr(2, kErrorUnknownMutex); return; }
            KernelMutex &m = it->second;
            const std::uint32_t count = ctx.gpr[5] != 0u ? ctx.gpr[5] : 1u;
            if (m.owner != thread_table.current_uid || m.count < count) {
                ctx.set_gpr(2, kErrorMutexUnlockUnderflow);
                return;
            }
            m.count -= count;
            if (diag)
                std::cerr << "[mutex] unlock uid=" << psprecomp::hex32(ctx.gpr[4]) << " thread="
                          << thread_table.current_uid << " ra=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
            if (m.count == 0u) {
                hand_off_mutex(m);
                if (diag && m.owner != 0u)
                    std::cerr << "[mutex] unlock uid=" << psprecomp::hex32(ctx.gpr[4])
                              << " hands off to thread " << m.owner << "\n";
            }
            // No preemption: the woken waiter runs at the next blocking point.
            ctx.set_gpr(2, 0u);
        });
}

void register_threadman_hle(psprecomp::Runtime &rt) {
    // sceKernelGetThreadId.
    rt.register_hle("ThreadManForUser", 0x293B45B8u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, thread_table.current_uid);
        });
    // sceKernelCreateThread.
    rt.register_hle("ThreadManForUser", 0x446D8DE6u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t uid = thread_table.next_uid++;
            std::cerr << "[thread] create uid=" << uid
                      << " entry=" << psprecomp::hex32(ctx.gpr[5])
                      << " prio=" << ctx.gpr[6]
                      << " stack=" << ctx.gpr[7] << "\n";
            const std::uint32_t stack_size = ctx.gpr[7];  // a3.
            ThreadRecord record{};
            record.uid = uid;
            record.name = ctx.gpr[4] != 0u ? rt.memory().read_c_string(ctx.gpr[4], 128u) : "unnamed";
            record.entry = ctx.gpr[5];        // a1.
            record.priority = ctx.gpr[6];     // a2.
            record.stack_size = stack_size;
            record.stack_base = allocate_stack(stack_size);
            record.context = psprecomp::AllegrexContext{};
            record.context.gpr[29] = record.stack_base + stack_size;  // sp == top.
            record.context.gpr[28] = ctx.gpr[28];                     // inherit gp.
            // k0 (gpr[26]) is the PSP thread control block. The guest stores its
            // context pointer at [k0 + 4] and reads it back after the first
            // cross-unit call, so give each thread its own 0x100-byte block just
            // below the stack top (mirrors VCS: stack_top - 0x100).
            record.kernel_context = record.stack_base + stack_size - 0x100u;
            record.context.gpr[26] = record.kernel_context;
            rt.memory().store32(record.kernel_context + 0xC0u, uid);
            rt.memory().store32(record.kernel_context + 0xC8u, record.stack_base);
            rt.memory().store32(record.kernel_context + 0xF8u, 0xFFFFFFFFu);
            rt.memory().store32(record.kernel_context + 0xFCu, 0xFFFFFFFFu);
            record.context.pc = record.entry;
            record.state = ThreadState::Ready;
            thread_table.threads[uid] = std::move(record);
            ctx.set_gpr(2, uid);
        });
    // sceKernelStartThread — mark Ready and enqueue (the scheduler switches at
    // the next blocking point, e.g. module_start's ExitThread).
    rt.register_hle("ThreadManForUser", 0xF475845Du,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto it = thread_table.threads.find(ctx.gpr[4]);
            if (it == thread_table.threads.end()) { ctx.set_gpr(2, 0x80020198u); return; }
            std::cerr << "[thread] start uid=" << ctx.gpr[4] << "\n";
            it->second.state = ThreadState::Ready;
            const std::uint32_t arglen = ctx.gpr[5];
            std::uint32_t argp = ctx.gpr[6];
            // Like the real kernel, copy the argument block onto the new
            // thread's stack (below the k0 block) and point a1 at the copy.
            // The caller may pass a pointer into its own stack frame (Bink's
            // sound helper does: StartThread(uid, 4, sp)), which is gone by the
            // time the thread first runs.
            if (argp != 0u && arglen != 0u && arglen <= 0x1000u) {
                const std::uint32_t dst = (it->second.kernel_context - arglen) & ~0xFu;
                for (std::uint32_t i = 0u; i < arglen; ++i)
                    rt.memory().store8(dst + i, rt.memory().load8(argp + i));
                argp = dst;
                it->second.context.gpr[29] = dst;
            }
            it->second.context.gpr[4] = arglen;  // arglen -> thread a0.
            it->second.context.gpr[5] = argp;    // argp   -> thread a1.
            thread_table.ready_queue.push_back(it->second.uid);
            ctx.set_gpr(2, 0u);
        });
    // sceKernelGetSystemTimeLow.
    rt.register_hle("ThreadManForUser", 0x369ED59Du,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(advance_system_time()));
        });
    // sceKernelGetSystemTimeWide.
    rt.register_hle("ThreadManForUser", 0x82BC5777u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint64_t us = advance_system_time();
            ctx.set_gpr(2, static_cast<std::uint32_t>(us & 0xFFFFFFFFu));          // low.
            ctx.set_gpr(3, static_cast<std::uint32_t>((us >> 32u) & 0xFFFFFFFFu)); // high.
        });
    // sceKernelDelayThread / sceKernelDelayThreadCB — mark Waiting and switch.
    const auto delay_thread = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
        // a0 == delay in microseconds.
        suspend_for_wakeup(rt, ctx,
                           virtual_time_us + static_cast<std::uint64_t>(ctx.gpr[4]));
    };
    rt.register_hle("ThreadManForUser", 0xCEADEB47u, delay_thread);
    rt.register_hle("ThreadManForUser", 0x68DA9E36u, delay_thread);
    // sceKernelWaitThreadEnd.
    rt.register_hle("ThreadManForUser", 0x278C0DF5u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t target = ctx.gpr[4];   // uid del thread a esperar.
            if (target == thread_table.current_uid) {
                ctx.set_gpr(2, 0x800201A7u);  // SCE_KERNEL_ERROR_ILLEGAL_THID.
                return;
            }
            const auto target_rec = thread_table.threads.find(target);
            if (target_rec == thread_table.threads.end()) {
                ctx.set_gpr(2, 0x800201A7u);
                return;
            }
            if (target_rec->second.state == ThreadState::Completed) {
                ctx.set_gpr(2, 0u);
                return;
            }
            // Bloqueo real: guardar contexto + uid del target. Sin wake_at_us:
            // es un wait por evento, no por tiempo.
            if (auto current = thread_table.threads.find(thread_table.current_uid);
                current != thread_table.threads.end()) {
                current->second.context = ctx;
                current->second.context.pc = ctx.gpr[31];
                current->second.state = ThreadState::Waiting;
                current->second.waiting_on_thread = target;
            }
            (void)activate_next_thread(rt, ctx);
        });
    // sceKernelExitThread (0xAA73C935) — complete and switch; does not return.
    rt.register_hle("ThreadManForUser", 0xAA73C935u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            std::cerr << "[thread] ExitThread called, uid=" << thread_table.current_uid
                      << " status=" << ctx.gpr[4] << "\n";
            complete_current_thread(rt, ctx);
        });
    // sceKernelExitDeleteThread — complete, remove, and switch.
    rt.register_hle("ThreadManForUser", 0x809CE29Bu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            std::cerr << "[thread] ExitDeleteThread called, uid=" << thread_table.current_uid
                      << " status=" << ctx.gpr[4]
                      << " ra=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
            if (const auto it = thread_table.threads.find(thread_table.current_uid);
                it != thread_table.threads.end()) {
                it->second.state = ThreadState::Completed;
                it->second.exit_status = ctx.gpr[4];
                std::cerr << "[thread] delete uid=" << thread_table.current_uid << "\n";
                release_stack(it->second.stack_base, it->second.stack_size);
                thread_table.threads.erase(it);
            }
            // Deleting must not strand threads blocked in sceKernelWaitThreadEnd
            // on this one (Bink's per-movie helper thread exits this way).
            wake_thread_end_waiters(rt, thread_table.current_uid, ctx.gpr[4]);
            (void)activate_next_thread(rt, ctx);
        });

    // Remaining ThreadManForUser imports reached during boot. UID-producing
    // creators get an incrementing handle the guest can store and later delete;
    // everything else is a no-op success.
    static std::uint32_t next_callback_uid = 1u;
    const auto return_uid = [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
        ctx.set_gpr(2, next_callback_uid++);
    };
    rt.register_hle("ThreadManForUser", 0xE81CAF8Fu, return_uid);  // sceKernelCreateCallback
    rt.register_hle("ThreadManForUser", 0x55C20A00u, return_uid);  // sceKernelCreateEventFlag
    for (const std::uint32_t nid : {0xEDBA5844u, 0x1FB15A32u, 0xEF9E4C70u, 0x402FCF22u,
                                    0x9FA03CD3u}) {
        rt.register_hle("ThreadManForUser", nid,
            [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    }
    register_mutex_hle(rt);

    // FPL (Fixed Pool Library) — Fase B.2. Blocks are 64-byte aligned and carved
    // out of the same upward arena as SysMem (0x09000000+). TryAllocateFpl MUST
    // write the block address into *data (a1): the guest stores it on the stack
    // and dereferences it right after, so leaving it NULL crashes the boot.
    rt.register_hle("ThreadManForUser", 0xC07BB470u,  // sceKernelCreateFpl
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t block_size = (ctx.gpr[7] + 63u) & ~63u;  // a3, 64-byte aligned.
            const std::uint32_t num_blocks = ctx.gpr[8];                  // a4 (t0).
            if (block_size == 0u || num_blocks == 0u) { ctx.set_gpr(2, 0x800200D9u); return; }
            const std::uint32_t base = partition_table.next_address;
            partition_table.next_address += block_size * num_blocks;
            FplPool pool{};
            pool.name = ctx.gpr[4] != 0u ? rt.memory().read_c_string(ctx.gpr[4], 128u) : "fpl";
            pool.block_size = block_size;
            pool.num_blocks = num_blocks;
            pool.base_address = base;
            for (std::uint32_t i = 0u; i < num_blocks; ++i)
                pool.free_list.push_back(base + i * block_size);
            const std::uint32_t uid = next_fpl_uid++;
            fpl_pools[uid] = std::move(pool);
            ctx.set_gpr(2, uid);
        });
    const auto allocate_fpl = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
        const auto it = fpl_pools.find(ctx.gpr[4]);  // a0 = uid.
        if (it == fpl_pools.end()) { ctx.set_gpr(2, 0x80020198u); return; }
        if (it->second.free_list.empty()) { ctx.set_gpr(2, 0x80020190u); return; }
        const std::uint32_t addr = it->second.free_list.back();
        it->second.free_list.pop_back();
        if (ctx.gpr[5] != 0u) rt.memory().store32(ctx.gpr[5], addr);  // *data = addr (a1).
        ctx.set_gpr(2, 0u);
    };
    rt.register_hle("ThreadManForUser", 0x623AE665u, allocate_fpl);  // sceKernelTryAllocateFpl
    // sceKernelAllocateFpl is the blocking variant. The boot only imports the
    // non-blocking TryAllocateFpl, so a plain non-blocking allocation suffices;
    // a proper FPL wait queue (wake on FreeFpl) is deferred.
    rt.register_hle("ThreadManForUser", 0xD979E9BFu, allocate_fpl);
    rt.register_hle("ThreadManForUser", 0xF2574E14u,  // sceKernelFreeFpl
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto it = fpl_pools.find(ctx.gpr[4]);
            if (it == fpl_pools.end()) { ctx.set_gpr(2, 0x80020198u); return; }
            if (ctx.gpr[5] != 0u) it->second.free_list.push_back(ctx.gpr[5]);  // return block.
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("ThreadManForUser", 0xED1410E0u,  // sceKernelDeleteFpl
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            fpl_pools.erase(ctx.gpr[4]);
            ctx.set_gpr(2, 0u);
        });
}

// Diagnostic: write one presented RGBA frame to a PPM when PSPRECOMP_DUMP_FRAME
// is set, so a headless run can be inspected without a display.
void dump_frame_if_requested(std::span<const std::byte> rgba, std::uint32_t width, std::uint32_t height) {
    const char *dir = std::getenv("PSPRECOMP_DUMP_FRAME");
    if (dir == nullptr || dir[0] == '\0') return;
    // PSPRECOMP_DUMP_FRAME_AT=<n,n,...> overrides the default frame numbers.
    static const std::vector<std::uint64_t> targets = [] {
        std::vector<std::uint64_t> list;
        if (const char *at = std::getenv("PSPRECOMP_DUMP_FRAME_AT"); at != nullptr) {
            for (const char *p = at; *p != '\0';) {
                char *end = nullptr;
                const unsigned long long value = std::strtoull(p, &end, 10);
                if (end == p) { ++p; continue; }
                list.push_back(value);
                p = end;
            }
        }
        if (list.empty()) list = {1u, 40u, 80u, 120u, 160u, 190u, 400u, 800u, 1200u, 1600u};
        return list;
    }();
    bool dump = false;
    for (const std::uint64_t target : targets) {
        if (frame_present_count == target) { dump = true; break; }
    }
    if (!dump || rgba.empty() || width == 0u || height == 0u) return;
    const std::string path = std::string(dir) + "/frame_" + std::to_string(frame_present_count) + ".ppm";
    std::ofstream out(path, std::ios::binary);
    if (!out) return;
    out << "P6\n" << width << " " << height << "\n255\n";
    for (std::size_t i = 0u; i < static_cast<std::size_t>(width) * height; ++i) {
        out.put(static_cast<char>(rgba[i * 4u + 0u]));
        out.put(static_cast<char>(rgba[i * 4u + 1u]));
        out.put(static_cast<char>(rgba[i * 4u + 2u]));
    }
    std::cerr << "[dump] frame " << frame_present_count << " -> " << path
              << " (" << width << "x" << height << ")\n";
}

// Present the current display framebuffer to the host window. Prefers the GPU
// backend's readback when it produced a frame; otherwise blits guest VRAM via
// the software path.
void present_display_frame(psprecomp::Runtime &rt) {
    display_window_pump();
    ge_diag_frame_tick();
    if (display_state.frame_buffer == 0u) return;
    frame_profile_tick();
    if (ge_gpu_backend_active()) {
        const std::uint64_t vblank = virtual_time_us / kVblankPeriodUs;
        {
            ProfileScope scope(frame_profile.finish_ns);
            (void)ge_gpu_backend_finish_color_frame(vblank);
        }
        if (ge_gpu_backend_presents_directly()) {
            // The GPU blits the frame to the window; until the GE drew one,
            // guest VRAM goes through the CPU path below.
            if (ge_gpu_backend_had_frame()) {
                ProfileScope scope(frame_profile.present_ns);
                display_window_present_gpu();
                ge_gpu_backend_mark_window_presented();
                return;
            }
        }
        const GeGpuBackendReport report = ge_gpu_backend_report();
        const std::span<const std::byte> rgba = ge_gpu_backend_game_frame_rgba();
        if (!rgba.empty() && report.offscreen_width != 0u && report.offscreen_height != 0u) {
            dump_frame_if_requested(rgba, report.offscreen_width, report.offscreen_height);
            ProfileScope scope(frame_profile.present_ns);
            display_window_present_rgba(rgba, report.offscreen_width, report.offscreen_height);
            ge_gpu_backend_mark_window_presented();
            return;
        }
        if (ge_gpu_backend_had_frame()) {  // nothing new: show the last frame again
            display_window_redraw();
            return;
        }
    }
    display_window_present(rt, display_state.frame_buffer, display_state.buffer_width,
                           display_state.pixel_format, display_state.width, display_state.height);
}

// Schedule one audio buffer on the channel's virtual-time grid and return the
// instant the hardware would start playing it (VCS audio_queue_buffer).
std::uint64_t audio_queue_buffer(AudioChannelState &channel, std::uint32_t frames) {
    const std::uint64_t rate = channel.frequency == 0u ? 44100u : channel.frequency;
    const auto elapsed_us = [&](std::uint64_t sample_frames) {
        return (sample_frames * 1000000ull) / rate;
    };
    std::uint64_t start = channel.busy_until_us;
    if (start < virtual_time_us) start = virtual_time_us;
    channel.busy_until_us = start + elapsed_us(frames);
    channel.queued_frames += frames;
    return start;
}

// Minimal sceAudio (Fase E): reserve + output so the audio worker paces instead
// of spinning, and PCM reaches the host device when PSPRECOMP_AUDIO is set.
void register_audio_hle(psprecomp::Runtime &rt) {
    const auto reserve = [](psprecomp::AllegrexContext &ctx) {
        std::int32_t channel = static_cast<std::int32_t>(ctx.gpr[4]);
        const std::uint32_t sample_count = ctx.gpr[5];
        const std::uint32_t format = ctx.gpr[6];
        if (channel < 0) {
            channel = -1;
            for (std::int32_t candidate = 7; candidate >= 1; --candidate) {
                if (!audio_channels[static_cast<std::size_t>(candidate)].reserved) {
                    channel = candidate; break;
                }
            }
            if (channel < 0) { ctx.set_gpr(2, 0x80260005u); return; }
        }
        if (channel >= 8) { ctx.set_gpr(2, 0x80260003u); return; }
        if (sample_count == 0u || (sample_count & 63u) != 0u || sample_count > 65472u) {
            ctx.set_gpr(2, 0x80260006u); return;
        }
        if (format != 0u && format != 0x10u) { ctx.set_gpr(2, 0x80260007u); return; }
        auto &state = audio_channels[static_cast<std::size_t>(channel)];
        if (state.reserved) { ctx.set_gpr(2, 0x80268002u); return; }
        state = AudioChannelState{};
        state.reserved = true;
        state.sample_count = sample_count;
        state.format = format;
        ctx.set_gpr(2, static_cast<std::uint32_t>(channel));
    };
    rt.register_hle("sceAudio", 0x5EC81C55u,  // sceAudioChReserve
        [reserve](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { reserve(ctx); });

    const auto output = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx, bool blocking) {
        const std::uint32_t channel = ctx.gpr[4];
        const std::uint32_t left = ctx.gpr[5];
        const std::uint32_t right = ctx.gpr[6];
        const std::uint32_t samples = ctx.gpr[7];
        if (channel >= 8u) { ctx.set_gpr(2, 0x80260003u); return; }
        auto &state = audio_channels[channel];
        if (!state.reserved) { ctx.set_gpr(2, 0x80260001u); return; }
        if (left > 0xFFFFu || right > 0xFFFFu) { ctx.set_gpr(2, 0x8026000Bu); return; }
        const std::uint32_t channels = state.format == 0x10u ? 1u : 2u;
        const std::size_t bytes = static_cast<std::size_t>(state.sample_count) * channels * 2u;
        if (samples != 0u && rt.memory().raw_pointer(samples, bytes) == nullptr) {
            ctx.set_gpr(2, 0x800200D3u); return;
        }
        state.left_volume = left;
        state.right_volume = right;
        const std::uint64_t start_us = audio_queue_buffer(state, state.sample_count);
        if (samples != 0u && audio_output_enabled()) {
            std::vector<std::int16_t> pcm(bytes / sizeof(std::int16_t));
            const std::uint8_t *base = rt.memory().raw_pointer(samples, bytes);
            for (std::size_t i = 0u; i < pcm.size(); ++i)
                pcm[i] = static_cast<std::int16_t>(base[i * 2u] | (base[i * 2u + 1u] << 8));
            audio_output_submit(pcm, state.sample_count, channels == 2u, left, right,
                                state.frequency, channel, start_us, virtual_time_us);
        }
        const std::uint64_t wait_us = start_us > virtual_time_us ? start_us - virtual_time_us : 0u;
        if (blocking)
            suspend_for_wakeup(rt, ctx, virtual_time_us + wait_us);
        else
            ctx.set_gpr(2, state.sample_count);
    };
    rt.register_hle("sceAudio", 0x13F592BCu,  // sceAudioOutputPannedBlocking
        [output](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) { output(rt, ctx, true); });
    rt.register_hle("sceAudio", 0x136CAF51u,  // sceAudioOutputBlocking (volume, buffer)
        [output](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t volume = ctx.gpr[5];
            const std::uint32_t buffer = ctx.gpr[6];
            ctx.set_gpr(6, volume);
            ctx.set_gpr(7, buffer);
            output(rt, ctx, true);
        });
    rt.register_hle("sceAudio", 0xE2D56B2Du,  // sceAudioOutput (non-blocking)
        [output](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) { output(rt, ctx, false); });

    // sceAudioOutput2*: the single stereo 44.1 kHz "SRC" output that Bink's
    // audio thread plays movie soundtracks through. They used to be generic
    // return-0 stubs, so movies were silent.
    rt.register_hle("sceAudio", 0x01562BA3u,  // sceAudioOutput2Reserve(sample_count)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t samples = ctx.gpr[4];
            if (samples < 17u || samples > 4111u) { ctx.set_gpr(2, 0x80260006u); return; }
            if (audio_output2_channel.reserved) { ctx.set_gpr(2, 0x80268002u); return; }
            audio_output2_channel = AudioChannelState{};
            audio_output2_channel.reserved = true;
            audio_output2_channel.sample_count = samples;
            audio_output_reset_channel(kOutput2MixerChannel);
            output2_blocks = 0u;
            output2_peak = 0;
            if (std::getenv("PSPRECOMP_AUDIO_DIAG") != nullptr)
                std::cerr << "[audio] output2 reserve samples=" << samples << " t=" << virtual_time_us << "us\n";
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceAudio", 0x43196845u,  // sceAudioOutput2Release
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            if (!audio_output2_channel.reserved) { ctx.set_gpr(2, 0x80268001u); return; }
            audio_output2_channel.reserved = false;
            if (std::getenv("PSPRECOMP_AUDIO_DIAG") != nullptr)
                std::cerr << "[audio] output2 release: blocks=" << output2_blocks
                          << " peak=" << output2_peak << " t=" << virtual_time_us << "us\n";
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceAudio", 0x647CEF33u,  // sceAudioOutput2GetRestSample
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const auto &state = audio_output2_channel;
            if (!state.reserved) { ctx.set_gpr(2, 0x80268001u); return; }
            const std::uint64_t left_us =
                state.busy_until_us > virtual_time_us ? state.busy_until_us - virtual_time_us : 0u;
            ctx.set_gpr(2, static_cast<std::uint32_t>(left_us * state.frequency / 1000000ull));
        });
    rt.register_hle("sceAudio", 0x2D53F36Eu,  // sceAudioOutput2OutputBlocking(volume, buffer)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            auto &state = audio_output2_channel;
            const std::uint32_t volume = ctx.gpr[4];
            const std::uint32_t buffer = ctx.gpr[5];
            if (!state.reserved) { ctx.set_gpr(2, 0x80268001u); return; }
            if (volume > 0xFFFFu) { ctx.set_gpr(2, 0x8026000Bu); return; }
            const std::size_t bytes = static_cast<std::size_t>(state.sample_count) * 4u;
            const std::uint8_t *base = buffer != 0u ? rt.memory().raw_pointer(buffer, bytes) : nullptr;
            if (buffer != 0u && base == nullptr) { ctx.set_gpr(2, 0x800200D3u); return; }
            state.left_volume = state.right_volume = volume;
            const std::uint64_t start_us = audio_queue_buffer(state, state.sample_count);
            if (base != nullptr && audio_output_enabled()) {
                std::vector<std::int16_t> pcm(bytes / sizeof(std::int16_t));
                for (std::size_t i = 0u; i < pcm.size(); ++i) {
                    pcm[i] = static_cast<std::int16_t>(base[i * 2u] | (base[i * 2u + 1u] << 8));
                    output2_peak = std::max<std::int32_t>(output2_peak, std::abs(static_cast<std::int32_t>(pcm[i])));
                }
                ++output2_blocks;
                audio_output_submit(pcm, state.sample_count, true, volume, volume, state.frequency,
                                    kOutput2MixerChannel, start_us, virtual_time_us);
            }
            const std::uint64_t wait_us = start_us > virtual_time_us ? start_us - virtual_time_us : 0u;
            suspend_for_wakeup(rt, ctx, virtual_time_us + wait_us);
        });
}

// PSPRECOMP_OBJECT_DUMP=<vtable>:<size>:<every N frames>[:dir] — phase-2 aid.
// Every N presented frames (the PSPRECOMP_INPUT_SCRIPT clock), find live objects whose first word is <vtable> (heap and
// stacks, [0x08B70000, 0x0A000000)) and write <size> bytes of each to
// <dir>/obj_<addr>_<frame>.bin. Diffing dumps across frames reveals fields
// (position, velocity, state) of an engine class.
// PSPRECOMP_PLAYER_LOG=1: once per second, follow the game-session pointer to
// the player and print its position, yaw and velocity (validates the phase-2
// layout in game/spongebob_player.hpp).
void player_log_tick(psprecomp::Runtime &rt) {
    static const bool enabled = std::getenv("PSPRECOMP_PLAYER_LOG") != nullptr;
    static std::uint64_t last_frame = 0u;
    if (!enabled || frame_present_count < last_frame + 60u) return;
    last_frame = frame_present_count;
    namespace g = spongebob::game;
    const std::uint32_t entity = g::find_player(rt.memory());
    if (entity == 0u) return;
    const auto f = [&](std::uint32_t offset) {
        const std::uint32_t bits = rt.memory().load32(entity + offset);
        float value;
        std::memcpy(&value, &bits, sizeof value);
        return value;
    };
    const std::uint32_t controller = entity + g::player::kController;
    const std::uint32_t progress = rt.memory().load32(g::kPlayerProgressPtr);
    char line[256];
    std::snprintf(line, sizeof line,
                  "[player] frame=%llu ent=0x%08X pos=(%.2f, %.2f, %.2f) yaw=%.2f vel=(%.2f, %.2f, %.2f) "
                  "stick=%.2f state=%u health=%u lives=%u score=%u",
                  static_cast<unsigned long long>(frame_present_count), entity,
                  f(g::player::kPosition), f(g::player::kPosition + 4u), f(g::player::kPosition + 8u),
                  f(g::player::kYaw), f(g::player::kVelocity), f(g::player::kVelocity + 4u),
                  f(g::player::kVelocity + 8u),
                  f(g::player::kController + g::controller::kStickMagnitude),
                  rt.memory().load32(controller + g::controller::kMoveState),
                  rt.memory().load32(controller + g::controller::kHealth),
                  progress != 0u ? rt.memory().load32(progress + g::kProgressLives) : 0u,
                  progress != 0u ? rt.memory().load32(progress + g::kProgressScore) : 0u);
    std::cerr << line << "\n";
    // Projection in use (GE state): near/far can be derived from it.
    const auto &p = last_perspective_projection;
    std::snprintf(line, sizeof line, "[player]   projection m00=%.3f m11=%.3f m22=%.4f m23=%.4f m32=%.4f m33=%.4f",
                  p[0], p[5], p[10], p[11], p[14], p[15]);
    std::cerr << line << "\n";
    // PSPRECOMP_POKE_FLOATS=<addr,addr,...>:<factor>[@<frame>]: experiment, multiply those
    // guest floats once, at the first perspective draw from that presented frame on
    // (to test candidate engine cull/far distances).
    static bool poked = false;
    const char *poke = std::getenv("PSPRECOMP_POKE_FLOATS");
    const char *poke_at = poke != nullptr ? std::strchr(poke, '@') : nullptr;
    if (poke != nullptr && !poked && (poke_at == nullptr || frame_present_count >= std::strtoull(poke_at + 1, nullptr, 10))) {
        poked = true;
        const char *colon = std::strchr(poke, ':');
        const float factor = colon != nullptr ? std::strtof(colon + 1, nullptr) : 8.0f;
        for (const char *q = poke; q != nullptr && *q != '\0' && *q != ':';) {
            char *end = nullptr;
            const std::uint32_t address = static_cast<std::uint32_t>(std::strtoul(q, &end, 0));
            if (end == q) break;
            const std::uint32_t bits = rt.memory().load32(address);
            float v;
            std::memcpy(&v, &bits, 4u);
            v *= factor;
            std::uint32_t out;
            std::memcpy(&out, &v, 4u);
            rt.memory().store32(address, out);
            std::cerr << "[poke] " << psprecomp::hex32(address) << " -> " << v << "\n";
            q = (*end == ',') ? end + 1 : end;
        }
    }
    // PSPRECOMP_FIND_FAR=<frame>: once, from that presented frame on (1 = at once), find guest
    // floats equal to the current near/far planes (where the engine keeps its camera planes / cull distances).
    static const char *find_far = std::getenv("PSPRECOMP_FIND_FAR");
    static bool searched = false;
    if (find_far != nullptr && !searched && p[11] != 0.0f && frame_present_count >= std::strtoull(find_far, nullptr, 10)) {
        searched = true;
        const float near_plane = p[14] / (p[10] - 1.0f), far_plane = p[14] / (p[10] + 1.0f);
        std::cerr << "[find-far] near=" << near_plane << " far=" << far_plane << "\n";
        const std::uint8_t *ram = rt.memory().raw_pointer(0x08804000u, 0x0A000000u - 0x08804000u);
        int hits = 0;
        for (std::uint32_t off = 0u; ram != nullptr && off + 4u <= 0x0A000000u - 0x08804000u && hits < 40; off += 4u) {
            float v;
            std::memcpy(&v, ram + off, 4u);
            if (std::fabs(v - far_plane) < far_plane * 0.02f || std::fabs(v - far_plane * far_plane) < far_plane * far_plane * 0.02f) {
                ++hits;
                std::cerr << "[find-far] " << (std::fabs(v - far_plane) < far_plane * 0.02f ? "far " : "far^2 ")
                          << psprecomp::hex32(0x08804000u + off) << " = " << v << "\n";
            }
        }
    }
}

// PSPRECOMP_PLAYER_RECORD=<file>: append one record per presented frame while a
// player exists: "SBR1" header once, then {u32 frame, u32 buttons, u8 lx, u8 ly,
// u16 0, u32 entity, u8 object[0x928]}. tools/symbolize/player_record.py
// correlates button presses with the fields that change after them.
void player_record_tick(psprecomp::Runtime &rt) {
    static std::FILE *file = [] {
        const char *path = std::getenv("PSPRECOMP_PLAYER_RECORD");
        std::FILE *f = path != nullptr ? std::fopen(path, "wb") : nullptr;
        if (f != nullptr) {
            std::fwrite("SBR1", 1u, 4u, f);
            std::cerr << "[player-record] writing " << path << "\n";
        }
        return f;
    }();
    static std::uint64_t last_frame = ~std::uint64_t{0};
    if (file == nullptr || frame_present_count == last_frame) return;
    last_frame = frame_present_count;
    namespace g = spongebob::game;
    const std::uint32_t entity = g::find_player(rt.memory());
    if (entity == 0u) return;
    const std::uint8_t *object = rt.memory().raw_pointer(entity, g::kSpongeBobEntSize);
    if (object == nullptr) return;
    const std::uint32_t header[4] = {
        static_cast<std::uint32_t>(frame_present_count), last_pad_buttons,
        static_cast<std::uint32_t>(last_pad_lx) | (static_cast<std::uint32_t>(last_pad_ly) << 8u), entity};
    std::fwrite(header, sizeof header, 1u, file);
    std::fwrite(object, 1u, g::kSpongeBobEntSize, file);
    if ((frame_present_count % 60u) == 0u) std::fflush(file);  // Ctrl+C loses at most ~1 s
}

// PSPRECOMP_OBJECT_RECORD=<file>:<vtable>:<size>[:<vtable>:<size>...] records,
// every presented frame, each live object of the given classes:
// "SBO1" once, then {u32 frame, u32 buttons, u32 stick (lx | ly << 8),
// u32 address, u32 vtable, u32 size, u8 object[size]}. Objects are located by
// a RAM scan once per second and re-validated (vtable still there) every frame.
// tools/symbolize/player_record.py reads it (one report per object).
void object_record_tick(psprecomp::Runtime &rt) {
    struct Spec { std::uint32_t vtable, size; };
    static std::vector<Spec> specs;
    static std::FILE *file = [] {
        const char *env = std::getenv("PSPRECOMP_OBJECT_RECORD");
        if (env == nullptr) return static_cast<std::FILE *>(nullptr);
        std::string text(env);
        const std::size_t colon = text.find(':');
        if (colon == std::string::npos) return static_cast<std::FILE *>(nullptr);
        const std::string path = text.substr(0u, colon);
        const char *p = text.c_str() + colon + 1;
        while (*p != '\0') {
            char *end = nullptr;
            Spec spec{static_cast<std::uint32_t>(std::strtoul(p, &end, 0)), 0x400u};
            if (end == p) break;
            if (*end == ':') {
                p = end + 1;
                spec.size = static_cast<std::uint32_t>(std::strtoul(p, &end, 0));
            }
            specs.push_back(spec);
            p = (*end == ':') ? end + 1 : end;
        }
        std::FILE *f = std::fopen(path.c_str(), "wb");
        if (f != nullptr) {
            std::fwrite("SBO1", 1u, 4u, f);
            std::cerr << "[object-record] writing " << path << " (" << specs.size() << " classes)\n";
        }
        return f;
    }();
    static std::uint64_t last_frame = ~std::uint64_t{0};
    static std::vector<std::pair<std::uint32_t, Spec>> live;  // address, class
    if (file == nullptr || frame_present_count == last_frame) return;
    last_frame = frame_present_count;
    constexpr std::uint32_t kScanBegin = 0x08B70000u, kScanEnd = 0x0A000000u;
    if (frame_present_count % 60u == 0u) {
        live.clear();
        const std::uint8_t *ram = rt.memory().raw_pointer(kScanBegin, kScanEnd - kScanBegin);
        for (std::uint32_t off = 0u; ram != nullptr && off + 4u <= kScanEnd - kScanBegin; off += 4u) {
            std::uint32_t word;
            std::memcpy(&word, ram + off, 4u);
            for (const Spec &spec : specs)
                if (word == spec.vtable && off + spec.size <= kScanEnd - kScanBegin)
                    live.emplace_back(kScanBegin + off, spec);
        }
    }
    for (const auto &[address, spec] : live) {
        if (rt.memory().load32(address) != spec.vtable) continue;
        const std::uint8_t *object = rt.memory().raw_pointer(address, spec.size);
        if (object == nullptr) continue;
        const std::uint32_t header[6] = {
            static_cast<std::uint32_t>(frame_present_count), last_pad_buttons,
            static_cast<std::uint32_t>(last_pad_lx) | (static_cast<std::uint32_t>(last_pad_ly) << 8u),
            address, spec.vtable, spec.size};
        std::fwrite(header, sizeof header, 1u, file);
        std::fwrite(object, 1u, spec.size, file);
    }
    if (frame_present_count % 60u == 0u) std::fflush(file);
}

// PSPRECOMP_PUPPET_TEST=1 — co-op groundwork. Takes one hub townsfolk (a
// CStdEnemyEnt driven by CDummyControl, i.e. a character with no brain) and,
// every frame, writes the player's world transform onto it, 30 frames late and
// 1.5 units to the side (+z). If it follows SpongeBob on screen, a remote player can
// be shown the same way. Animation is still the NPC's own.

// Draw distance, part 2: the engine's own view distances. Each is kept at its base * the
// scale; if the game writes a new value (a level load, a camera), that is the new base.
//  - Objects (Rendering.ObjectDistance): the engine stops drawing entities (objects,
//    enemies) beyond two globals that hold the base view distance (85 in the hub). Found
//    with PSPRECOMP_FIND_FAR / PSPRECOMP_POKE_FLOATS and confirmed in level 1 by the player.
//  - Scenery (Rendering.DrawDistance): the far plane of the CPSPViewport (+0x34; near at
//    +0x30) is where the world culls its scene meshes, every frame. The viewport is made
//    once at boot and the engine keeps a pointer to it at 0x08BC573C. The projection the
//    GE gets is built from it only when the viewport is rebuilt (CPSPViewport slot 18), so
//    the far plane of the GE is extended apart, in execute_ge_list.
// Online both come from the host (coop_draw_distance / coop_object_distance): a culled
// entity may update differently.
struct ViewDistance {
    float base{};
    std::uint32_t written{};
    bool known{};
    void keep(psprecomp::Runtime &rt, std::uint32_t address, float scale) {
        const std::uint32_t current = rt.memory().load32(address);
        if (!known || current != written) {
            std::memcpy(&base, &current, sizeof(float));
            known = true;
        }
        const float wanted = base * scale;
        std::uint32_t bits;
        std::memcpy(&bits, &wanted, sizeof bits);
        if (bits != current) rt.memory().store32(address, bits);
        written = bits;
    }
};
ViewDistance g_scenery_distance;
float scenery_base_far() { return g_scenery_distance.known ? g_scenery_distance.base : 0.0f; }
float scenery_written_far() {
    float value = 0.0f;
    if (g_scenery_distance.known) std::memcpy(&value, &g_scenery_distance.written, sizeof value);
    return value;
}
constexpr std::uint32_t kViewportPointer = 0x08BC573Cu, kViewportVtable = 0x08A7B610u, kViewportFar = 0x34u;

void entity_draw_distance_tick(psprecomp::Runtime &rt) {
    static constexpr std::array<std::uint32_t, 2> kEntityCullDistance = {0x08A7D514u, 0x08A7D524u};
    static std::array<ViewDistance, 2> objects{};
    const float objects_scale = static_cast<float>(object_distance_scale());
    for (std::size_t i = 0u; i < kEntityCullDistance.size(); ++i)
        objects[i].keep(rt, kEntityCullDistance[i], objects_scale);
    const std::uint32_t viewport = rt.memory().load32(kViewportPointer);
    if (viewport >= 0x08800000u && viewport < 0x09FFFF00u && rt.memory().load32(viewport) == kViewportVtable)
        g_scenery_distance.keep(rt, viewport + kViewportFar, static_cast<float>(scenery_distance_scale()));
}

// 60 fps (Timing.FrameRate >= 60). The engine caps itself at 38.5 fps:
// CApplication's frame function (0x08804CCC) spins on the system time until
// 26 ms (`sltiu 26` at 0x08804D28 / 0x08804D6C) have passed since the previous
// frame, whose start it keeps in ms (u64) at app+0x640. Ageing that stamp by
// 10 ms turns the cap into 16 ms; from there the VBlank wait at the end of each
// frame paces the game at 59.94 fps. Game logic uses a measured dt
// (session+0x00), so its speed does not change.
constexpr std::uint32_t kApplicationVtable = 0x08A73F00u, kFrameStamp = 0x640u;

// The CApplication (0 before it exists). One object, created at boot: look for
// its vtable pointer. A wrong match is ruled out by the frame stamp, which must
// be within the last second.
std::uint32_t find_application(psprecomp::GuestMemory &mem) {
    static std::uint32_t app = 0u;
    if (app != 0u && mem.load32(app) == kApplicationVtable) return app;
    app = 0u;
    const std::uint64_t now_ms = virtual_time_us / 1000u;
    for (std::uint32_t at = 0x08A60000u; at < 0x09F00000u; at += 4u) {
        if (mem.load32(at) != kApplicationVtable) continue;
        const std::uint64_t stamp = mem.load32(at + kFrameStamp) |
                                    (std::uint64_t{mem.load32(at + kFrameStamp + 4u)} << 32u);
        if (stamp == 0u || stamp > now_ms || now_ms - stamp > 1000u) continue;
        app = at;
        std::cerr << "[app] CApplication at " << psprecomp::hex32(app) << "\n";
        break;
    }
    return app;
}

void frame_rate_tick(psprecomp::Runtime &rt) {
    constexpr std::uint64_t kAgeMs = 26u - 16u;
    // PSPRECOMP_FRAME_RATE=30|60 overrides the setting; "60@<frame>" keeps the
    // original cap until that frame (replay a 38 fps recording, then compare).
    static const char *env = std::getenv("PSPRECOMP_FRAME_RATE");
    static const std::uint64_t from_frame = [] {
        const char *at = env != nullptr ? std::strchr(env, '@') : nullptr;
        return at != nullptr ? std::strtoull(at + 1, nullptr, 10) : 0ull;
    }();
    const int wanted = env != nullptr ? std::atoi(env)
                       : coop_online() ? static_cast<int>(coop_frame_rate())
                                      : static_cast<int>(spongebob_render_configuration().timing.frame_rate);
    if (wanted < 60 || frame_present_count < from_frame) return;
    auto &mem = rt.memory();
    static std::uint64_t aged = ~std::uint64_t{0};
    const std::uint32_t app = find_application(mem);
    if (app == 0u) return;
    const std::uint64_t stamp = mem.load32(app + kFrameStamp) |
                                (std::uint64_t{mem.load32(app + kFrameStamp + 4u)} << 32u);
    if (stamp == aged || stamp < kAgeMs) return;  // already aged this frame
    aged = stamp - kAgeMs;
    mem.store32(app + kFrameStamp, static_cast<std::uint32_t>(aged));
    mem.store32(app + kFrameStamp + 4u, static_cast<std::uint32_t>(aged >> 32u));
}

// Cheats (F1 > Cheats, hotkeys J / Tab / F5 / F7), applied once per frame to
// the live player found through the game session (game/spongebob_player.hpp).
void cheats_tick(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx) {
    namespace g = spongebob::game;
    CheatState &c = cheats();
    auto &mem = rt.memory();
    const std::uint32_t player = g::find_player(mem);
    const bool online = coop_online();
    // PSPRECOMP_CHEAT_EVENT=<frame>:<what>[,...]: press a cheat at that frame
    // (headless runs, online too). what = save, load, p2top1, p1top2, camera,
    // lives=<n>, score=<n>, health, moon (the last two turn on), checkpoint,
    // level=<index in level_list()>.
    static const std::vector<std::pair<std::uint64_t, std::string>> scripted_events = [] {
        std::vector<std::pair<std::uint64_t, std::string>> out;
        const char *text = std::getenv("PSPRECOMP_CHEAT_EVENT");
        std::string all = text != nullptr ? text : "";
        for (std::size_t at = 0u; at < all.size();) {
            const std::size_t end = std::min(all.find(',', at), all.size());
            const std::string item = all.substr(at, end - at);
            if (const std::size_t colon = item.find(':'); colon != std::string::npos)
                out.emplace_back(std::strtoull(item.c_str(), nullptr, 0), item.substr(colon + 1u));
            at = end + 1u;
        }
        return out;
    }();
    for (const auto &[frame, what] : scripted_events) {
        if (frame != frame_present_count) continue;
        if (what == "save") c.save_position_request = true;
        else if (what == "load") c.load_position_request = true;
        else if (what == "p2top1") c.player2_to_player1_request = true;
        else if (what == "p1top2") c.player1_to_player2_request = true;
        else if (what == "camera") c.reset_camera_request = true;
        else if (what == "checkpoint") c.reset_checkpoint_request = true;
        else if (what.rfind("level=", 0u) == 0u) c.load_level_request = std::atoll(what.c_str() + 6u);
        else if (what == "health") c.infinite_health = true;
        else if (what == "moon") c.moon_jump_enabled = true;
        else if (what.rfind("lives=", 0u) == 0u) c.set_lives_request = std::atoll(what.c_str() + 6u);
        else if (what.rfind("score=", 0u) == 0u) c.set_score_request = std::atoll(what.c_str() + 6u);
    }
    // PSPRECOMP_MOON_JUMP=1: on from the start (headless runs).
    static const bool moon_jump_forced = std::getenv("PSPRECOMP_MOON_JUMP") != nullptr;
    if (moon_jump_forced) c.moon_jump_enabled = true;
    const auto f32 = [](std::uint32_t bits) { float f; std::memcpy(&f, &bits, 4u); return f; };
    const auto bits32 = [](float f) { std::uint32_t b; std::memcpy(&b, &f, 4u); return b; };
    if (player != 0u && !online) {
        // PSPRECOMP_CHEAT_TEST=1: scripted check for headless runs (save at frame 2500,
        // load at 2800, moon jump during 2900-2950; with a player 2, player 2 to player 1
        // at frame 1960 and player 1 to player 2 at 1990).
        static const bool scripted = std::getenv("PSPRECOMP_CHEAT_TEST") != nullptr;
        if (scripted) {
            if (frame_present_count == 1960u) c.player2_to_player1_request = true;
            if (frame_present_count == 1990u) c.player1_to_player2_request = true;
            if (const std::uint32_t player2 = puppet_status().entity; player2 != 0u && frame_present_count >= 1950u &&
                                                                        frame_present_count <= 2000u && frame_present_count % 10u == 5u)
                std::cerr << "[cheat-test] frame " << frame_present_count << " p1=("
                          << f32(mem.load32(player + g::player::kPosition)) << ", "
                          << f32(mem.load32(player + g::player::kPosition + 8u)) << ") p2=("
                          << f32(mem.load32(player2 + g::player::kPosition)) << ", "
                          << f32(mem.load32(player2 + g::player::kPosition + 8u)) << ")\n";
            if (frame_present_count == 2500u) c.save_position_request = true;
            if (frame_present_count == 2800u) c.load_position_request = true;
            c.moon_jump_enabled = frame_present_count >= 2900u && frame_present_count <= 2950u;
            // From frame 5100 (after PSPRECOMP_INPUT_REPLAY=hasta_nivel9.bin reaches level 9):
            // movement x2, one-hit kills, lives 42 / score 1234, and a status line every 300 frames.
            if (frame_present_count == 5100u) {
                const char *speed = std::getenv("PSPRECOMP_CHEAT_TEST_SPEED");
                c.move_speed_percent = speed != nullptr ? static_cast<std::uint32_t>(std::atoi(speed)) : 200u;
                c.one_hit_kills = true;
                c.set_lives_request = 42;
                c.set_score_request = 1234;
            }
            if (frame_present_count >= 5100u && frame_present_count % 300u == 0u) {
                const std::uint32_t progress = mem.load32(g::kPlayerProgressPtr);
                std::cerr << "[cheat-test] frame " << frame_present_count << " pos=("
                          << f32(mem.load32(player + g::player::kPosition)) << ", "
                          << f32(mem.load32(player + g::player::kPosition + 8u)) << ")"
                          << " lives=" << (progress ? mem.load32(progress + g::kProgressLives) : 0u)
                          << " score=" << (progress ? mem.load32(progress + g::kProgressScore) : 0u) << " enemies:";
                for (const EnemyRef &e : world_enemies())
                    std::cerr << " " << class_for_vtable(e.control_vtable) << "(hp="
                              << mem.load32(e.control + g::enemy::control::kHealth) << ")";
                std::cerr << "\n";
            }
        }
    }
    // Who sends what. Online each player's cheats come with their controls and
    // touch their own SpongeBob; on one computer the menu's are both players'.
    PlayerCheats sent[2];
    if (online) coop_cheats(sent[0], sent[1]);
    else sent[0] = sent[1] = take_local_cheats();
    if (!online) sent[1].event = CheatEvent::None;  // one request, applied once
    // Photo mode: either player's freeze stops the world, on both computers at once.
    const bool freeze = ((sent[0].flags | sent[1].flags) & kCheatFreeze) != 0u;
    static bool frozen = false;
    if (freeze || frozen) photo_set_world_frozen(rt, freeze, find_application(mem));
    frozen = freeze;
    if (player == 0u) return;  // no level: requests are dropped (the same on both computers)

    const std::uint32_t player2 = puppet_status().entity;
    const bool has_player2 = player2 != 0u && mem.load32(player2) == g::kSpongeBobEntVtable;
    const std::array<std::uint32_t, 2> entity = {player, has_player2 ? player2 : 0u};
    const std::uint32_t progress = mem.load32(g::kPlayerProgressPtr);
    // Writes a position to every copy the engine keeps (entity matrices, position
    // copies, physics body), so physics does not snap it back. Keeps the velocity.
    const auto move_to = [&](std::uint32_t who, const std::array<std::uint32_t, 3> &xyz) {
        for (std::uint32_t i = 0u; i < 3u; ++i) {
            mem.store32(who + g::player::kWorldMatrix + (12u + i) * 4u, xyz[i]);
            mem.store32(who + g::player::kRenderMatrix + (12u + i) * 4u, xyz[i]);
            mem.store32(who + g::player::kPositionCopy + i * 4u, xyz[i]);
            mem.store32(who + g::player::kPreviousPosition + i * 4u, xyz[i]);
        }
        if (const std::uint32_t body = mem.load32(who + g::player::kRigidBody);
            body != 0u && mem.raw_pointer(body, 0x200u) != nullptr)
            for (const std::uint32_t copy : g::rigid_body::kPositionCopies)
                for (std::uint32_t i = 0u; i < 3u; ++i) mem.store32(body + copy + i * 4u, xyz[i]);
    };
    const auto stop = [&](std::uint32_t who) {
        for (std::uint32_t i = 0u; i < 3u; ++i) mem.store32(who + g::player::kVelocity + i * 4u, 0u);
    };
    const auto next_to = [&](std::uint32_t who) {
        return std::array<std::uint32_t, 3>{bits32(f32(mem.load32(who + g::player::kPosition)) + 1.0f),
                                            bits32(f32(mem.load32(who + g::player::kPosition + 4u)) + 0.2f),
                                            mem.load32(who + g::player::kPosition + 8u)};
    };

    // Each player's own SpongeBob: health, moon jump, speed, saved position.
    struct Saved {
        std::array<std::uint32_t, 16> matrix{};
        std::uint32_t yaw{};
        bool valid{};
    };
    static std::array<Saved, 2> saved{};
    static std::array<std::uint32_t, 2> last_entity{};
    static std::array<float, 2> last_x{}, last_z{};
    for (std::uint32_t who = 0u; who < 2u; ++who) {
        const std::uint32_t e = entity[who];
        if (e == 0u) {
            last_entity[who] = 0u;
            continue;
        }
        const PlayerCheats &mine = sent[who];
        const std::uint32_t controller = e + g::player::kController;
        if (mine.flags & kCheatInfiniteHealth) mem.store32(controller + g::controller::kHealth, 4u);
        // Moon jump: infinite jumps, as in Ship of Harkinian or Banjo's Lighthouse.
        // The controller allows one double jump per jump and marks it used in its
        // flags; clearing that mark every frame lets jump work again in mid-air,
        // with the game's own jump (animation, sound, height).
        if (mine.flags & kCheatMoonJump) {
            const std::uint32_t flags = controller + g::controller::kFlags;
            mem.store32(flags, mem.load32(flags) & ~g::controller::kFlagDoubleJumpUsed);
        }
        // Movement speed: the run speed comes from a constant shared with other code
        // (controller kMaxSpeed is rewritten every frame), so instead add (k - 1) x the
        // horizontal distance the game itself moved the player since the last tick.
        // Self-consistent at any frame rate; large jumps (teleports, level loads) are skipped.
        const float x = f32(mem.load32(e + g::player::kPosition));
        const float z = f32(mem.load32(e + g::player::kPosition + 8u));
        const float k = static_cast<float>(mine.speed_percent) / 100.0f;
        float new_x = x, new_z = z;
        if (last_entity[who] == e && k != 1.0f) {
            const float dx = x - last_x[who], dz = z - last_z[who];
            if (dx * dx + dz * dz < 1.0f) {
                new_x = x + dx * (k - 1.0f);
                new_z = z + dz * (k - 1.0f);
                move_to(e, {bits32(new_x), mem.load32(e + g::player::kPosition + 4u), bits32(new_z)});
            }
        }
        last_entity[who] = e;
        last_x[who] = new_x;
        last_z[who] = new_z;
        // Save / load position (and facing).
        Saved &slot = saved[who];
        if (mine.event == CheatEvent::SavePosition) {
            for (std::uint32_t i = 0u; i < 16u; ++i) slot.matrix[i] = mem.load32(e + g::player::kWorldMatrix + i * 4u);
            slot.yaw = mem.load32(e + g::player::kYaw);
            slot.valid = true;
            if (!online || who == (coop_status().role == CoopRole::Host ? 0u : 1u)) c.position_saved = true;  // ours
            std::cerr << "[cheats] player " << who + 1u << ": position saved\n";
        } else if (mine.event == CheatEvent::LoadPosition && slot.valid) {
            for (std::uint32_t i = 0u; i < 12u; ++i) {
                mem.store32(e + g::player::kWorldMatrix + i * 4u, slot.matrix[i]);
                mem.store32(e + g::player::kRenderMatrix + i * 4u, slot.matrix[i]);
            }
            move_to(e, {slot.matrix[12], slot.matrix[13], slot.matrix[14]});
            stop(e);
            mem.store32(e + g::player::kYaw, slot.yaw);
            mem.store32(controller + g::controller::kYaw, slot.yaw);
            mem.store32(controller + g::controller::kWantedYaw, slot.yaw);
            last_entity[who] = 0u;
            std::cerr << "[cheats] player " << who + 1u << ": position loaded\n";
        }
    }

    difficulty_tick(mem, entity, progress, online);
    speedrun_tick(mem);
    achievements_tick(mem, entity, progress);
    gamepad_tick(mem, entity);

    // The whole game: lives, enemies, the camera, one player to the other.
    const bool infinite_lives = ((sent[0].flags | sent[1].flags) & kCheatInfiniteLives) != 0u;
    if (infinite_lives && progress != 0u && mem.load32(progress + g::kProgressLives) < 9u)
        mem.store32(progress + g::kProgressLives, 9u);
    // One-hit kills: real enemies (not the hub's townsfolk) stay at 1 health,
    // so the next hit (2 -> 1 normally) defeats them.
    if (((sent[0].flags | sent[1].flags) & kCheatOneHitKills) != 0u) {
        for (const EnemyRef &enemy : world_enemies()) {
            if (enemy.npc) continue;
            const std::uint32_t health = mem.load32(enemy.control + g::enemy::control::kHealth);
            if (health > 1u && health < 100u) mem.store32(enemy.control + g::enemy::control::kHealth, 1u);
        }
    }
    for (const PlayerCheats &mine : sent) {
        switch (mine.event) {
        case CheatEvent::SetLives:  // clamped like SetLives / SetScore in the game
            if (progress != 0u) mem.store32(progress + g::kProgressLives, std::min(mine.value, 99u));
            break;
        case CheatEvent::SetScore:
            if (progress != 0u) mem.store32(progress + g::kProgressScore, std::min(mine.value, 999999u));
            break;
        case CheatEvent::Player2ToPlayer1:  // F8
            if (has_player2) {
                const std::array<std::uint32_t, 3> at = next_to(player);
                const float xyz[3] = {f32(at[0]), f32(at[1]), f32(at[2])};
                set_entity_position(mem, player2, xyz);
                last_entity[1] = 0u;
                std::cerr << "[cheats] player 2 to player 1\n";
            }
            break;
        case CheatEvent::Player1ToPlayer2:  // F9
            if (has_player2) {
                move_to(player, next_to(player2));
                stop(player);
                last_entity[0] = 0u;
                std::cerr << "[cheats] player 1 to player 2\n";
            }
            break;
        case CheatEvent::ResetCamera:  // F10
            shared_world_reset_camera();
            break;
        case CheatEvent::ResetCheckpoint:  // F3
            level_reset_checkpoint(mem);
            break;
        case CheatEvent::LoadLevel:  // F1 > Game > Level select (the mini games: not in co-op)
            if (const auto levels = level_list(); mine.value < levels.size() && levels[mine.value].number == kMiniGames &&
                                                  coop_status().phase == CoopPhase::Playing)
                std::cerr << "[level] the mini games are not available in co-op\n";
            else
                level_load(rt, ctx, mine.value);
            break;
        default:
            break;
        }
    }
    // Developer > Player / Entities: teleport player 1 (this computer only).
    if (c.teleport_request.exchange(false) && !online) {
        move_to(player, {c.teleport_x.load(), c.teleport_y.load(), c.teleport_z.load()});
        stop(player);
        last_entity[0] = 0u;
    }
}

void object_dump_tick(psprecomp::Runtime &rt) {
    static const struct Config {
        std::uint32_t vtable{}, size{}, every{};
        std::string dir;
    } config = [] {
        Config c;
        const char *env = std::getenv("PSPRECOMP_OBJECT_DUMP");
        if (env == nullptr) return c;
        char *end = nullptr;
        c.vtable = static_cast<std::uint32_t>(std::strtoul(env, &end, 0));
        if (end != nullptr && *end == ':') c.size = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 0));
        if (end != nullptr && *end == ':') c.every = static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 0));
        c.dir = (end != nullptr && *end == ':') ? std::string(end + 1) : std::string(".");
        if (c.size == 0u) c.size = 0x400u;
        if (c.every == 0u) c.every = 60u;
        return c;
    }();
    static std::uint64_t last_frame = ~std::uint64_t{0};
    if (config.vtable == 0u || frame_present_count % config.every != 0u ||
        frame_present_count == last_frame) return;
    last_frame = frame_present_count;
    constexpr std::uint32_t kScanBegin = 0x08B70000u, kScanEnd = 0x0A000000u;
    const std::uint8_t *ram = rt.memory().raw_pointer(kScanBegin, kScanEnd - kScanBegin);
    if (ram == nullptr) return;
    for (std::uint32_t off = 0u; off + config.size <= kScanEnd - kScanBegin; off += 4u) {
        std::uint32_t word;
        std::memcpy(&word, ram + off, 4u);
        if (word != config.vtable) continue;
        const std::string path = config.dir + "/obj_" + psprecomp::hex32(kScanBegin + off) + "_" +
                                 std::to_string(frame_present_count) + ".bin";
        if (std::FILE *f = std::fopen(path.c_str(), "wb")) {
            std::fwrite(ram + off, 1u, config.size, f);
            std::fclose(f);
        }
    }
}

void register_display_hle(psprecomp::Runtime &rt) {
    // sceDisplayWaitVblank* — park the caller until the next virtual VBlank.
    const auto wait_vblank = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
        ++vblank_wait_count;
        // Closing the window ends the run cleanly (files flushed, audio closed).
        if (display_window_closed()) {
            rt.stop("window closed");
            return;
        }
        if (coop_restart_requested()) {
            rt.stop("starting over");
            return;
        }
        // F1 > Game: park here while paused (the window keeps showing the last
        // frame and the menu). Virtual time does not move, so the game is frozen;
        // the pacer re-anchors afterwards.
        // PSPRECOMP_PAUSE_TEST=1: scripted check for headless runs: pause at VBlank wait
        // 100, request 5 single-frame advances, then resume after ~1 s of wall time.
        static const bool pause_test = std::getenv("PSPRECOMP_PAUSE_TEST") != nullptr;
        if (pause_test && vblank_wait_count == 100u) {
            game_control().paused = true;
            game_control().advance_frames = 5u;
            std::cerr << "[pause-test] paused at vblank wait " << vblank_wait_count
                      << " virtual=" << virtual_time_us << "\n";
        }
        int pause_test_ticks = 0;
        while (!coop_online() && !coop_restart_requested() && game_should_pause()) {
            if (pause_test && ++pause_test_ticks == 60) {
                std::cerr << "[pause-test] resumed at vblank wait " << vblank_wait_count
                          << " virtual=" << virtual_time_us << "\n";
                game_control().paused = false;
            }
            display_window_redraw();
            if (display_window_closed()) {
                rt.stop("window closed");
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(16));
        }
        world_tick(rt, frame_present_count);
        object_dump_tick(rt);
        coop_tick(rt, frame_present_count);
        discord_tick(rt, frame_present_count);
        cheats_tick(rt, ctx);  // online: both players' cheats, from their controls
        adhoc_tick(rt, ctx);   // the mini games' wireless
        entity_draw_distance_tick(rt);
        frame_rate_tick(rt);
        player_log_tick(rt);
        player_record_tick(rt);
        object_record_tick(rt);
        puppet_tick(rt, ctx, coop_wants_player2(frame_present_count), coop_puppet_target());
        {
            // PSPRECOMP_FLY=<frame>: start flying there (headless runs).
            static const std::uint64_t fly_from = [] {
                const char *text = std::getenv("PSPRECOMP_FLY");
                return text != nullptr ? std::strtoull(text, nullptr, 0) : 0ull;
            }();
            if (fly_from != 0u && frame_present_count == fly_from) cheats().fly = true;
            static std::uint64_t last_tick_us = virtual_time_us;
            const float dt = std::min(static_cast<float>(virtual_time_us - last_tick_us) * 1e-6f, 0.1f);
            last_tick_us = virtual_time_us;
            fly_tick(rt.memory(), last_pad_buttons, last_pad_lx, last_pad_ly, dt);
            photo_tick();
        }
        appearance_tick(rt.memory(), game::find_player(rt.memory()), puppet_status().entity);
        shared_world_tick(rt, puppet_status().entity, coop_split_screen(), coop_own_view());
        ge_gpu_backend_set_split_view(shared_world_split_view(), coop_own_view());
        if (coop_status().phase == CoopPhase::Playing && frame_present_count % (std::getenv("PSPRECOMP_PLAYER_LOG") != nullptr ? 30u : 300u) == 0u) {
            const SharedWorldStatus &shared = shared_world_status();
            std::cerr << "[coop] frame " << frame_present_count << " level=" << world_level_name() << " p2="
                      << psprecomp::hex32(puppet_status().entity) << " dist=" << puppet_status().distance
                      << " updates=" << puppet_status().updates<< " returns=" << puppet_status().teleports << " p2-updates=" << shared.swapped_updates
                      << " camera=" << shared.camera_updates;
            if (const std::uint32_t p2 = puppet_status().entity; p2 != 0u) {
                const auto f = [&](std::uint32_t at) { return std::bit_cast<float>(rt.memory().load32(p2 + at)); };
                std::cerr << " pos=(" << f(0x54u) << ", " << f(0x58u) << ", " << f(0x5Cu) << ") state="
                          << rt.memory().load32(p2 + game::player::kController + game::controller::kMoveState)
                          << " hits=" << puppet_status().hits << " knockouts=" << puppet_status().knockouts
                          << " stick=" << f(game::player::kController + game::controller::kStickMagnitude)
                          << " action=" << rt.memory().load32(p2 + game::player::kController + game::controller::kAction);
            }
            std::cerr << "\n";
        }
        if (vblank_wait_count % 100u == 0u) {
            std::cerr << "[display] wait_vblank count=" << vblank_wait_count
                      << " pc=" << psprecomp::hex32(ctx.gpr[31]) << "\n";
        }
        // Wait for this VBlank on the wall clock and only then present, so frames
        // reach the window evenly spaced however long each one took to produce.
        const std::uint64_t next_vblank = (virtual_time_us / kVblankPeriodUs + 1u) * kVblankPeriodUs;
        pace_virtual_time_to_wall_clock(next_vblank);
        spongebob_profile_tick(rt);
        suspend_for_wakeup(rt, ctx, next_vblank);
    };

    rt.register_hle("sceDisplay", 0x0E20F177u,  // sceDisplaySetMode
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            display_state.mode = ctx.gpr[4];
            display_state.width = ctx.gpr[5];
            display_state.height = ctx.gpr[6];
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceDisplay", 0xDEA197D4u,  // sceDisplayGetMode
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (ctx.gpr[4] != 0u) rt.memory().store32(ctx.gpr[4], display_state.mode);
            if (ctx.gpr[5] != 0u) rt.memory().store32(ctx.gpr[5], display_state.width);
            if (ctx.gpr[6] != 0u) rt.memory().store32(ctx.gpr[6], display_state.height);
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceDisplay", 0x289D82FEu,  // sceDisplaySetFrameBuf
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t framebuf = ctx.gpr[4];
            display_state.frame_buffer = framebuf;
            display_state.buffer_width = ctx.gpr[5];
            display_state.pixel_format = ctx.gpr[6];
            if (!has_last_frame_buffer || framebuf != last_frame_buffer) {
                if (has_last_frame_buffer) ++frame_present_count;  // a new buffer was presented
                last_frame_buffer = framebuf;
                has_last_frame_buffer = true;
            }
            ge_gpu_backend_set_display_framebuffer(framebuf, display_state.width, display_state.height);
            if (verbose_log())
                std::cerr << "[display] framebuf=" << psprecomp::hex32(framebuf)
                          << " width=" << ctx.gpr[5]
                          << " height=" << display_state.height << "\n";
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceDisplay", 0xEEDA2E54u,  // sceDisplayGetFrameBuf
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (ctx.gpr[4] != 0u) rt.memory().store32(ctx.gpr[4], display_state.frame_buffer);
            if (ctx.gpr[5] != 0u) rt.memory().store32(ctx.gpr[5], display_state.buffer_width);
            if (ctx.gpr[6] != 0u) rt.memory().store32(ctx.gpr[6], display_state.pixel_format);
            ctx.set_gpr(2, 0u);
        });
    rt.register_hle("sceDisplay", 0x984C27E7u, wait_vblank);  // sceDisplayWaitVblankStart
    rt.register_hle("sceDisplay", 0x46F186C3u, wait_vblank);  // sceDisplayWaitVblankStartCB
    rt.register_hle("sceDisplay", 0x36CDFADEu, wait_vblank);  // sceDisplayWaitVblank
    rt.register_hle("sceDisplay", 0x8EB9EC49u, wait_vblank);  // sceDisplayWaitVblankCB
    rt.register_hle("sceDisplay", 0x9C6EAAD7u,  // sceDisplayGetVcount
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(virtual_time_us / kVblankPeriodUs));
        });
}

// TAREA 4 diagnostics: log the first entry to the three hot main-loop PCs so we
// can see which generated unit (or import stub) each one belongs to.
void log_main_loop_entries(psprecomp::Runtime &, psprecomp::AllegrexContext &,
                           std::uint32_t dispatch_pc, std::int32_t) {
    struct Watch { std::uint32_t pc; const char *name; };
    static const Watch kWatch[] = {
        {0x08971930u, "recomp_unit_0011"},
        {0x08A2C448u, "import_29 (sceSasCore::0xA3589D81)"},
        {0x08A08EBCu, "recomp_unit_0016"},
    };
    static bool reported[3] = {false, false, false};
    for (std::size_t i = 0u; i < 3u; ++i) {
        if (dispatch_pc == kWatch[i].pc && !reported[i]) {
            reported[i] = true;
            std::cerr << "[mainloop] enter pc=" << psprecomp::hex32(dispatch_pc)
                      << " unit=" << kWatch[i].name << "\n";
            break;
        }
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Engine debug log (opt-in with PSPRECOMP_GAME_LOG=1).
//
// The Whiptail engine's debug printf is sub_089C9E34(fmt, ...): it vsprintf's
// into a stack buffer and hands it to sub_089C9D14(channel, message), which
// filters by channel (off in retail) and forwards to libc printf. The messages
// name engine classes (CPSPSystem, CWFileMgr, ...) and report failures such as
// missing resources. The sink cannot be hooked (its caller reaches it through
// an intra-unit goto), so replace the printf entry and format it here. Callers
// inside the same generated unit still bypass the hook.
// ---------------------------------------------------------------------------
std::string format_guest_printf(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &ctx) {
    // Allegrex EABI-style varargs: fmt in a0, integer args in a1-a3, t0-t3.
    static constexpr int kArgRegs[] = {5, 6, 7, 8, 9, 10, 11};
    std::size_t next_arg = 0u;
    const auto arg = [&]() -> std::uint32_t {
        return next_arg < std::size(kArgRegs) ? ctx.gpr[kArgRegs[next_arg++]] : 0u;
    };
    std::string fmt;
    try { fmt = rt.memory().read_c_string(ctx.gpr[4], 1024u); } catch (...) { return {}; }
    std::string out;
    for (std::size_t i = 0u; i < fmt.size(); ++i) {
        if (fmt[i] != '%') { out += fmt[i]; continue; }
        std::size_t j = i + 1u;
        while (j < fmt.size() && std::strchr("-+ #0123456789.lhz", fmt[j]) != nullptr) ++j;
        if (j >= fmt.size()) break;
        const std::string spec = fmt.substr(i, j - i);  // flags/width without length mods.
        std::string clean;
        for (char c : spec) if (c != 'l' && c != 'h' && c != 'z') clean += c;
        char buffer[512];
        switch (fmt[j]) {
        case '%': out += '%'; break;
        case 's': {
            std::string text;
            const std::uint32_t address = arg();
            try { text = address != 0u ? rt.memory().read_c_string(address, 256u) : "(null)"; } catch (...) { text = "(bad)"; }
            std::snprintf(buffer, sizeof buffer, (clean + 's').c_str(), text.c_str());
            out += buffer;
            break;
        }
        case 'd': case 'i':
            std::snprintf(buffer, sizeof buffer, (clean + 'd').c_str(), static_cast<int>(arg()));
            out += buffer;
            break;
        case 'u': case 'x': case 'X': case 'o': case 'c':
            std::snprintf(buffer, sizeof buffer, (clean + fmt[j]).c_str(), static_cast<unsigned>(arg()));
            out += buffer;
            break;
        case 'p':
            out += psprecomp::hex32(arg());
            break;
        default:  // floats etc. are not decoded; show the raw word.
            out += "<" + spec + fmt[j] + ":" + psprecomp::hex32(arg()) + ">";
            break;
        }
        i = j;
    }
    while (!out.empty() && (out.back() == '\n' || out.back() == '\r')) out.pop_back();
    return out;
}

void register_game_log(psprecomp::Runtime &rt) {
    // PSPRECOMP_GAME_LOG prints to stderr; Diagnostics.CaptureGameLog (F1 >
    // Developer > Game log) only fills the menu console.
    static const bool print = std::getenv("PSPRECOMP_GAME_LOG") != nullptr;
    if (coop_online()) return;  // the hook changes the game's timing
    if (!print && !spongebob_render_configuration().diagnostics.capture_game_log) return;
    world_log_set_capturing(true);
    rt.register_function(0x089C9E34u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::string caller = symbol_for(ctx.gpr[31]);
            std::string line = format_guest_printf(rt, ctx);
            // Messages often start with "\n" to separate blocks; one line each here.
            line.erase(0u, line.find_first_not_of("\r\n"));
            if (line.empty()) { ctx.pc = ctx.gpr[31]; return; }
            if (!caller.empty()) line += "  (" + caller + ")";
            if (print) std::cerr << "[game] " << line << "\n";
            if (line.find("Post AllAssetClear") != std::string::npos) world_dump_heap_blocks(rt.memory(), "after AllAssetClear");
            world_log_line("[" + std::to_string(frame_present_count) + "] " + std::move(line));
            ctx.pc = ctx.gpr[31];
        },
        "game_debug_printf");
}

// --- host -> guest calls ------------------------------------------------------
// Return sentinel: below the module, never registered, so a `jr $ra` to it
// leaves the generated code and ends the loop.
constexpr std::uint32_t kHostCallReturn = 0x08800010u;
constexpr std::uint32_t kHostCallStackGap = 0x1000u;  // scratch area + safety below the caller's frame

std::uint32_t host_call_scratch(const psprecomp::AllegrexContext &caller, std::uint32_t offset) {
    return ((caller.gpr[29] - kHostCallStackGap) & ~0xFu) + 0x10u + offset;
}

bool host_call_active() noexcept { return g_host_call_active; }

namespace {
// Runs ctx from ctx.pc until it returns to the sentinel. Nested calls are fine:
// each level waits for its own return (the sentinel is reached innermost first).
bool run_until_return(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx, std::uint64_t &steps) {
    const std::uint32_t uid = thread_table.current_uid;
    ++g_host_call_depth;
    g_host_call_active = true;
    if (g_host_call_depth == 1) g_host_call_blocked = false;
    constexpr std::uint64_t kMaxSteps = 20'000'000u;
    while (ctx.pc != kHostCallReturn && steps < kMaxSteps && !g_host_call_blocked && !rt.stopped()) {
        if (!rt.invoke_isolated_aot(ctx.pc, ctx)) {
            std::cerr << "[guest-call] no code at " << psprecomp::hex32(ctx.pc) << "\n";
            break;
        }
        ++steps;
    }
    --g_host_call_depth;
    g_host_call_active = g_host_call_depth > 0;
    return ctx.pc == kHostCallReturn && !g_host_call_blocked && thread_table.current_uid == uid;
}
}  // namespace

GuestCallResult host_call_guest(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller,
                                std::uint32_t function, std::initializer_list<std::uint32_t> args) {
    GuestCallResult result;
    psprecomp::AllegrexContext ctx = caller;
    // New frame below the scratch area (which sits between it and the caller's frame).
    ctx.gpr[29] = ((caller.gpr[29] - kHostCallStackGap) & ~0xFu) - 0x40u;
    ctx.gpr[31] = kHostCallReturn;
    static constexpr int kArgRegs[] = {4, 5, 6, 7, 8, 9, 10, 11};
    std::size_t index = 0u;
    for (const std::uint32_t value : args)
        if (index < std::size(kArgRegs)) ctx.gpr[kArgRegs[index++]] = value;
    ctx.pc = function;
    result.ok = run_until_return(rt, ctx, result.steps);
    result.v0 = ctx.gpr[2];
    if (!result.ok)
        std::cerr << "[guest-call] " << psprecomp::hex32(function) << " failed after " << result.steps
                  << " steps (pc=" << psprecomp::hex32(ctx.pc) << (g_host_call_blocked ? ", tried to block" : "")
                  << ")\n";
    return result;
}

bool host_call_guest_ctx(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx, std::uint32_t function) {
    const std::uint32_t return_address = ctx.gpr[31];
    ctx.gpr[31] = kHostCallReturn;
    ctx.pc = function;
    std::uint64_t steps = 0u;
    const bool ok = run_until_return(rt, ctx, steps);
    ctx.gpr[31] = return_address;
    ctx.pc = return_address;
    if (!ok)
        std::cerr << "[guest-call] trampoline to " << psprecomp::hex32(function) << " failed after " << steps
                  << " steps\n";
    return ok;
}

void frame_stats_set_live(bool live) { frame_stats_live = live; }

FrameStats frame_stats() {
    FrameStats stats = last_frame_stats;
    stats.frames_presented = frame_present_count;
    stats.vblank_waits = vblank_wait_count;
    stats.virtual_time_us = virtual_time_us;
    return stats;
}

void install_spongebob_profile(psprecomp::Runtime &rt) {
    install_symbols(rt);  // phase-2 names in crash dumps, traces and the game log.
    coop_start_from_environment();  // PSPRECOMP_COOP=host|join:<addr>|local
    shared_world_install(rt);  // co-op trampolines
    photo_install(rt);         // photo mode: the frame-time trampoline
    // Registrar module_start como uid 1 (por si acaso).  En el PSP real el
    // module_start es un thread del kernel; aquí no estaba en la tabla, así que
    // su `jal 0x00000000` no encontraba el uid y hacía un switch sin completar.
    {
        ThreadRecord main;
        main.uid = 1u;
        main.entry = 0x08804124u;
        main.stack_base = 0x09FFFF00u;   // mismo que k0/sp del main.
        main.stack_size = 0u;
        main.state = ThreadState::Running;
        main.name = "module_start";
        thread_table.threads[1u] = main;
    }

    register_sas_hle(rt);        // sceSasCore (27) — full software implementation.
    register_ge_hle(rt);         // sceGe_user (14).
    register_atrac3_stubs(rt);   // sceAtrac3plus (8) — stubs.
    register_sysmem_hle(rt);     // SysMemUserForUser (8) — Fase A.
    register_threadman_hle(rt);  // ThreadManForUser (9) — Fase A.
    register_display_hle(rt);    // sceDisplay (8) — Fase B (VBlank + framebuffer).
    register_other_stubs(rt);    // everything else (IoFileMgrForUser, ...).
    register_audio_hle(rt);      // sceAudio (reserve + output + pacing) — Fase E.

    savedata_install(rt);        // Memory Stick: save data, presence, folders.
    adhoc_install(rt);           // ad hoc wireless and the message box (the mini games' Host / Join).

    register_game_log(rt);      // PSPRECOMP_GAME_LOG: print the engine's debug messages.

    // PSP kernel syscall dispatch: a `jal 0x00000000` (the thread-return
    // syscall, syscall 0) jumps to guest address 0. Map it to the thread
    // completion handler so the module_start thread can hand off to the worker
    // thread it created via sceKernelStartThread (mirrors the VCS profile's
    // `vcs_module_thread_return` registered at the same address).
    rt.register_function(0x00000000u, &complete_current_thread, "psp_thread_return");

    // Fase B: execution-driven virtual time. The starvation hook advances the
    // clock every N dispatches and promotes expired VBlank/delay waiters; the
    // scheduler idle path (activate_next_thread) jumps straight to the next
    // wakeup deadline when nothing is runnable.
    psprecomp::set_runtime_starvation_hook(
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (g_host_call_active) return;  // frozen clock / no yields during host calls
            virtual_time_us += kTickMicroseconds;
            promote_expired_delays();
            preempt_for_higher_priority(rt, ctx);

            // Spin detector: a PC that never advances across consecutive ticks is
            // a cooperative busy-wait.  Each tick covers kTickDispatchInterval
            // dispatches, so kSpinYieldTicks ticks ~= kSpinYieldTicks*256
            // dispatches stuck on one PC.  Forcing a yield here (the analogue of
            // the Wii "blr yield") lets the ready worker thread run and flip the
            // flag the spinner is waiting on.
            ++starvation_tick_total;
            if (ctx.pc == busywait_tracked_pc) {
                ++busywait_same_pc_count;
            } else {
                busywait_tracked_pc = ctx.pc;
                busywait_same_pc_count = 1u;
            }
            if (busywait_same_pc_count == kSpinYieldTicks) {
                busywait_same_pc_count = 0u;
                static std::uint64_t spin_yield_count = 0u;
                ++spin_yield_count;
                if (spin_yield_count <= 10u || (spin_yield_count % 1000u) == 0u) {
                    std::cerr << "[spin-yield] #" << spin_yield_count
                              << " pc=" << psprecomp::hex32(ctx.pc)
                              << " from_uid=" << thread_table.current_uid
                              << " queue_size=" << thread_table.ready_queue.size()
                              << " dispatch=" << (starvation_tick_total * kTickDispatchInterval) << "\n";
                }
                yield_current_thread(rt, ctx);
            }

            // Frame summary every ~100k dispatches (~390 ticks).
            if (++frame_report_ticks % 390u == 0u) {
                std::cerr << "[frame] frames=" << frame_present_count
                          << " enqueues=" << ge_enqueue_count
                          << " draws=" << ge_draw_sync_count
                          << " fb=" << psprecomp::hex32(last_frame_buffer) << "\n";
            }
        },
        kTickDispatchInterval);

    // TAREA 4 diagnostics: log the first entry to each hot main-loop PC.
    psprecomp::set_runtime_post_dispatch_hook(&log_main_loop_entries);
}

void spongebob_profile_tick(psprecomp::Runtime &rt) {
    // Advance any still-queued GE display lists (they are normally executed
    // synchronously on enqueue; this drains leftovers defensively).
    for (std::uint32_t id : ge_list_table.queue) {
        auto it = ge_list_table.lists.find(id);
        if (it != ge_list_table.lists.end() && it->second.state == GeListState::Queued) {
            ProfileScope scope(frame_profile.ge_ns);
            (void)execute_ge_list(rt, it->second);
        }
    }
    ge_list_table.queue.clear();

    // Present the current display framebuffer to the host window.
    present_display_frame(rt);
}

} // namespace spongebob

