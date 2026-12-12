// F1 menu > Developer: stats overlay, player inspector, entity viewer, engine
// log console and a guest memory viewer. Drawn on the guest thread (inside the
// display HLE), so guest memory is read directly; writes that must be applied
// coherently (teleport) go through the cheats state instead.

#include "spongebob_menu_tools.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_cheats.hpp"
#include "spongebob_fly.hpp"
#include "spongebob_render_config.hpp"
#include "spongebob_stats.hpp"
#include "spongebob_symbols.hpp"
#include "spongebob_texture_inspector.hpp"
#include "spongebob_world.hpp"

#include <imgui.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace spongebob {
namespace {

namespace g = game;

bool g_show_stats = false;
bool g_show_player = false;
bool g_show_entities = false;
bool g_show_log = false;
bool g_show_memory = false;
bool g_show_textures = false;
std::uint32_t g_memory_address = 0x08A82488u;  // CGameSession* global

// --- safe guest reads (bad addresses read as 0) ---------------------------
psprecomp::GuestMemory *memory() {
    psprecomp::Runtime *rt = world_runtime();
    return rt != nullptr ? &rt->memory() : nullptr;
}

std::uint32_t read32(std::uint32_t address) {
    psprecomp::GuestMemory *mem = memory();
    const std::uint8_t *p = mem != nullptr ? mem->raw_pointer(address, 4u) : nullptr;
    if (p == nullptr) return 0u;
    std::uint32_t value;
    std::memcpy(&value, p, 4u);
    return value;
}

float readf(std::uint32_t address) {
    const std::uint32_t bits = read32(address);
    float value;
    std::memcpy(&value, &bits, 4u);
    return value;
}

std::uint32_t float_bits(float value) {
    std::uint32_t bits;
    std::memcpy(&bits, &value, 4u);
    return bits;
}

std::uint32_t current_player() {
    psprecomp::GuestMemory *mem = memory();
    if (mem == nullptr) return 0u;
    const std::uint32_t session = read32(g::kGameSessionPtr);
    if (session == 0u) return 0u;
    const std::uint32_t entity = read32(session + g::kSessionPlayer);
    return read32(entity) == g::kSpongeBobEntVtable ? entity : 0u;
}

void request_teleport(float x, float y, float z) {
    CheatState &c = cheats();
    c.teleport_x = float_bits(x);
    c.teleport_y = float_bits(y);
    c.teleport_z = float_bits(z);
    c.teleport_request = true;
}

void open_memory_at(std::uint32_t address) {
    g_memory_address = address;
    g_show_memory = true;
    ImGui::SetWindowFocus("Memory");
}

const char *move_state_name(std::uint32_t state) {
    switch (state) {
    case g::controller::kIdle: return "idle";
    case g::controller::kWalk: return "walk";
    case g::controller::kAirborne: return "airborne";
    case g::controller::kSpatula: return "spatula";
    case g::controller::kSpinSlap: return "spin slap";
    case g::controller::kHurt: return "hurt";
    case g::controller::kHurtAlt: return "hurt (alt)";
    case g::controller::kBossStand: return "boss stand?";
    case g::controller::kKnockedBack: return "knocked back";
    case g::controller::kWaterBalloon: return "water balloon";
    default: return "?";
    }
}

// --- windows ---------------------------------------------------------------
void stats_overlay() {
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x - 12.0f, viewport->WorkPos.y + 12.0f),
                            ImGuiCond_Always, ImVec2(1.0f, 0.0f));
    ImGui::SetNextWindowBgAlpha(0.6f);
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                                   ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoInputs;
    if (ImGui::Begin("##stats", nullptr, flags)) {
        const FrameStats s = frame_stats();
        if (!s.valid) {
            ImGui::TextUnformatted("Collecting...");
        } else {
            ImGui::Text("%.0f fps  %.2f ms", s.frame_ms > 0.0 ? 1000.0 / s.frame_ms : 0.0, s.frame_ms);
            ImGui::Separator();
            ImGui::Text("game      %6.2f ms", s.game_ms);
            ImGui::Text("GE lists  %6.2f ms", s.ge_ms);
            ImGui::Text("vulkan    %6.2f ms", s.vulkan_ms);
            ImGui::Text("present   %6.2f ms", s.present_ms);
            ImGui::Text("gpu       %6.2f ms", s.gpu_ms);
            ImGui::Text("pacing    %6.2f ms", s.sleep_ms);
            ImGui::Text("GE cmds   %6.0f /frame", s.ge_commands);
        }
        ImGui::Separator();
        ImGui::Text("frame %llu  PSP time %.1f s", static_cast<unsigned long long>(s.frames_presented),
                    static_cast<double>(s.virtual_time_us) / 1e6);
    }
    ImGui::End();
}

