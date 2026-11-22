#include "spongebob_world.hpp"

#include "game/spongebob_enemy.hpp"

#include <cstring>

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

void world_tick(psprecomp::Runtime &rt, std::uint64_t frame) {
    g_rt = &rt;
    g_frame = frame;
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
