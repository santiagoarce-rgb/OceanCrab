#pragma once
// Character customizer (F1 > Character): the colors of each player's SpongeBob.
//
// Both SpongeBobs are drawn from one 256x256 texture with a 16-color palette,
// as a skinned mesh whose world matrix is the entity's. So a draw is matched to
// its player by position, and the decoded texture is repainted: the recolored
// copy is cached under its own key (GeGpuDrawDescriptor::recolor).

#include "psprecomp/runtime.hpp"

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace spongebob {

enum class BodyPart : std::uint32_t { Skin, Spots, Pants, Tie, Eyes };
inline constexpr std::size_t kBodyPartCount = 5u;

using PlayerColors = std::array<std::uint32_t, kBodyPartCount>;  // 0xRRGGBB, by BodyPart
inline constexpr PlayerColors kOriginalColors = {0xFFF36Bu, 0xB5C300u, 0xB57921u, 0xDE0029u, 0x84CBF7u};

struct AppearanceConfiguration {
    std::array<PlayerColors, 2> players{kOriginalColors, kOriginalColors};
};

// Online co-op: what both players look like, instead of the settings.
void appearance_set_session(const std::array<PlayerColors, 2> &players);

// Once per frame: note where the players are (0 = none).
void appearance_tick(const psprecomp::GuestMemory &mem, std::uint32_t player1, std::uint32_t player2);

// Identifies the colors to use for a skinned draw at this world position;
// 0 = leave it alone.
[[nodiscard]] std::uint64_t appearance_for_draw(const psprecomp::GuestMemory &mem, float x, float y, float z);

// Repaint a decoded RGBA texture with the colors returned by the last
// appearance_for_draw().
void appearance_recolor(std::span<std::byte> rgba);

}  // namespace spongebob
