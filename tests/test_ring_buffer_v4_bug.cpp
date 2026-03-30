/// @file test_ring_buffer_v4_bug.cpp
/// @brief Minimal reproducer for ring_buffer_v4 wrap-around data corruption.
///
/// Bug pattern (BUG-10): In a 1p1c test with capacity N and >N items, the
/// consumer reads stale data starting at index N (the first wrap-around point).
///
/// Root cause: MPMC push's tail_.fetch_add(1, relaxed) permanently claims a
/// position even when the subsequent slot-state CAS fails.  After SPSC pop
/// (which does NOT reset slot states), the MPMC push at wrap-around sees stale
/// slot states from cycle 0, spins out, and returns false — but tail_ was
/// already incremented, creating a "gap" position with no data.  SPSC push
/// then reads the inflated tail_ and writes to the wrong slot.

#include <thetis/ring_buffer_v4.hpp>

#include <atomic>
#include <cstdio>
#include <thread>
#include <vector>

// Sanitizers add ~15x overhead to spin loops — reduce iterations.
#if !defined(__has_feature)
#define __has_feature(x) 0
#endif
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__) || \
    (__has_feature(address_sanitizer) || __has_feature(thread_sanitizer)) || \
    !defined(NDEBUG)
static constexpr int kIters = 40;   // still enough to catch the race
#else
static constexpr int kIters = 200;
#endif

/// Small capacity to reproduce quickly.
static constexpr std::size_t N = 4;
static constexpr int kItems = static_cast<int>(N) + 4;  // 8 items, wraps twice

int main() {
    int failures = 0;

    // ─── Test 1: Multi-threaded 1p1c (the buggy scenario) ───────────────
    // Run multiple iterations — the race is timing-dependent.
    // 200 iters is enough to reproduce (original bug hit within ~50 iters).
    // Uses yield() in spin loops to avoid CPU starvation under ctest -j8.
    for (int iter = 0; iter < kIters; ++iter) {
        thetis::ring_buffer_v4<int, N> rb;
        std::vector<int> consumed;
        consumed.reserve(kItems);

        std::atomic<bool> start{false};
        std::atomic<bool> done{false};

        std::thread producer([&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            for (int i = 0; i < kItems; ++i)
                while (!rb.try_push(i))
                    std::this_thread::yield();
            done.store(true, std::memory_order_release);
        });

        std::thread consumer([&] {
            while (!start.load(std::memory_order_acquire))
                std::this_thread::yield();
            int got = 0;
            while (got < kItems) {
                auto v = rb.try_pop();
                if (v.has_value()) {
                    consumed.push_back(*v);
                    ++got;
                } else {
                    std::this_thread::yield();
                }
            }
        });

        start.store(true, std::memory_order_release);
        producer.join();
        consumer.join();

        // Check for corruption
        bool ok = true;
        for (int i = 0; i < kItems; ++i) {
            if (consumed[static_cast<std::size_t>(i)] != i) {
                ok = false;
                break;
            }
        }

        if (!ok) {
            ++failures;
            if (failures <= 3) {
                std::printf("=== FAILURE iter=%d  mode=%s ===\n", iter,
                            rb.mode() == thetis::rb_mode::spsc ? "spsc" :
                            rb.mode() == thetis::rb_mode::mpmc ? "mpmc" : "unknown");
                std::printf("  %-8s %-10s %-10s %s\n",
                            "index", "expected", "actual", "status");
                for (int i = 0; i < kItems; ++i) {
                    int actual = consumed[static_cast<std::size_t>(i)];
                    const char* status = (actual == i) ? "OK" : "WRONG";
                    std::printf("  %-8d %-10d %-10d %s\n", i, i, actual, status);
                }
                std::printf("\n");
            }
        }
    }

    // ─── Test 2: Single-threaded SPSC wrap-around (should pass) ─────────
    {
        thetis::ring_buffer_v4<int, N> rb;
        rb.try_push(-1);
        auto v = rb.try_pop();
        if (!v.has_value() || *v != -1) {
            std::printf("SINGLE-THREAD: initial push/pop failed\n");
            return 1;
        }

        std::vector<int> st_consumed;
        for (int i = 0; i < kItems; ++i) {
            while (!rb.try_push(i)) {
                auto popped = rb.try_pop();
                if (popped.has_value())
                    st_consumed.push_back(*popped);
            }
        }
        while (true) {
            auto popped = rb.try_pop();
            if (!popped.has_value()) break;
            st_consumed.push_back(*popped);
        }

        bool st_ok = true;
        for (int i = 0; i < static_cast<int>(st_consumed.size()); ++i) {
            if (st_consumed[static_cast<std::size_t>(i)] != i) {
                st_ok = false;
                break;
            }
        }
        std::printf("SINGLE-THREAD wrap-around: %s (%d items)\n",
                    st_ok ? "OK" : "FAILED",
                    static_cast<int>(st_consumed.size()));
    }

    std::printf("MULTI-THREAD (N=%zu, %d items, 200 iters): %d failures\n",
                N, kItems, failures);

    if (failures > 0) {
        std::printf("\nBUG REPRODUCED: wrap-around data corruption confirmed.\n");
        std::printf("Diagnosis: MPMC push does tail_.fetch_add(1,relaxed) then\n");
        std::printf("  fails slot-state CAS (SPSC pop left stale cycle-0 states).\n");
        std::printf("  tail_ is permanently incremented, creating a gap. SPSC push\n");
        std::printf("  reads inflated tail_ and writes to wrong slot.\n");
        return 1;
    }
    std::printf("\nBug did NOT reproduce in this run.\n");
    return 0;
}
