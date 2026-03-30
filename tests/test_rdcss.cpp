#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic ignored "-Wpedantic"
#endif

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/atomic.hpp"

#include <atomic>
#include <thread>
#include <vector>

using namespace thetis;

// ── Single-threaded tests ────────────────────────────────────────────────────

TEST_CASE("tagging round-trip") {
    rdcss_descriptor desc{};
    atom_t tagged = to_tagged(&desc);
    CHECK(is_rdcss_descriptor(tagged));
    CHECK_FALSE(is_rdcss_descriptor(0));
    CHECK_FALSE(is_rdcss_descriptor(42));
    CHECK(to_descriptor(tagged) == &desc);
}

TEST_CASE("guard holds + target matches → commit") {
    std::atomic<atom_t> guard{100};
    std::atomic<atom_t> target{200};

    rdcss_descriptor desc{
        .guard          = &guard,
        .guard_expected = 100,
        .target         = &target,
        .target_expected = 200,
        .target_desired  = 300
    };

    atom_t result = rdcss(&desc);
    CHECK(result == 200);          // returned old value (success)
    CHECK(target.load() == 300);   // target updated
}

TEST_CASE("guard mismatch → rollback") {
    std::atomic<atom_t> guard{999};  // does NOT match expected
    std::atomic<atom_t> target{200};

    rdcss_descriptor desc{
        .guard          = &guard,
        .guard_expected = 100,
        .target         = &target,
        .target_expected = 200,
        .target_desired  = 300
    };

    atom_t result = rdcss(&desc);
    CHECK(result == 200);          // returned old value (descriptor was installed)
    CHECK(target.load() == 200);   // target unchanged — rolled back
}

TEST_CASE("target already changed → immediate CAS1 failure") {
    std::atomic<atom_t> guard{100};
    std::atomic<atom_t> target{888};  // does NOT match expected

    rdcss_descriptor desc{
        .guard          = &guard,
        .guard_expected = 100,
        .target         = &target,
        .target_expected = 200,
        .target_desired  = 300
    };

    atom_t result = rdcss(&desc);
    CHECK(result == 888);          // returned current value (failure)
    CHECK(target.load() == 888);   // target unchanged
}

TEST_CASE("rdcss_read returns plain value") {
    std::atomic<atom_t> target{42};
    CHECK(rdcss_read(&target) == 42);
}

TEST_CASE("rdcss_read helps manually-installed descriptor") {
    std::atomic<atom_t> guard{100};
    std::atomic<atom_t> target{200};

    rdcss_descriptor desc{
        .guard          = &guard,
        .guard_expected = 100,
        .target         = &target,
        .target_expected = 200,
        .target_desired  = 300
    };

    // Manually install the descriptor (simulating phase 1 of rdcss).
    target.store(to_tagged(&desc), std::memory_order_release);

    // rdcss_read should help complete it and return the committed value.
    atom_t v = rdcss_read(&target);
    CHECK(v == 300);
    CHECK(target.load() == 300);
}

TEST_CASE("rdcss_read helps descriptor with guard mismatch") {
    std::atomic<atom_t> guard{999};  // mismatch
    std::atomic<atom_t> target{200};

    rdcss_descriptor desc{
        .guard          = &guard,
        .guard_expected = 100,
        .target         = &target,
        .target_expected = 200,
        .target_desired  = 300
    };

    // Manually install the descriptor.
    target.store(to_tagged(&desc), std::memory_order_release);

    // rdcss_read should help roll it back and return original value.
    atom_t v = rdcss_read(&target);
    CHECK(v == 200);
    CHECK(target.load() == 200);
}

TEST_CASE("successive operations on same target") {
    std::atomic<atom_t> guard{0};
    std::atomic<atom_t> target{0};

    for (atom_t i = 0; i < 10; ++i) {
        rdcss_descriptor desc{
            .guard          = &guard,
            .guard_expected = 0,
            .target         = &target,
            .target_expected = i * 2,
            .target_desired  = (i + 1) * 2
        };
        atom_t r = rdcss(&desc);
        CHECK(r == i * 2);
        CHECK(target.load() == (i + 1) * 2);
    }
    CHECK(target.load() == 20);
}

