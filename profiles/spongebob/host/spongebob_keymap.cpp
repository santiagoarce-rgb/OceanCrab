#include "spongebob_keymap.hpp"

#include "spongebob_render_config.hpp"

#include <cstdlib>
#include <iostream>
#include <string>

namespace spongebob {
namespace {

constexpr std::array<KeyActionInfo, kKeyActionCount> kActions{{
    {"cross", "Cross (jump)", 0x004000u},
    {"circle", "Circle", 0x002000u},
    {"square", "Square", 0x008000u},
    {"triangle", "Triangle", 0x001000u},
    {"l", "L trigger", 0x000100u},
    {"r", "R trigger", 0x000200u},
    {"start", "Start", 0x000008u},
    {"select", "Select", 0x000001u},
    {"up", "D-pad up", 0x000010u},
    {"down", "D-pad down", 0x000040u},
    {"left", "D-pad left", 0x000080u},
    {"right", "D-pad right", 0x000020u},
    {"moveup", "Move forward", 0u},
    {"movedown", "Move back", 0u},
    {"moveleft", "Move left", 0u},
    {"moveright", "Move right", 0u},
    {"walk", "Walk (hold)", 0u},
}};

constexpr SDL_Scancode kNone = SDL_SCANCODE_UNKNOWN;

constexpr std::array<KeySlots, kKeyActionCount> kDefaults{{
    {SDL_SCANCODE_SPACE, kNone},
    {kNone, kNone},  // circle: left mouse button
    {SDL_SCANCODE_LSHIFT, SDL_SCANCODE_RSHIFT},
    {SDL_SCANCODE_F, SDL_SCANCODE_RETURN},
    {SDL_SCANCODE_H, kNone},  // L: also middle mouse button
    {kNone, kNone},           // R: right mouse button
    {SDL_SCANCODE_ESCAPE, kNone},
    {SDL_SCANCODE_V, kNone},
    {SDL_SCANCODE_UP, kNone},
    {SDL_SCANCODE_DOWN, kNone},
    {SDL_SCANCODE_Q, SDL_SCANCODE_LEFT},
    {SDL_SCANCODE_E, SDL_SCANCODE_RIGHT},
    {SDL_SCANCODE_W, kNone},
    {SDL_SCANCODE_S, kNone},
    {SDL_SCANCODE_A, kNone},
    {SDL_SCANCODE_D, kNone},
    {SDL_SCANCODE_LALT, kNone},
}};

std::array<KeySlots, kKeyActionCount> &bindings() {
    static std::array<KeySlots, kKeyActionCount> table = [] {
        std::array<KeySlots, kKeyActionCount> t = kDefaults;
        for (const auto &[id, value] : spongebob_render_configuration().controls.keyboard) {
            std::size_t index = 0u;
            while (index < kKeyActionCount && id != kActions[index].id) ++index;
            if (index == kKeyActionCount) {
                std::cerr << "[keyboard] unknown action '" << id << "'\n";
                continue;
            }
            KeySlots slots{kNone, kNone};
            std::size_t slot = 0u, start = 0u;
            while (start <= value.size() && slot < kKeysPerAction) {
                std::size_t comma = value.find(',', start);
                if (comma == std::string::npos) comma = value.size();
                std::string name = value.substr(start, comma - start);
                while (!name.empty() && name.front() == ' ') name.erase(name.begin());
                while (!name.empty() && name.back() == ' ') name.pop_back();
                if (!name.empty() && name != "None") {
                    // "Scancode 51": raw scancode, for keys whose SDL name the .ini
                    // parser would mangle (';', '#', quotes, ',').
                    const SDL_Scancode code = name.rfind("Scancode ", 0) == 0u
                        ? static_cast<SDL_Scancode>(std::atoi(name.c_str() + 9))
                        : SDL_GetScancodeFromName(name.c_str());
                    if (code == kNone) std::cerr << "[keyboard] unknown key '" << name << "' for " << id << "\n";
                    else slots[slot++] = code;
                }
                start = comma + 1u;
            }
            t[index] = slots;
        }
        return t;
    }();
    return table;
}

std::string slots_to_text(const KeySlots &slots) {
    std::string text;
    for (const SDL_Scancode code : slots) {
        if (code == kNone) continue;
        if (!text.empty()) text += ", ";
        const std::string name = SDL_GetScancodeName(code);
        if (name.empty() || name.find_first_of(";#,='\"") != std::string::npos)
            text += "Scancode " + std::to_string(static_cast<int>(code));
        else
            text += name;
    }
    return text.empty() ? "None" : text;
}

void save(KeyAction action) {
    const auto index = static_cast<std::size_t>(action);
    save_spongebob_setting("Keyboard", kActions[index].id, slots_to_text(bindings()[index]));
}

}  // namespace

const KeyActionInfo &key_action_info(KeyAction action) noexcept {
    return kActions[static_cast<std::size_t>(action)];
}

const KeySlots &key_binding(KeyAction action) { return bindings()[static_cast<std::size_t>(action)]; }

void set_key_binding(KeyAction action, std::size_t slot, SDL_Scancode scancode) {
    if (slot >= kKeysPerAction) return;
    KeySlots &slots = bindings()[static_cast<std::size_t>(action)];
    slots[slot] = scancode;
    // Keep filled slots first so the text form round-trips.
    if (slots[0] == kNone) std::swap(slots[0], slots[1]);
    save(action);
}

void reset_key_bindings() {
    bindings() = kDefaults;
    for (std::size_t i = 0u; i < kKeyActionCount; ++i) save(static_cast<KeyAction>(i));
}

bool key_action_down(KeyAction action) noexcept {
    const std::uint8_t *keys = SDL_GetKeyboardState(nullptr);
    if (keys == nullptr) return false;
    for (const SDL_Scancode code : bindings()[static_cast<std::size_t>(action)])
        if (code != kNone && keys[code] != 0) return true;
    return false;
}

bool key_reserved_by_host(SDL_Scancode scancode) noexcept {
    switch (scancode) {
    case SDL_SCANCODE_F1: case SDL_SCANCODE_F2: case SDL_SCANCODE_F3: case SDL_SCANCODE_F5: case SDL_SCANCODE_F6: case SDL_SCANCODE_F7: case SDL_SCANCODE_F11:
    case SDL_SCANCODE_J: case SDL_SCANCODE_TAB:
        return true;
    default:
        return false;
    }
}

}  // namespace spongebob
