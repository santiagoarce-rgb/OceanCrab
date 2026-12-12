#pragma once
// Parallel vertex decoding for the GE display list.
//
// The GE thread walks the list in order and reserves each draw's vertices in
// the upload buffer; a few helper threads fill them in. Guest memory does not
// change while a list runs (the guest is stopped), so a job only needs its own
// copy of the GE state. join() must run before the list returns to the guest.
//
// Counters only grow (slot = counter % kCapacity), so a helper that stalls
// between reading and claiming can never claim a recycled slot by mistake.

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <memory>
#include <thread>
#include <vector>

#if defined(__x86_64__) || defined(_M_X64)
#include <immintrin.h>
#endif

namespace spongebob {

template <typename Job>  // Job: copyable, with `void run()`
class GeVertexJobs {
public:
    static constexpr std::uint64_t kCapacity = 1024u;

    GeVertexJobs() : jobs_(std::make_unique<Job[]>(kCapacity)) {
        // PSPRECOMP_GE_VERTEX_WORKERS=<n>: helper threads (0 = decode inline).
        // With 4 hardware threads or fewer (a 2-core laptop) one helper does as
        // well as three: the other two only add wake-ups and heat (CPU use at
        // 60 fps: 52 % of a core with one, 63 % with three).
        const unsigned threads = std::max(1u, std::thread::hardware_concurrency());
        unsigned count = threads <= 1u ? 0u : threads <= 4u ? 1u : std::min(3u, threads - 1u);
        if (const char *text = std::getenv("PSPRECOMP_GE_VERTEX_WORKERS"))
            count = std::min(16u, static_cast<unsigned>(std::strtoul(text, nullptr, 10)));
        for (unsigned i = 0u; i < count; ++i) workers_.emplace_back([this] { work(); });
    }
    GeVertexJobs(const GeVertexJobs &) = delete;
    GeVertexJobs &operator=(const GeVertexJobs &) = delete;
    ~GeVertexJobs() {
        join();
        stopping_.store(true);
        signal_.fetch_add(1u);
        signal_.notify_all();
        for (std::thread &worker : workers_) worker.join();
    }

    [[nodiscard]] bool enabled() const noexcept { return !workers_.empty(); }

    // Producer thread only: fill the returned slot, then publish().
    Job &next_slot() {
        if (published_.load(std::memory_order_relaxed) - joined_ >= kCapacity) join();
        return jobs_[published_.load(std::memory_order_relaxed) % kCapacity];
    }
    void publish() {
        published_.fetch_add(1u, std::memory_order_release);
        signal_.fetch_add(1u);
        if (sleeping_.load() != 0u) signal_.notify_one();
    }
    // Producer thread only: helps until every published job is finished.
    void join() {
        const std::uint64_t target = published_.load(std::memory_order_relaxed);
        if (joined_ == target) return;
        while (run_one()) {}
        while (done_.load(std::memory_order_acquire) != target) relax();
        joined_ = target;
    }

private:
    static void relax() noexcept {
#if defined(__x86_64__) || defined(_M_X64)
        _mm_pause();
#else
        std::this_thread::yield();
#endif
    }
    bool run_one() {
        std::uint64_t claim = claimed_.load(std::memory_order_acquire);
        while (claim < published_.load(std::memory_order_acquire)) {
            if (!claimed_.compare_exchange_weak(claim, claim + 1u, std::memory_order_acq_rel)) continue;
            jobs_[claim % kCapacity].run();
            done_.fetch_add(1u, std::memory_order_release);
            return true;
        }
        return false;
    }
    void work() {
        unsigned idle = 0u;
        while (!stopping_.load(std::memory_order_acquire)) {
            const std::uint32_t seen = signal_.load();
            if (run_one()) { idle = 0u; continue; }
            if (++idle < 4000u) { relax(); continue; }  // stay hot between draws of one list
            sleeping_.fetch_add(1u);
            signal_.wait(seen);  // returns at once if anything was published since `seen`
            sleeping_.fetch_sub(1u);
            idle = 0u;
        }
    }

    std::unique_ptr<Job[]> jobs_;
    std::vector<std::thread> workers_;
    alignas(64) std::atomic<std::uint64_t> published_{0u};
    alignas(64) std::atomic<std::uint64_t> claimed_{0u};
    alignas(64) std::atomic<std::uint64_t> done_{0u};
    alignas(64) std::atomic<std::uint32_t> signal_{0u};
    std::atomic<std::uint32_t> sleeping_{0u};
    std::atomic<bool> stopping_{false};
    std::uint64_t joined_{0u};
};

}  // namespace spongebob
