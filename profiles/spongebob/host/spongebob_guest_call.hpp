#pragma once
// Host -> guest calls: run a game function to completion from host code (e.g.
// inside an HLE or VBlank hook), on the calling thread's stack.
//
// The call runs with thread switching and the virtual clock frozen: a guest
// function that tries to block (sleep, wait for a semaphore...) makes the call
// fail instead of switching threads. Only for short, self-contained engine
// functions (spawning an entity, querying state). Experimental (co-op puppet).

#include "psprecomp/runtime.hpp"

#include <cstdint>
#include <initializer_list>

namespace spongebob {

struct GuestCallResult {
    bool ok{};
    std::uint32_t v0{};
    std::uint64_t steps{};
};

// `caller` is the context of the guest thread we are running on (its stack is
// used below its current $sp). Up to 8 integer arguments (a0-a3, t0-t3).
GuestCallResult host_call_guest(psprecomp::Runtime &rt, const psprecomp::AllegrexContext &caller,
                                std::uint32_t function, std::initializer_list<std::uint32_t> args);

// Run `function` as if the guest had called it with `ctx` (arguments, stack,
// float registers as they are): used by host trampolines that stand in for a
// guest function. On success ctx holds the results and ctx.pc = the original $ra.
bool host_call_guest_ctx(psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx, std::uint32_t function);

// Scratch guest memory for strings/out-parameters of the next call: below the
// caller's stack, above the frame the call will use. Valid until the next call.
[[nodiscard]] std::uint32_t host_call_scratch(const psprecomp::AllegrexContext &caller, std::uint32_t offset);

[[nodiscard]] bool host_call_active() noexcept;

}  // namespace spongebob
