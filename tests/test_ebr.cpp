#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/detail/ebr.hpp>

#include <atomic>
#include <thread>
#include <vector>

// ═══════════════════════════════════════════════════════════════════════════════
// Tracked object for reclamation verification
// ═══════════════════════════════════════════════════════════════════════════════

static std::atomic<int> g_alive{0};

struct tracked {
    int value;
    tracked(int v = 0) : value(v) { g_alive.fetch_add(1, std::memory_order_relaxed); }
    ~tracked() { g_alive.fetch_sub(1, std::memory_order_relaxed); }
};

// ═══════════════════════════════════════════════════════════════════════════════
// Single-threaded tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ebr: construction") {
    thetis::detail::ebr<tracked> e;
    // No crash, no leak.
}

TEST_CASE("ebr: pin and unpin") {
    thetis::detail::ebr<tracked> e;
    {
        auto g = e.pin();
        // Guard alive — we're pinned.
    }
    // Guard destroyed — we're unpinned.
}

TEST_CASE("ebr: retire and reclaim single-thread") {
    g_alive.store(0, std::memory_order_relaxed);

    {
        thetis::detail::ebr<tracked> e;

        // Allocate and retire objects across multiple epochs.
        // Each pin/unpin cycle can advance the epoch by 1.
        // Objects retired 2+ epochs ago should be freed.

        for (int round = 0; round < 10; ++round) {
            auto g = e.pin();
            auto* obj = new tracked(round);
            e.retire(obj);
        }
        // After 10 pin/unpin cycles, epoch should have advanced enough
        // to free some objects. Exact count depends on epoch advancement.

        // Force reclaim everything still pending.
        e.force_reclaim();
        CHECK(g_alive.load() == 0);
    }

    CHECK(g_alive.load() == 0);
}

TEST_CASE("ebr: objects freed after 2 epoch rotations") {
    g_alive.store(0, std::memory_order_relaxed);

    thetis::detail::ebr<tracked> e;

    // Retire an object in epoch 0.
    {
        auto g = e.pin();
        e.retire(new tracked(42));
    }
    // After unpin: epoch may advance to 1 (if all threads observed 0).

    int alive_after_round1 = g_alive.load();
    // Object may or may not be freed yet — depends on epoch.

    // Two more pin/unpin cycles to advance epoch to 2+.
    {
        auto g = e.pin();
    }
    {
        auto g = e.pin();
    }
    {
        auto g = e.pin();
    }

    // After 4 total cycles, epoch should be ≥ 2.
    // Objects from epoch 0 should be freed.
    CHECK(g_alive.load() == 0);
    (void)alive_after_round1;
}

TEST_CASE("ebr: destructor frees all pending") {
    g_alive.store(0, std::memory_order_relaxed);

    {
        thetis::detail::ebr<tracked> e;
        {
            auto g = e.pin();
            e.retire(new tracked(1));
            e.retire(new tracked(2));
            e.retire(new tracked(3));
        }
        // Objects may not be freed yet (< 2 epoch rotations).
        // But destructor should free them all.
    }

    CHECK(g_alive.load() == 0);
}

// ═══════════════════════════════════════════════════════════════════════════════
// Multi-threaded tests
// ═══════════════════════════════════════════════════════════════════════════════

TEST_CASE("ebr: multi-thread retire and reclaim") {
    g_alive.store(0, std::memory_order_relaxed);

    {
        thetis::detail::ebr<tracked> e;
        constexpr int kThreads = 4;
        constexpr int kOpsPerThread = 1000;

        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&e] {
                for (int i = 0; i < kOpsPerThread; ++i) {
                    auto g = e.pin();
                    e.retire(new tracked(i));
                }
            });
        }
        for (auto& th : threads) th.join();

        // Some objects may still be pending (within 2 epochs of current).
        // Force reclaim the rest.
        e.force_reclaim();
    }

    CHECK(g_alive.load() == 0);
}

TEST_CASE("ebr: bounded memory under steady retire") {
    g_alive.store(0, std::memory_order_relaxed);

    thetis::detail::ebr<tracked> e;
    constexpr int kTotal = 10000;

    int peak_alive = 0;

    for (int i = 0; i < kTotal; ++i) {
        auto g = e.pin();
        e.retire(new tracked(i));

        int cur = g_alive.load();
        if (cur > peak_alive)
            peak_alive = cur;
    }

    // Under single-thread EBR, at most ~3 epochs worth of objects
    // should be outstanding at any time. With 1 retire per epoch,
    // peak should be bounded (not grow to kTotal).
    // Allow generous bound: 3 * kMaxThreads = 192 as upper limit
    // (in practice much less for single thread).
    CHECK(peak_alive < 200);

    e.force_reclaim();
    CHECK(g_alive.load() == 0);
}

TEST_CASE("ebr: concurrent pin/retire stress") {
    g_alive.store(0, std::memory_order_relaxed);

    {
        thetis::detail::ebr<tracked> e;
        constexpr int kThreads = 8;
        constexpr int kOpsPerThread = 500;
        std::atomic<bool> go{false};

        std::vector<std::thread> threads;
        for (int t = 0; t < kThreads; ++t) {
            threads.emplace_back([&e, &go] {
                while (!go.load(std::memory_order_acquire)) {}
                for (int i = 0; i < kOpsPerThread; ++i) {
                    auto g = e.pin();
                    e.retire(new tracked(i));
                }
            });
        }

        go.store(true, std::memory_order_release);
        for (auto& th : threads) th.join();

        e.force_reclaim();
    }

    CHECK(g_alive.load() == 0);
}
