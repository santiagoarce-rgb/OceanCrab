#pragma once
// F1 menu > Developer windows (spongebob_menu_tools.cpp).

#include <string>

namespace spongebob {

// Checkboxes for the Developer menu.
void tools_menu();

// Draw the open tool windows. With the menu closed only the stats overlay is
// drawn (the game owns the mouse then).
void tools_render(bool menu_open);

// True if something must be drawn even while the menu is closed.
[[nodiscard]] bool tools_overlay_visible();

// Open a window by name (stats, player, entities, log, memory): used by
// PSPRECOMP_MENU_OPEN for headless screenshots.
void tools_show(const std::string &panel);

}  // namespace spongebob
