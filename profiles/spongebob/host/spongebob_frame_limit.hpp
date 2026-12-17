#pragma once
// Frame pacing helpers: an accurate sleep (precise_sleep_until) and whether the
// frame limit is off (turbo, "no limit" in F1 > Game).

#include <chrono>

namespace spongebob {

[[nodiscard]] bool spongebob_frame_limiter_unlocked() noexcept;

void precise_sleep_until(std::chrono::steady_clock::time_point deadline) noexcept;

}
