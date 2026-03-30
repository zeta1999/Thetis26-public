#pragma once

/// @file wf_verifier.hpp
/// @brief Wait-freedom verification tooling: per-op latency recording,
///        histogram analysis, adversarial scheduling harness.
///
/// A truly wait-free operation completes in a bounded number of steps.
/// Under adversarial scheduling (one thread starved while others hammer
/// the structure), WF operations keep max/median ratio small (< 50x),
/// while lock-free operations show unbounded tail latency (> 100x).
///
/// Usage:
///   thetis::wf_verifier<100000> v;
///   // ... threads call v.record() around each operation ...
///   v.finalize();
///   auto s = v.summarize();
///   v.assert_bounded(50.0);  // throws if max/median > 50x

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <thread>
#include <vector>

namespace thetis {

// ═══════════════════════════════════════════════════════════════════════════════
// wf_verifier — per-op latency recorder + histogram analyzer
// ═══════════════════════════════════════════════════════════════════════════════

template <std::size_t MaxOpsPerThread = 1'000'000>
class wf_verifier {
    // ── Per-thread sample storage ───────────────────────────────────────────
    // (Defined early so sample_guard can reference it.)

    struct alignas(128) thread_samples {
        std::unique_ptr<uint64_t[]> ns;
        std::atomic<std::size_t> count{0};

        thread_samples() : ns(std::make_unique<uint64_t[]>(MaxOpsPerThread)) {}
    };

public:
    // ── Latency summary ─────────────────────────────────────────────────────

    struct summary {
        uint64_t min;
        uint64_t median;
        uint64_t p99;
        uint64_t p999;
        uint64_t max;
        double   max_median_ratio;
    };

    // ── RAII sample guard ───────────────────────────────────────────────────

    class sample_guard {
    public:
        sample_guard(sample_guard&& o) noexcept
            : samples_(o.samples_), start_(o.start_) {
            o.samples_ = nullptr;
        }
        ~sample_guard() {
            if (samples_) {
                auto end = std::chrono::steady_clock::now();
                auto ns = static_cast<uint64_t>(
                    std::chrono::duration_cast<std::chrono::nanoseconds>(
                        end - start_).count());
                auto idx = samples_->count.fetch_add(1, std::memory_order_relaxed);
                if (idx < MaxOpsPerThread)
                    samples_->ns[idx] = ns;
            }
        }
        sample_guard(const sample_guard&) = delete;
        sample_guard& operator=(const sample_guard&) = delete;
        sample_guard& operator=(sample_guard&&) = delete;

    private:
        friend class wf_verifier;
        explicit sample_guard(thread_samples* s) noexcept
            : samples_(s), start_(std::chrono::steady_clock::now()) {}

        thread_samples* samples_;
        std::chrono::steady_clock::time_point start_;
    };

    // ── Recording ───────────────────────────────────────────────────────────

    /// Return an RAII guard that records elapsed nanoseconds on destruction.
    /// Each thread is assigned its own sample buffer (lock-free, no contention).
    [[nodiscard]] sample_guard record() {
        return sample_guard(&per_thread_[thread_id()]);
    }

    /// Reset all samples (call before a new measurement run).
    void reset() {
        for (auto& ts : per_thread_)
            ts.count.store(0, std::memory_order_relaxed);
        merged_.clear();
    }

    // ── Analysis ────────────────────────────────────────────────────────────

    /// Merge all thread-local samples into a single sorted array.
    /// Must be called after all worker threads have joined.
    void finalize() {
        merged_.clear();
        for (auto& ts : per_thread_) {
            auto n = ts.count.load(std::memory_order_relaxed);
            if (n > MaxOpsPerThread) n = MaxOpsPerThread;
            for (std::size_t i = 0; i < n; ++i)
                merged_.push_back(ts.ns[i]);
        }
        std::sort(merged_.begin(), merged_.end());
    }

    /// Return the number of merged samples (valid after finalize()).
    std::size_t sample_count() const { return merged_.size(); }

    /// Return percentile latency in nanoseconds (p in 0.0–1.0).
    uint64_t percentile(double p) const {
        if (merged_.empty())
            throw std::runtime_error("wf_verifier: no samples (call finalize())");
        if (p <= 0.0) return merged_.front();
        if (p >= 1.0) return merged_.back();
        auto idx = static_cast<std::size_t>(p * static_cast<double>(merged_.size() - 1));
        return merged_[idx];
    }

    /// Return {min, median, p99, p999, max, max_median_ratio}.
    summary summarize() const {
        summary s{};
        s.min    = percentile(0.0);
        s.median = percentile(0.5);
        s.p99    = percentile(0.99);
        s.p999   = percentile(0.999);
        s.max    = percentile(1.0);
        s.max_median_ratio = s.median > 0
            ? static_cast<double>(s.max) / static_cast<double>(s.median)
            : 0.0;
        return s;
    }

