#pragma once
// Live texture inspector (F1 > Developer > Textures): lists the textures the GE
// drew in the last game frame and lets the user hide one, show only one, make
// one blink, preview it and dump it. Used to find which texture a broken object
// on screen uses while playing. Costs nothing while the window is closed.

#include <cstdint>
#include <vector>

namespace spongebob::texinspect {

// One textured draw, as seen by the GE renderer.
struct DrawInfo {
    std::uint32_t address{};       // level-0 texture address
    std::uint32_t clut_address{};
    std::uint32_t format{};        // GE texture format (0..10)
    std::uint32_t width{};
    std::uint32_t height{};
    std::uint32_t buffer_width{};
    std::uint32_t clut_format{};
    std::uint32_t clut_control{};  // raw 0xC5 (shift/mask/start)
    std::uint32_t tfunc{};         // raw 0xC9
    std::uint32_t mip_levels{};
    std::uint32_t uvgen{};
    std::uint32_t blend{};         // raw 0xDF, valid when blend_enabled
    std::uint32_t wrap{};          // raw 0xC7
    std::uint32_t filter{};        // raw 0xC6
    std::uint32_t vertices{};
    std::uint32_t primitive{};
    bool swizzled{};
    bool through{};
    bool blend_enabled{};
    bool alpha_test{};
    bool lighting{};
};

// A texture is identified by its address and its CLUT (the same image with
// another palette is a different look).
[[nodiscard]] inline std::uint64_t key_of(std::uint32_t address, std::uint32_t clut) noexcept {
    return (static_cast<std::uint64_t>(address) << 32u) | clut;
}

// True while the window is open or something is hidden (hot path gate).
[[nodiscard]] bool active() noexcept;

// Called for every textured draw. Returns true if the draw must be dropped.
// `want_preview` is set when the UI asks for this texture's pixels: the caller
// then decodes level 0 and hands it over with deliver_preview().
[[nodiscard]] bool on_textured_draw(const DrawInfo &draw, bool &want_preview);
void deliver_preview(std::uint64_t key, std::uint32_t width, std::uint32_t height,
                     std::vector<std::uint8_t> rgba);

// A new game frame was presented: the draws seen so far become "last frame".
void end_frame();

// The F1 window.
void window(bool *open);

}  // namespace spongebob::texinspect
