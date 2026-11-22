#pragma once
// Keyboard bindings: every PSP input the keyboard can drive, with up to two
// keys each. Defaults match the original hard-coded table; the F1 menu
// (Settings > Controls) rebinds them and saves to [Keyboard] in the .ini as
// `cross = Space, Return` (SDL key names).

#include <SDL.h>

#include <array>
#include <cstdint>

namespace spongebob {

enum class KeyAction : std::uint8_t {
    Cross,
    Circle,
    Square,
    Triangle,
    LTrigger,
    RTrigger,
    Start,
    Select,
    DpadUp,
    DpadDown,
    DpadLeft,
    DpadRight,
    MoveUp,     // left stick (W in the default layout); accelerate while driving
    MoveDown,   // brake while driving
    MoveLeft,
    MoveRight,
    Walk,       // held: half stick deflection
    Count,
};

inline constexpr std::size_t kKeyActionCount = static_cast<std::size_t>(KeyAction::Count);
inline constexpr std::size_t kKeysPerAction = 2u;

struct KeyActionInfo {
    const char *id;          // .ini key
    const char *label;       // menu text
    std::uint32_t psp_button; // 0 for stick / modifier actions
};

[[nodiscard]] const KeyActionInfo &key_action_info(KeyAction action) noexcept;

using KeySlots = std::array<SDL_Scancode, kKeysPerAction>;

// Current bindings (SDL_SCANCODE_UNKNOWN = empty slot). Loaded from the
// configuration on first use.
[[nodiscard]] const KeySlots &key_binding(KeyAction action);

// Rebind one slot and save the action to the .ini.
void set_key_binding(KeyAction action, std::size_t slot, SDL_Scancode scancode);

// Restore every default and save them.
void reset_key_bindings();

// True if any key bound to the action is held.
[[nodiscard]] bool key_action_down(KeyAction action) noexcept;

// Keys reserved by the host (menu, fullscreen, cheat hotkeys): binding them
// still works but both actions fire, so the menu warns.
[[nodiscard]] bool key_reserved_by_host(SDL_Scancode scancode) noexcept;

}  // namespace spongebob