    /// Assert max / median < ratio.  Throws on violation.
    void assert_bounded(double max_median_ratio) const {
        auto s = summarize();
        if (s.max_median_ratio > max_median_ratio) {
            char buf[256];
            std::snprintf(buf, sizeof(buf),
                "wf_verifier: max/median = %.1fx (limit %.1fx) — "
                "min=%lu median=%lu p99=%lu p999=%lu max=%lu ns",
                s.max_median_ratio, max_median_ratio,
                static_cast<unsigned long>(s.min),
                static_cast<unsigned long>(s.median),
                static_cast<unsigned long>(s.p99),
                static_cast<unsigned long>(s.p999),
                static_cast<unsigned long>(s.max));
            throw std::runtime_error(buf);
        }
    }

    /// Print a one-line summary to stdout.
    void print(const char* label) const {
        auto s = summarize();
        std::printf("  [WF-verify %-20s] samples=%zu  "
                    "min=%lu  median=%lu  p99=%lu  p999=%lu  max=%lu ns  "
                    "max/med=%.1fx\n",
                    label,
                    merged_.size(),
                    static_cast<unsigned long>(s.min),
                    static_cast<unsigned long>(s.median),
                    static_cast<unsigned long>(s.p99),
                    static_cast<unsigned long>(s.p999),
                    static_cast<unsigned long>(s.max),
                    s.max_median_ratio);
    }

private:
    // ── Thread ID assignment ────────────────────────────────────────────────

    static constexpr int kMaxThreads = 64;

    static int thread_id() noexcept {
        static std::atomic<int> counter{0};
        thread_local int id = counter.fetch_add(1, std::memory_order_relaxed)
                              % kMaxThreads;
        return id;
    }

    std::array<thread_samples, kMaxThreads> per_thread_{};

    // ── Merged result (populated by finalize()) ─────────────────────────────

    std::vector<uint64_t> merged_;
};

// ═══════════════════════════════════════════════════════════════════════════════
// adversarial_test — stress-test WF guarantees with contention
// ═══════════════════════════════════════════════════════════════════════════════

/// Run an adversarial scheduling test: 1 victim thread records per-op latency
/// while (num_threads - 1) aggressor threads hammer the same operation.
///
/// @tparam MaxOps        Max ops recorded per thread.
/// @param  op            Callable: op() performs one operation on the shared DS.
/// @param  num_threads   Total threads (1 victim + rest aggressors).
/// @param  victim_ops    Number of ops the victim records.
/// @param  warmup_ops    Number of initial victim ops to discard.
/// @return               Latency summary for the victim thread only.
template <std::size_t MaxOps = 200'000, typename Op>
typename wf_verifier<MaxOps>::summary
adversarial_test(Op op,
                 int num_threads,
                 int victim_ops,
                 int warmup_ops = 1000) {
    wf_verifier<MaxOps> verifier;
    std::atomic<bool> stop{false};
    std::atomic<int> ready{0};

    // Aggressors: call op() in a tight loop until stopped.
    std::vector<std::thread> aggressors;
    aggressors.reserve(num_threads - 1);
    for (int i = 0; i < num_threads - 1; ++i) {
        aggressors.emplace_back([&] {
            ready.fetch_add(1, std::memory_order_relaxed);
            while (!stop.load(std::memory_order_relaxed))
                op();
        });
    }

    // Wait for all aggressors to start.
    while (ready.load(std::memory_order_relaxed) < num_threads - 1)
        std::this_thread::yield();

    // Victim: warm up, then record.
    for (int i = 0; i < warmup_ops; ++i)
        op();

    for (int i = 0; i < victim_ops; ++i) {
        auto g = verifier.record();
        op();
    }

    stop.store(true, std::memory_order_relaxed);
    for (auto& t : aggressors)
        t.join();

    verifier.finalize();
    return verifier.summarize();
}

/// Print a side-by-side LF-vs-WF adversarial comparison.
///
/// @param label      Name of the data structure (e.g. "ring_buffer").
/// @param lf_op      Lock-free operation callable.
/// @param wf_op      Wait-free operation callable.
/// @param threads    Total thread count.
/// @param victim_ops Ops recorded on the victim thread.
template <std::size_t MaxOps = 200'000, typename LfOp, typename WfOp>
void adversarial_compare(const char* label,
                         LfOp lf_op,
                         WfOp wf_op,
                         int threads = 4,
                         int victim_ops = 100'000) {
    auto lf = adversarial_test<MaxOps>(lf_op, threads, victim_ops);
    auto wf = adversarial_test<MaxOps>(wf_op, threads, victim_ops);

    std::printf("  LF %-20s — median: %lu ns, p99: %lu ns, max: %lu ns, "
                "max/med: %.1fx\n",
                label,
                static_cast<unsigned long>(lf.median),
                static_cast<unsigned long>(lf.p99),
                static_cast<unsigned long>(lf.max),
                lf.max_median_ratio);
    std::printf("  WF %-20s — median: %lu ns, p99: %lu ns, max: %lu ns, "
                "max/med: %.1fx\n",
                label,
                static_cast<unsigned long>(wf.median),
                static_cast<unsigned long>(wf.p99),
                static_cast<unsigned long>(wf.max),
                wf.max_median_ratio);
}

} // namespace thetis
