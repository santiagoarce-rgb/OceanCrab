#pragma once
// Widescreen ([Widescreen]): how much wider than 16:9 the 3D view is, used when
// the game builds its projection (the shape comes from the settings).

namespace spongebob {

[[nodiscard]] float spongebob_widescreen_aspect(float native_aspect) noexcept;

[[nodiscard]] float spongebob_widescreen_extent(float native_extent) noexcept;

}