// ── Multi-threaded tests ─────────────────────────────────────────────────────

TEST_CASE("concurrent RDCSS increments") {
    constexpr int kThreads = 4;
    constexpr int kIters   = 10000;

    std::atomic<atom_t> guard{0};    // always 0 — guard always holds
    std::atomic<atom_t> target{0};
    std::atomic<int>    total_successes{0};

    auto worker = [&](std::vector<rdcss_descriptor>& descs) {
        int local_successes = 0;
        for (int i = 0; i < kIters; ++i) {
            for (;;) {
                atom_t cur = rdcss_read(&target);

                descs[static_cast<std::size_t>(i)] = rdcss_descriptor{
                    .guard          = &guard,
                    .guard_expected = 0,
                    .target         = &target,
                    .target_expected = cur,
                    .target_desired  = cur + 2   // +2 to stay even
                };

                atom_t r = rdcss(&descs[static_cast<std::size_t>(i)]);
                if (r == cur) {
                    ++local_successes;
                    break;
                }
                // Contention — yield before retry to avoid starvation.
                std::this_thread::yield();
            }
        }
        total_successes.fetch_add(local_successes, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    std::vector<std::vector<rdcss_descriptor>> all_descs(
        static_cast<std::size_t>(kThreads));

    for (int t = 0; t < kThreads; ++t) {
        all_descs[static_cast<std::size_t>(t)].resize(
            static_cast<std::size_t>(kIters));
        threads.emplace_back(worker, std::ref(all_descs[static_cast<std::size_t>(t)]));
    }

    for (auto& th : threads)
        th.join();

    CHECK(total_successes.load() == kThreads * kIters);
    CHECK(target.load() == static_cast<atom_t>(2) * kThreads * kIters);
}

TEST_CASE("guard toggling causes rollbacks") {
    constexpr int kIters = 10000;

    std::atomic<atom_t> guard{0};
    std::atomic<atom_t> target{0};
    std::atomic<bool>   done{false};

    // Toggle guard between 0 and 1.
    std::thread toggler([&] {
        for (int i = 0; !done.load(std::memory_order_relaxed); ++i)
            guard.store(static_cast<atom_t>(i & 1), std::memory_order_release);
    });

    // Attempt RDCSS increments — some will be rolled back due to guard toggle.
    // Only one RDCSS thread, so we can check target after each op to count
    // true commits (rdcss returning target_expected only means the descriptor
    // was installed — the guard may have changed before completion).
    std::vector<rdcss_descriptor> descs(static_cast<std::size_t>(kIters));
    int successes = 0;

    for (int i = 0; i < kIters; ++i) {
        atom_t cur = rdcss_read(&target);
        atom_t desired = cur + 2;

        descs[static_cast<std::size_t>(i)] = rdcss_descriptor{
            .guard          = &guard,
            .guard_expected = 0,
            .target         = &target,
            .target_expected = cur,
            .target_desired  = desired
        };

        (void)rdcss(&descs[static_cast<std::size_t>(i)]);

        // Check whether the commit actually happened.
        if (target.load(std::memory_order_acquire) == desired)
            ++successes;
    }

    done.store(true, std::memory_order_release);
    toggler.join();

    // Target must be a clean (even) value.
    atom_t final_val = target.load();
    CHECK_FALSE(is_rdcss_descriptor(final_val));
    CHECK((final_val & 1u) == 0);
    CHECK(final_val == static_cast<atom_t>(2) * successes);

    // Some operations should have committed.  On fast machines the RDCSS
    // thread may outrun the toggler and succeed on every iteration — that's
    // a valid outcome (guard was 0 each time), so we only require successes > 0.
    CHECK(successes > 0);
}
