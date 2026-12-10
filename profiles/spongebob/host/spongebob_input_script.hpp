#pragma once
// Scripted pad input for headless tests: "first-last=mask[@lx:ly],..." holds
// `mask` pressed (and optionally the left stick at lx,ly; 128 = centre) during
// presented frames [first, last]. Used by PSPRECOMP_INPUT_SCRIPT (player 1) and
// PSPRECOMP_INPUT_SCRIPT2 (local co-op player 2).

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <vector>

namespace spongebob {

struct ScriptedPress {
    std::uint64_t first{}, last{};
    std::uint32_t mask{};
    int lx = -1, ly = -1;
};

inline std::vector<ScriptedPress> parse_input_script(const char *text) {
    std::vector<ScriptedPress> list;
    for (const char *p = text; p != nullptr && *p != '\0';) {
        char *end = nullptr;
        ScriptedPress press{};
        press.first = std::strtoull(p, &end, 0);
        if (end == p || *end != '-') break;
        p = end + 1;
        press.last = std::strtoull(p, &end, 0);
        if (end == p || *end != '=') break;
        p = end + 1;
        press.mask = static_cast<std::uint32_t>(std::strtoul(p, &end, 0));
        if (end == p) break;
        if (*end == '@') {
            press.lx = static_cast<int>(std::strtol(end + 1, &end, 0));
            if (*end == ':') press.ly = static_cast<int>(std::strtol(end + 1, &end, 0));
        }
        list.push_back(press);
        p = (*end == ',') ? end + 1 : end;
    }
    return list;
}

inline void apply_input_script(const std::vector<ScriptedPress> &script, std::uint64_t frame,
                               std::uint32_t &buttons, std::uint8_t &analog_x, std::uint8_t &analog_y) {
    for (const ScriptedPress &press : script) {
        if (frame < press.first || frame > press.last) continue;
        buttons |= press.mask;
        if (press.lx >= 0) analog_x = static_cast<std::uint8_t>(std::clamp(press.lx, 0, 255));
        if (press.ly >= 0) analog_y = static_cast<std::uint8_t>(std::clamp(press.ly, 0, 255));
    }
}

}  // namespace spongebob
