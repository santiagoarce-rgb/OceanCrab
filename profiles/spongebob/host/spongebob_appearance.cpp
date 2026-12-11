#include "spongebob_appearance.hpp"

#include "game/spongebob_player.hpp"
#include "spongebob_render_config.hpp"

#include <optional>
#include <cstring>

namespace spongebob {
namespace {

constexpr float kMatchDistance = 0.05f;

struct Position {
    float v[3]{};
    bool valid{};
};
// The GE draws a frame that was built a little earlier: remember the last few.
struct Tracked {
    std::uint32_t entity{};
    std::array<Position, 4> history{};
    std::size_t next{};
};
std::array<Tracked, 2> g_players;
PlayerColors g_selected = kOriginalColors;
std::optional<std::array<PlayerColors, 2>> g_session;

Position position_of(const psprecomp::GuestMemory &mem, std::uint32_t entity) {
    Position p;
    for (std::uint32_t i = 0u; i < 3u; ++i) {
        const std::uint32_t bits = mem.load32(entity + game::player::kPosition + i * 4u);
        std::memcpy(&p.v[i], &bits, 4u);
    }
    p.valid = true;
    return p;
}

float distance2(const Position &p, const float at[3]) {
    float sum = 0.0f;
    for (int i = 0; i < 3; ++i) sum += (p.v[i] - at[i]) * (p.v[i] - at[i]);
    return sum;
}

// Every palette entry that belongs to a body part, as a mix of it and another
// color (antialiased edges) or a darker shade of it.
struct PaletteEntry {
    std::uint32_t original;
    BodyPart part;
    float shade;          // multiplies the part's color
    std::uint32_t other;  // 0xRRGGBB, or a BodyPart when < kBodyPartCount
    float mix;            // how much of `other`
};
constexpr std::array kPalette = {
    PaletteEntry{0xFFF36Bu, BodyPart::Skin, 1.0f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0xF7EBC6u, BodyPart::Skin, 1.0f, 0xFFFFFFu, 0.6f},
    PaletteEntry{0xD6D331u, BodyPart::Skin, 1.0f, static_cast<std::uint32_t>(BodyPart::Spots), 0.55f},
    PaletteEntry{0xB5C300u, BodyPart::Spots, 1.0f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0x848A29u, BodyPart::Spots, 0.72f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0xB57921u, BodyPart::Pants, 1.0f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0x4A3821u, BodyPart::Pants, 0.42f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0xDE0029u, BodyPart::Tie, 1.0f, 0xFFFFFFu, 0.0f},
    PaletteEntry{0x84CBF7u, BodyPart::Eyes, 1.0f, 0xFFFFFFu, 0.0f}};

std::uint32_t paint(const PaletteEntry &entry, const PlayerColors &colors) {
    const std::uint32_t base = colors[static_cast<std::size_t>(entry.part)];
    const std::uint32_t other = entry.other < kBodyPartCount ? colors[entry.other] : entry.other;
    std::uint32_t out = 0u;
    for (int shift = 16; shift >= 0; shift -= 8) {
        const float a = static_cast<float>((base >> shift) & 0xFFu) * entry.shade;
        const float b = static_cast<float>((other >> shift) & 0xFFu);
        out |= static_cast<std::uint32_t>(a + (b - a) * entry.mix + 0.5f) << shift;
    }
    return out;
}

}  // namespace

void appearance_set_session(const std::array<PlayerColors, 2> &players) { g_session = players; }

void appearance_tick(const psprecomp::GuestMemory &mem, std::uint32_t player1, std::uint32_t player2) {
    const std::array<std::uint32_t, 2> entities = {player1, player2};
    for (std::size_t i = 0u; i < 2u; ++i) {
        Tracked &t = g_players[i];
        if (t.entity != entities[i]) t = Tracked{entities[i]};
        if (t.entity == 0u) continue;
        t.history[t.next] = position_of(mem, t.entity);
        t.next = (t.next + 1u) % t.history.size();
    }
}

std::uint64_t appearance_for_draw(const psprecomp::GuestMemory &mem, float x, float y, float z) {
    const auto &players = g_session ? *g_session : spongebob_render_configuration().appearance.players;
    if (players[0] == kOriginalColors && players[1] == kOriginalColors) return 0u;
    const float at[3] = {x, y, z};
    float best = kMatchDistance * kMatchDistance;
    std::size_t who = 2u;
    const auto consider = [&](const Position &p, std::size_t index) {
        if (!p.valid) return;
        if (const float d = distance2(p, at); d < best) { best = d; who = index; }
    };
    for (std::size_t i = 0u; i < 2u; ++i) {
        const Tracked &t = g_players[i];
        if (t.entity == 0u || mem.load32(t.entity) != game::kSpongeBobEntVtable) continue;
        consider(position_of(mem, t.entity), i);
        for (const Position &p : t.history) consider(p, i);
    }
    if (who == 2u || players[who] == kOriginalColors) return 0u;
    g_selected = players[who];
    std::uint64_t id = 0xCBF29CE484222325ull;
    for (const std::uint32_t color : g_selected) id = (id ^ color) * 1099511628211ull;
    return id | 1u;
}

void appearance_recolor(std::span<std::byte> rgba) {
    std::array<std::uint32_t, kPalette.size()> painted{};
    for (std::size_t i = 0u; i < kPalette.size(); ++i) painted[i] = paint(kPalette[i], g_selected);
    for (std::size_t at = 0u; at + 4u <= rgba.size(); at += 4u) {
        const auto r = std::to_integer<std::uint32_t>(rgba[at]), g = std::to_integer<std::uint32_t>(rgba[at + 1u]),
                   b = std::to_integer<std::uint32_t>(rgba[at + 2u]);
        const std::uint32_t color = (r << 16u) | (g << 8u) | b;
        for (std::size_t i = 0u; i < kPalette.size(); ++i) {
            if (kPalette[i].original != color) continue;
            rgba[at] = static_cast<std::byte>(painted[i] >> 16u);
            rgba[at + 1u] = static_cast<std::byte>((painted[i] >> 8u) & 0xFFu);
            rgba[at + 2u] = static_cast<std::byte>(painted[i] & 0xFFu);
            break;
        }
    }
}

}  // namespace spongebob