void player_window() {
    ImGui::SetNextWindowPos(ImVec2(20.0f, 40.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Player", &g_show_player, ImGuiWindowFlags_AlwaysAutoResize)) { ImGui::End(); return; }
    const std::uint32_t player = current_player();
    if (player == 0u) {
        ImGui::TextDisabled("No player (no level loaded).");
        ImGui::End();
        return;
    }
    const std::uint32_t controller = player + g::player::kController;
    ImGui::Text("CSpongeBobEnt at 0x%08X", player);
    ImGui::SameLine();
    if (ImGui::SmallButton("Memory##player")) open_memory_at(player);

    ImGui::SeparatorText("Transform");
    static float edit[3]{};
    const float pos[3] = {readf(player + g::player::kPosition), readf(player + g::player::kPosition + 4u),
                          readf(player + g::player::kPosition + 8u)};
    ImGui::Text("Position  %9.3f %9.3f %9.3f", pos[0], pos[1], pos[2]);
    const float vel[3] = {readf(player + g::player::kVelocity), readf(player + g::player::kVelocity + 4u),
                          readf(player + g::player::kVelocity + 8u)};
    ImGui::Text("Velocity  %9.3f %9.3f %9.3f", vel[0], vel[1], vel[2]);
    ImGui::Text("Speed     %9.3f (horizontal)", std::sqrt(vel[0] * vel[0] + vel[2] * vel[2]));
    ImGui::Text("Yaw       %9.1f deg", readf(player + g::player::kYaw) * 57.29578f);
    ImGui::SetNextItemWidth(240.0f);
    ImGui::InputFloat3("##teleport", edit, "%.2f");
    ImGui::SameLine();
    if (ImGui::Button("Teleport")) request_teleport(edit[0], edit[1], edit[2]);
    if (ImGui::SmallButton("Copy current")) std::copy(pos, pos + 3, edit);

    ImGui::SeparatorText("Controller");
    const std::uint32_t state = read32(controller + g::controller::kMoveState);
    ImGui::Text("Move state  %u (%s)", state, move_state_name(state));
    ImGui::Text("Action      0x%X", read32(controller + g::controller::kAction));
    const std::uint32_t flags = read32(controller + g::controller::kFlags);
    ImGui::Text("Flags       0x%08X%s%s%s", flags, (flags & g::controller::kFlagOnGround) ? " ground" : "",
                (flags & g::controller::kFlagMoving) ? " moving" : "",
                (flags & g::controller::kFlagDoubleJumpUsed) ? " double-jump" : "");
    ImGui::Text("Health      %u / 4", read32(controller + g::controller::kHealth));
    ImGui::Text("Combo       %u", read32(controller + g::controller::kCombo));
    ImGui::Text("Max speed   %.2f", readf(controller + g::controller::kMaxSpeed));
    ImGui::Text("Anim frame  %u  t=%.2f", read32(player + g::player::kAnimFrame), readf(player + g::player::kAnimTime));

    if (const std::uint32_t progress = read32(g::kPlayerProgressPtr); progress != 0u) {
        ImGui::SeparatorText("Progress");
        ImGui::Text("Lives %u   Score %u", read32(progress + g::kProgressLives), read32(progress + g::kProgressScore));
    }
    ImGui::End();
}

void entities_window() {
    ImGui::SetNextWindowPos(ImVec2(410.0f, 40.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(620.0f, 360.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Entities", &g_show_entities)) { ImGui::End(); return; }
    static bool hide_npcs = true, hide_defeated = false;
    ImGui::Checkbox("Hide townsfolk", &hide_npcs);
    ImGui::SameLine();
    ImGui::Checkbox("Hide defeated", &hide_defeated);
    ImGui::SameLine();
    const bool rescan = ImGui::Button("Rescan");

    const std::uint32_t player = current_player();
    const float px = readf(player + g::player::kPosition), py = readf(player + g::player::kPosition + 4u),
                pz = readf(player + g::player::kPosition + 8u);
    struct Row { EnemyRef ref; float x, y, z, distance; std::uint32_t health, phase; };
    std::vector<Row> rows;
    for (const EnemyRef &ref : world_enemies(rescan)) {
        if (hide_npcs && ref.npc) continue;
        Row r{ref, readf(ref.entity + g::enemy::ent::kPosition), readf(ref.entity + g::enemy::ent::kPosition + 4u),
              readf(ref.entity + g::enemy::ent::kPosition + 8u), 0.0f,
              read32(ref.control + g::enemy::control::kHealth), read32(ref.control + g::enemy::control::kAttackPhase)};
        if (hide_defeated && r.health == 0u) continue;
        const float dx = r.x - px, dy = r.y - py, dz = r.z - pz;
        r.distance = player != 0u ? std::sqrt(dx * dx + dy * dy + dz * dz) : 0.0f;
        rows.push_back(r);
    }
    std::sort(rows.begin(), rows.end(), [](const Row &a, const Row &b) { return a.distance < b.distance; });
    ImGui::Text("%zu shown (CStdEnemyEnt, sorted by distance)", rows.size());

    const ImGuiTableFlags flags = ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV |
                                  ImGuiTableFlags_SizingFixedFit;
    if (ImGui::BeginTable("enemies", 6, flags)) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Control");
        ImGui::TableSetupColumn("Dist");
        ImGui::TableSetupColumn("HP");
        ImGui::TableSetupColumn("Attack");
        ImGui::TableSetupColumn("Entity");
        ImGui::TableSetupColumn("");
        ImGui::TableHeadersRow();
        static const char *kPhases[] = {"idle", "wind-up", "strike"};
        for (const Row &r : rows) {
            ImGui::PushID(static_cast<int>(r.ref.entity));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            const std::string name = class_for_vtable(r.ref.control_vtable);
            ImGui::TextUnformatted(name.empty() ? "?" : name.c_str());
            ImGui::TableNextColumn();
            ImGui::Text("%.1f", r.distance);
            ImGui::TableNextColumn();
            if (r.health == 0u) ImGui::TextDisabled("0");
            else ImGui::Text("%u", r.health);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.phase < 3u ? kPhases[r.phase] : "?");
            ImGui::TableNextColumn();
            ImGui::Text("%08X", r.ref.entity);
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("Go")) request_teleport(r.x, r.y + 1.0f, r.z + 1.5f);
            ImGui::SameLine();
            if (ImGui::SmallButton("Mem")) open_memory_at(r.ref.control);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    ImGui::End();
}

void log_window() {
    ImGui::SetNextWindowPos(ImVec2(20.0f, 420.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(720.0f, 300.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Game log", &g_show_log)) { ImGui::End(); return; }
    DiagnosticsConfiguration &diag = spongebob_render_configuration_mutable().diagnostics;
    if (!world_log_capturing()) {
        ImGui::TextWrapped("The engine's debug messages are not being captured. Enable capture and "
                           "restart the game (or start it with PSPRECOMP_GAME_LOG=1).");
        if (ImGui::Checkbox("Capture the game log (restart)", &diag.capture_game_log))
            save_spongebob_setting("Diagnostics", "CaptureGameLog", diag.capture_game_log ? "true" : "false");
        ImGui::End();
        return;
    }
    static char filter[128] = "";
    static bool follow = true;
    ImGui::SetNextItemWidth(220.0f);
    ImGui::InputTextWithHint("##filter", "filter", filter, sizeof filter);
    ImGui::SameLine();
    ImGui::Checkbox("Follow", &follow);
    ImGui::SameLine();
    if (ImGui::Button("Clear")) world_log_clear();
    ImGui::SameLine();
    const bool copy = ImGui::Button("Copy");
    ImGui::BeginChild("lines", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_HorizontalScrollbar);
    std::string copied;
    for (const std::string &line : world_log()) {
        if (filter[0] != '\0' && line.find(filter) == std::string::npos) continue;
        ImGui::TextUnformatted(line.c_str());
        if (copy) copied += line + "\n";
    }
    if (copy) ImGui::SetClipboardText(copied.c_str());
    if (follow && ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 20.0f) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
    ImGui::End();
}

void memory_window() {
    ImGui::SetNextWindowPos(ImVec2(300.0f, 120.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(700.0f, 460.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("Memory", &g_show_memory)) { ImGui::End(); return; }
    static char address_text[16] = "";
    static int mode = 0;  // 0 bytes, 1 u32, 2 float
    std::snprintf(address_text, sizeof address_text, "%08X", g_memory_address);
    ImGui::SetNextItemWidth(100.0f);
    if (ImGui::InputText("Address", address_text, sizeof address_text,
                         ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_EnterReturnsTrue))
        g_memory_address = static_cast<std::uint32_t>(std::strtoul(address_text, nullptr, 16)) & ~3u;
    ImGui::SameLine();
    ImGui::RadioButton("Bytes", &mode, 0);
    ImGui::SameLine();
    ImGui::RadioButton("u32", &mode, 1);
    ImGui::SameLine();
    ImGui::RadioButton("float", &mode, 2);
    if (ImGui::SmallButton("Session")) g_memory_address = read32(g::kGameSessionPtr);
    ImGui::SameLine();
    if (ImGui::SmallButton("Player")) g_memory_address = current_player();
    ImGui::SameLine();
    if (ImGui::SmallButton("Controller") && current_player() != 0u)
        g_memory_address = current_player() + g::player::kController;
    ImGui::SameLine();
    if (ImGui::SmallButton("Progress")) g_memory_address = read32(g::kPlayerProgressPtr);
    ImGui::SameLine();
    if (ImGui::SmallButton("-0x100")) g_memory_address -= 0x100u;
    ImGui::SameLine();
    if (ImGui::SmallButton("+0x100")) g_memory_address += 0x100u;

    const std::uint32_t vtable = read32(g_memory_address);
    if (const std::string cls = class_for_vtable(vtable); !cls.empty())
        ImGui::Text("Object of class %s", cls.c_str());
    ImGui::TextDisabled("Click a word that looks like a pointer to follow it.");

    ImGui::BeginChild("rows", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
    psprecomp::GuestMemory *mem = memory();
    for (std::uint32_t row = 0u; row < 64u; ++row) {
        const std::uint32_t base = g_memory_address + row * 16u;
        const std::uint8_t *p = mem != nullptr ? mem->raw_pointer(base, 16u) : nullptr;
        ImGui::Text("%08X +%03X ", base, row * 16u);
        if (p == nullptr) {
            ImGui::SameLine();
            ImGui::TextDisabled("(unmapped)");
            continue;
        }
        for (std::uint32_t col = 0u; col < 4u; ++col) {
            std::uint32_t word;
            std::memcpy(&word, p + col * 4u, 4u);
            ImGui::SameLine();
            char text[32];
            if (mode == 0)
                std::snprintf(text, sizeof text, "%02X %02X %02X %02X", p[col * 4u], p[col * 4u + 1u],
                              p[col * 4u + 2u], p[col * 4u + 3u]);
            else if (mode == 1)
                std::snprintf(text, sizeof text, "%08X", word);
            else {
                float f;
                std::memcpy(&f, &word, 4u);
                std::snprintf(text, sizeof text, "%11.4g", f);
            }
            const bool pointer = word >= 0x08800000u && word < 0x0A000000u;
            if (pointer) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.8f, 1.0f, 1.0f));
            ImGui::PushID(static_cast<int>(row * 4u + col));
            if (ImGui::Selectable(text, false, 0, ImGui::CalcTextSize(text)) && pointer) g_memory_address = word & ~3u;
            ImGui::PopID();
            if (pointer) ImGui::PopStyleColor();
            if (ImGui::IsItemHovered()) {
                const std::string sym = symbol_for(word);
                const std::string cls = class_for_vtable(word);
                if (!cls.empty()) ImGui::SetTooltip("vtable of %s", cls.c_str());
                else if (!sym.empty()) ImGui::SetTooltip("%s", sym.c_str());
            }
        }
        ImGui::SameLine();
        char ascii[17];
        for (std::uint32_t i = 0u; i < 16u; ++i) ascii[i] = (p[i] >= 0x20u && p[i] < 0x7Fu) ? static_cast<char>(p[i]) : '.';
        ascii[16] = '\0';
        ImGui::TextDisabled("%s", ascii);
    }
    ImGui::EndChild();
    ImGui::End();
}

}  // namespace

void tools_menu() {
    CheatState &c = cheats();
    bool fly = c.fly.load();
    if (ImGui::Checkbox("Fly through walls (F6)", &fly)) c.fly = fly;
    if (fly) {
        int speed = static_cast<int>(c.fly_speed.load());
        ImGui::SetNextItemWidth(200.0f);
        if (ImGui::SliderInt("Fly speed", &speed, 1, 60)) c.fly_speed = static_cast<std::uint32_t>(speed);
        ImGui::TextDisabled("Move: stick. Up / down: Cross / Square. Faster: Circle.");
        ImGui::TextDisabled("Look: mouse, right stick, D-pad, or hold R + stick.");
    }
    if (const float *start = fly_start(); start != nullptr && ImGui::Button("Back to where I took off"))
        request_teleport(start[0], start[1], start[2]);
    ImGui::Separator();
    if (ImGui::Checkbox("Stats overlay", &g_show_stats)) frame_stats_set_live(g_show_stats);
    ImGui::SameLine();
    ImGui::TextDisabled("(stays visible with the menu closed)");
    ImGui::Checkbox("Player", &g_show_player);
    ImGui::Checkbox("Entities", &g_show_entities);
    ImGui::Checkbox("Game log", &g_show_log);
    ImGui::Checkbox("Memory", &g_show_memory);
    ImGui::Checkbox("Textures", &g_show_textures);
    ImGui::SameLine();
    ImGui::TextDisabled("(hide/solo/blink what the GE draws; stays applied with the menu closed)");
}

bool tools_overlay_visible() { return g_show_stats; }

void tools_render(bool menu_open) {
    if (g_show_stats) stats_overlay();
    if (!menu_open) return;
    if (g_show_player) player_window();
    if (g_show_entities) entities_window();
    if (g_show_log) log_window();
    if (g_show_memory) memory_window();
    texinspect::window(&g_show_textures);
}

void tools_show(const std::string &panel) {
    if (panel == "stats") { g_show_stats = true; frame_stats_set_live(true); }
    else if (panel == "player") g_show_player = true;
    else if (panel == "entities") g_show_entities = true;
    else if (panel == "log") g_show_log = true;
    else if (panel == "memory") g_show_memory = true;
    else if (panel == "textures") g_show_textures = true;
}

}  // namespace spongebob
