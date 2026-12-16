#include "spongebob_world.hpp"

#include "game/spongebob_enemy.hpp"
#include "game/spongebob_player.hpp"
#include "spongebob_symbols.hpp"

#include "psprecomp/common.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

namespace spongebob {
namespace {

psprecomp::Runtime *g_rt{};
std::uint64_t g_frame{};
std::uint64_t g_last_scan_frame{~std::uint64_t{0}};
std::vector<EnemyRef> g_enemies;
std::deque<std::string> g_log;
bool g_log_capturing = false;
constexpr std::size_t kMaxLogLines = 4000u;

// Engine heap: from the end of the module to the thread stacks (NOTES.md).
constexpr std::uint32_t kHeapBegin = 0x08B70000u;
constexpr std::uint32_t kHeapEnd = 0x0A000000u;

bool in_heap(std::uint32_t address) { return address >= kHeapBegin && address < kHeapEnd - 0x100u; }

void scan() {
    g_enemies.clear();
    if (g_rt == nullptr) return;
    auto &mem = g_rt->memory();
    const std::uint8_t *ram = mem.raw_pointer(kHeapBegin, kHeapEnd - kHeapBegin);
    if (ram == nullptr) return;
    namespace e = game::enemy;
    for (std::uint32_t off = 0u; off + e::kEntSize <= kHeapEnd - kHeapBegin; off += 4u) {
        std::uint32_t word;
        std::memcpy(&word, ram + off, 4u);
        if (word != e::kEntVtable) continue;
        const std::uint32_t entity = kHeapBegin + off;
        const std::uint32_t control = mem.load32(entity + e::ent::kControl);
        // A live enemy's control points back at it; stale copies do not.
        if (!in_heap(control) || mem.load32(control + e::control::kEntity) != entity) continue;
        const std::uint32_t vtable = mem.load32(control);
        g_enemies.push_back({entity, control, vtable, vtable == e::kDummyControlVtable});
    }
}

}  // namespace

std::string world_level_name() {
    if (g_rt == nullptr) return {};
    auto &mem = g_rt->memory();
    const std::uint32_t session = mem.load32(game::kGameSessionPtr);
    const char *name = session != 0u
        ? reinterpret_cast<const char *>(mem.raw_pointer(session + game::kSessionLevelName, 32u)) : nullptr;
    return name != nullptr ? std::string(name, strnlen(name, 32u)) : std::string{};
}

namespace {

// PSPRECOMP_ENGINE_HEAP_DIAG[=<n>]: the engine's own heaps (CMHeapLocal) at every
// level load: bytes in use, blocks, free bytes and the largest free block.
// Blocks: +0 magic (0xABCDEF01 in use, 0xABCDEF02 free), +8 size, +0x10 next
// free. Heap: +0x2C block header size, +0x38 first free block, +0x40 bytes in
// use, +0x48 blocks in use.
constexpr std::uint32_t kHeapLocalVtable = 0x08A7CEF8u;

void engine_heap_diag(psprecomp::GuestMemory &mem, std::uint64_t frame) {
    static std::vector<std::uint32_t> heaps;
    static std::uint32_t last_player = 0u;
    // =<n>: also every n frames (fragmentation inside a level).
    static const std::uint64_t every = std::strtoull(std::getenv("PSPRECOMP_ENGINE_HEAP_DIAG"), nullptr, 0);
    const std::uint32_t player = game::find_player(mem);
    static std::uint64_t next = 0u;
    if (player == last_player && (every == 0u || frame < next)) return;
    const bool level_changed = player != last_player;
    last_player = player;
    if (every != 0u) next = frame + every;
    if (heaps.empty()) {
        const std::uint8_t *ram = mem.raw_pointer(0x08800000u, 0x01800000u);
        for (std::uint32_t off = 0u; off < 0x01800000u; off += 4u) {
            std::uint32_t word;
            std::memcpy(&word, ram + off, 4u);
            if (word == kHeapLocalVtable) heaps.push_back(0x08800000u + off);
        }
    }
    for (const std::uint32_t heap : heaps) {
        if (mem.load32(heap) != kHeapLocalVtable) continue;
        std::uint64_t free_bytes = 0u;
        std::uint32_t largest = 0u, holes = 0u;
        for (std::uint32_t block = mem.load32(heap + 0x38u); block != 0u && holes < 1000000u;
             block = mem.load32(block + 0x10u)) {
            if (mem.raw_pointer(block, 0x14u) == nullptr) break;
            const std::uint32_t size = mem.load32(block + 8u);
            free_bytes += size;
            largest = std::max(largest, size);
            ++holes;
        }
        if (heap == heaps.front() && level_changed) world_dump_heap_blocks(mem, "level change");
        std::cerr << "[engine-heap] frame " << frame << " player=" << psprecomp::hex32(player) << " heap "
                  << psprecomp::hex32(heap) << " used=" << mem.load32(heap + 0x40u) / 1024u << "K blocks="
                  << mem.load32(heap + 0x48u) << " free=" << free_bytes / 1024u << "K in " << holes
                  << " holes, largest=" << largest / 1024u << "K\n";
    }
}

}  // namespace

// PSPRECOMP_ENGINE_HEAP_BLOCKS=<min bytes>: each block in use of the main heap of at least that
// size, with where it is and its first bytes (what stays after a level is gone). Printed at
// every level change (with PSPRECOMP_ENGINE_HEAP_DIAG) and after the engine's
// AllAssetClear (with PSPRECOMP_GAME_LOG).
void world_dump_heap_blocks(psprecomp::GuestMemory &mem, const char *when) {
    const char *blocks = std::getenv("PSPRECOMP_ENGINE_HEAP_BLOCKS");
    if (blocks == nullptr) return;
    const std::uint32_t min_size = static_cast<std::uint32_t>(std::strtoul(blocks, nullptr, 0));
    const std::uint8_t *ram = mem.raw_pointer(kHeapBegin, kHeapEnd - kHeapBegin);
    std::cerr << "[engine-heap] blocks (" << when << ")\n";
    // Walk the heap block by block from its first header: +0 magic (0xABCDEF01 in use, 0xABCDEF02 free),
    // +8 size. The next header is found after the data (its padding varies), so stale headers left
    // inside free space are never listed.
    std::uint32_t off = 0u;
    while (ram != nullptr && off + 0x40u < kHeapEnd - kHeapBegin) {
        std::uint32_t word;
        std::memcpy(&word, ram + off, 4u);
        if (word == 0xABCDEF01u || word == 0xABCDEF02u) break;
        off += 4u;
    }
    std::uint64_t used = 0u, count = 0u;
    while (ram != nullptr && off + 0x40u < kHeapEnd - kHeapBegin) {
        std::uint32_t word, size;
        std::memcpy(&word, ram + off, 4u);
        std::memcpy(&size, ram + off + 8u, 4u);
        if ((word != 0xABCDEF01u && word != 0xABCDEF02u) || size > 0x02000000u) break;
        if (word == 0xABCDEF01u) {
            used += size;
            ++count;
            if (size >= min_size) {
                const std::uint32_t data = kHeapBegin + off + 0x20u;
                char text[33]{};
                for (int i = 0; i < 32; ++i) {
                    const std::uint8_t c = mem.load8(data + i);
                    text[i] = c >= 32u && c < 127u ? static_cast<char>(c) : '.';
                }
                std::cerr << "[engine-heap]   block " << psprecomp::hex32(data) << " " << size << " first "
                          << psprecomp::hex32(mem.load32(data)) << " " << text << "\n";
            }
        }
        // The next header: the first magic word after this block's data.
        std::uint32_t next = off + 0x10u + (size & ~3u);
        while (next + 0x40u < kHeapEnd - kHeapBegin) {
            std::uint32_t w;
            std::memcpy(&w, ram + next, 4u);
            if (w == 0xABCDEF01u || w == 0xABCDEF02u) break;
            next += 4u;
        }
        off = next;
    }
    std::cerr << "[engine-heap]   " << count << " blocks in use, " << used << " bytes\n";
}

void world_tick(psprecomp::Runtime &rt, std::uint64_t frame) {
    g_rt = &rt;
    g_frame = frame;
    static const bool heap_diag = std::getenv("PSPRECOMP_ENGINE_HEAP_DIAG") != nullptr;
    if (heap_diag) engine_heap_diag(rt.memory(), frame);
    // PSPRECOMP_DUMP_WORDS=[*]<address>:<size>@<frame>[+<frame>...]: print words; '*' reads
    // the address from a global pointer first (e.g. *0x08A82488 = the game session).
    if (const char *spec = std::getenv("PSPRECOMP_DUMP_WORDS")) {
        static std::uint64_t fired = 0u;
        const bool deref = *spec == '*';
        char *end = nullptr;
        std::uint32_t address = static_cast<std::uint32_t>(std::strtoul(spec + (deref ? 1 : 0), &end, 0));
        const std::uint32_t size = *end == ':' ? static_cast<std::uint32_t>(std::strtoul(end + 1, &end, 0)) : 0x40u;
        bool now = false;
        int index = 0;
        for (const char *p = *end == '@' ? end + 1 : "0"; *p != '\0' && index < 64; ++index) {
            char *e = nullptr;
            const std::uint64_t target = std::strtoull(p, &e, 0);
            if (e == p) break;
            if (frame >= target && (fired & (1ull << index)) == 0u) { fired |= 1ull << index; now = true; }
            p = (*e == '+') ? e + 1 : e;
        }
        if (now) {
            auto &mem = rt.memory();
            if (deref) address = mem.load32(address);
            std::cerr << "[dump-words] frame " << frame << " @" << psprecomp::hex32(address) << ":";
            for (std::uint32_t off = 0u; off < size; off += 4u)
                std::cerr << (off % 32u == 0u ? "\n  +" + psprecomp::hex32(off).substr(6) + ":" : "") << " "
                          << psprecomp::hex32(mem.load32(address + off)).substr(2);
            std::cerr << "\n";
        }
    }
    // PSPRECOMP_OBJECT_STRINGS=<vtable>@<frame>[+<frame>...]: text inside (and pointed to by)
    // every live object with that vtable: for finding where the engine keeps names.
    if (const char *spec = std::getenv("PSPRECOMP_OBJECT_STRINGS")) {
        static std::uint64_t fired = 0u;
        const std::uint32_t vtable = static_cast<std::uint32_t>(std::strtoul(spec, nullptr, 0));
        const char *list = std::strchr(spec, '@');
        bool now = false;
        int index = 0;
        for (const char *p = list != nullptr ? list + 1 : "0"; *p != '\0' && index < 64; ++index) {
            char *end = nullptr;
            const std::uint64_t target = std::strtoull(p, &end, 0);
            if (end == p) break;
            if (frame >= target && (fired & (1ull << index)) == 0u) { fired |= 1ull << index; now = true; }
            p = (*end == '+') ? end + 1 : end;
        }
        auto &mem = rt.memory();
        const auto text_at = [&](std::uint32_t a) -> std::string {
            const char *c = reinterpret_cast<const char *>(mem.raw_pointer(a, 4u));
            if (c == nullptr) return {};
            std::string t;
            for (int i = 0; i < 64; ++i) {
                const char *ci = reinterpret_cast<const char *>(mem.raw_pointer(a + static_cast<std::uint32_t>(i), 1u));
                if (ci == nullptr || *ci == 0) break;
                if (*ci < 0x20 || *ci >= 0x7F) return {};
                t += *ci;
            }
            return t.size() >= 3u ? t : std::string{};
        };
        constexpr std::uint32_t kBegin = 0x08A7D200u, kEnd = 0x0A000000u;
        for (std::uint32_t obj = kBegin; now && obj < kEnd; obj += 4u) {
            if (mem.load32(obj) != vtable) continue;
            std::cerr << "[object-strings] frame " << frame << " " << class_for_vtable(vtable) << " @" << psprecomp::hex32(obj) << ":";
            for (std::uint32_t off = 4u; off < 0x400u; off += 4u) {
                const std::uint32_t w = mem.load32(obj + off);
                std::string t = text_at(obj + off);
                if (!t.empty()) { std::cerr << " +" << std::hex << off << std::dec << "=\"" << t << "\""; off += static_cast<std::uint32_t>(t.size()) & ~3u; continue; }
                if (w >= 0x08800000u && w < 0x0A000000u) {
                    t = text_at(w);
                    if (!t.empty()) std::cerr << " +" << std::hex << off << std::dec << "->\"" << t << "\"";
                }
            }
            std::cerr << "\n";
        }
    }
    // PSPRECOMP_FIND_STRING=<text>@<frame>: list where <text> sits in RAM at that
    // frame, with the object that likely owns it (nearest known vtable before it).
    static const char *find = std::getenv("PSPRECOMP_FIND_STRING");
    if (find != nullptr) {
        static const std::string spec = find;
        const std::size_t at = spec.rfind('@');
        const std::string text = spec.substr(0u, at);
        // <frame> may be a list: 2000+5000.
        // Fires once per listed frame, at the first VBlank at or after it.
        static std::uint64_t fired = 0u;  // bit i: i-th frame done
        bool now = false;
        int index = 0;
        for (const char *p = at == std::string::npos ? "0" : spec.c_str() + at + 1; *p != '\0' && index < 64; ++index) {
            char *end = nullptr;
            const std::uint64_t target = std::strtoull(p, &end, 0);
            if (end == p) break;
            if (frame >= target && (fired & (1ull << index)) == 0u) { fired |= 1ull << index; now = true; }
            p = (*end == '+') ? end + 1 : end;
        }
        if (now && !text.empty()) {
            auto &mem = rt.memory();
            constexpr std::uint32_t kBegin = 0x08A7D200u, kEnd = 0x0A000000u;
            const std::uint8_t *ram = mem.raw_pointer(kBegin, kEnd - kBegin);
            int shown = 0;
            for (std::uint32_t off = 0u; ram != nullptr && off + text.size() < kEnd - kBegin && shown < 40; ++off) {
                if (std::memcmp(ram + off, text.data(), text.size()) != 0) continue;
                std::uint32_t start = off;  // back to the start of the string
                while (start > 0u && start + 48u > off && ram[start - 1u] >= 0x20u && ram[start - 1u] < 0x7Fu) --start;
                const std::uint32_t address = kBegin + start;
                std::string owner;
                for (std::uint32_t back = (address & ~3u); back + 0x400u > (address & ~3u) && back > kBegin; back -= 4u) {
                    owner = class_for_vtable(mem.load32(back));
                    if (!owner.empty()) { owner += "+" + psprecomp::hex32(address - back); break; }
                }
                std::cerr << "[find-string] " << psprecomp::hex32(address) << " \""
                          << std::string(reinterpret_cast<const char *>(ram + start), strnlen(reinterpret_cast<const char *>(ram + start), 48))
                          << "\" " << owner << "\n";
                ++shown;
                off += static_cast<std::uint32_t>(text.size());
            }
        }
    }
}

psprecomp::Runtime *world_runtime() noexcept { return g_rt; }

std::uint64_t world_frame() noexcept { return g_frame; }

const std::vector<EnemyRef> &world_enemies(bool rescan) {
    if (rescan || g_last_scan_frame == ~std::uint64_t{0} || g_frame >= g_last_scan_frame + 30u ||
        g_frame < g_last_scan_frame) {
        g_last_scan_frame = g_frame;
        scan();
    } else if (g_rt != nullptr) {
        // Drop enemies that were freed since the scan.
        auto &mem = g_rt->memory();
        std::erase_if(g_enemies, [&](const EnemyRef &ref) {
            return mem.load32(ref.entity) != game::enemy::kEntVtable ||
                   mem.load32(ref.entity + game::enemy::ent::kControl) != ref.control;
        });
    }
    return g_enemies;
}

void world_log_line(std::string line) {
    g_log.push_back(std::move(line));
    if (g_log.size() > kMaxLogLines) g_log.pop_front();
}

const std::deque<std::string> &world_log() { return g_log; }

void world_log_clear() { g_log.clear(); }

bool world_log_capturing() noexcept { return g_log_capturing; }

void world_log_set_capturing(bool capturing) noexcept { g_log_capturing = capturing; }

}  // namespace spongebob
