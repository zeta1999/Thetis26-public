#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/detail/atomic_mcas.hpp>
#include <thetis/detail/atomic_rdcss.hpp>

#include <algorithm>
#include <atomic>
#include <thread>
#include <vector>

using namespace thetis;
using namespace thetis::mcas_detail;

// NOTE: All values stored in MCAS-participating locations must have bits 0-1
// clear (multiples of 4).  Bit 0 = RDCSS tag, bit 1 = MCAS tag.

// =============================================================================
// Step 1.1-1.2 — Pointer tagging and descriptor
// =============================================================================

TEST_CASE("mcas: descriptor alignment") {
    mcas_descriptor desc;
    auto ptr = reinterpret_cast<std::uintptr_t>(&desc);
    CHECK((ptr & 3u) == 0);
}

TEST_CASE("mcas: tag/untag round-trip") {
    mcas_descriptor desc;
    atom_t tagged = to_mcas_tagged(&desc);
    CHECK(is_mcas_descriptor(tagged));
    CHECK_FALSE(is_rdcss_descriptor(tagged));
    CHECK(to_mcas_descriptor(tagged) == &desc);
}

TEST_CASE("mcas: plain values are not MCAS descriptors") {
    CHECK_FALSE(is_mcas_descriptor(0));
    CHECK_FALSE(is_mcas_descriptor(1));
    CHECK_FALSE(is_mcas_descriptor(4));
    CHECK_FALSE(is_mcas_descriptor(100));
    CHECK(is_mcas_descriptor(2));
    CHECK(is_mcas_descriptor(6));
}

TEST_CASE("mcas: RDCSS and MCAS tags are independent") {
    mcas_descriptor mdesc;
    rdcss_descriptor rdesc{};
    atom_t mcas_tag = to_mcas_tagged(&mdesc);
    atom_t rdcss_tag = to_tagged(&rdesc);
    CHECK(is_mcas_descriptor(mcas_tag));
    CHECK_FALSE(is_rdcss_descriptor(mcas_tag));
    CHECK(is_rdcss_descriptor(rdcss_tag));
    CHECK_FALSE(is_mcas_descriptor(rdcss_tag));
}

TEST_CASE("mcas: multiple descriptors tag/untag correctly") {
    mcas_descriptor descs[4];
    for (int i = 0; i < 4; ++i) {
        atom_t tagged = to_mcas_tagged(&descs[i]);
        CHECK(is_mcas_descriptor(tagged));
        CHECK(to_mcas_descriptor(tagged) == &descs[i]);
    }
}

TEST_CASE("mcas: descriptor fields initialize correctly") {
    mcas_descriptor desc;
    CHECK(desc.status.load() == kUndecided);
    CHECK(desc.entries == nullptr);
    CHECK(desc.count == 0);
}

// =============================================================================
// Step 1.3 — release phase (via mcas_detail::release)
// =============================================================================

TEST_CASE("mcas release: succeeded writes desired") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};
    mcas_entry entries[2] = {{&a, 100, 104}, {&b, 200, 204}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 2;
    atom_t tag = to_mcas_tagged(&desc);
    a.store(tag, std::memory_order_relaxed);
    b.store(tag, std::memory_order_relaxed);
    desc.status.store(kSucceeded, std::memory_order_release);
    mcas_detail::release(&desc);
    CHECK(a.load() == 104);
    CHECK(b.load() == 204);
}

TEST_CASE("mcas release: failed restores expected") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};
    mcas_entry entries[2] = {{&a, 100, 104}, {&b, 200, 204}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 2;
    atom_t tag = to_mcas_tagged(&desc);
    a.store(tag, std::memory_order_relaxed);
    b.store(tag, std::memory_order_relaxed);
    desc.status.store(kFailed, std::memory_order_release);
    mcas_detail::release(&desc);
    CHECK(a.load() == 100);
    CHECK(b.load() == 200);
}

TEST_CASE("mcas release: idempotent") {
    std::atomic<atom_t> a{0};
    mcas_entry entries[1] = {{&a, 0, 44}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 1;
    a.store(to_mcas_tagged(&desc), std::memory_order_relaxed);
    desc.status.store(kSucceeded, std::memory_order_release);
    mcas_detail::release(&desc);
    CHECK(a.load() == 44);
    mcas_detail::release(&desc);
    CHECK(a.load() == 44);
}

TEST_CASE("mcas release: partial install") {
    std::atomic<atom_t> a{0};
    std::atomic<atom_t> b{200};
    mcas_entry entries[2] = {{&a, 0, 44}, {&b, 200, 204}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 2;
    a.store(to_mcas_tagged(&desc), std::memory_order_relaxed);
    // b NOT tagged
    desc.status.store(kFailed, std::memory_order_release);
    mcas_detail::release(&desc);
    CHECK(a.load() == 0);
    CHECK(b.load() == 200);
}

// =============================================================================
// Step 1.4 — mcas_read
// =============================================================================

TEST_CASE("mcas_read: plain value") {
    std::atomic<atom_t> a{44};
    CHECK(mcas_read(&a) == 44);
}

TEST_CASE("mcas_read: helps MCAS succeeded") {
    std::atomic<atom_t> a{0};
    mcas_entry entries[1] = {{&a, 0, 88}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 1;
    a.store(to_mcas_tagged(&desc), std::memory_order_relaxed);
    desc.status.store(kSucceeded, std::memory_order_release);
    CHECK(mcas_read(&a) == 88);
}

TEST_CASE("mcas_read: helps MCAS failed") {
    std::atomic<atom_t> a{0};
    mcas_entry entries[1] = {{&a, 56, 96}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 1;
    a.store(to_mcas_tagged(&desc), std::memory_order_relaxed);
    desc.status.store(kFailed, std::memory_order_release);
    CHECK(mcas_read(&a) == 56);
}

TEST_CASE("mcas_read: helps RDCSS") {
    std::atomic<atom_t> guard{8};
    std::atomic<atom_t> target{20};
    rdcss_descriptor rdesc;
    rdesc.guard = &guard;
    rdesc.guard_expected = 8;
    rdesc.target = &target;
    rdesc.target_expected = 20;
    rdesc.target_desired = 28;
    target.store(to_tagged(&rdesc), std::memory_order_relaxed);
    atom_t val = mcas_read(&target);
    CHECK(val == 28);
    CHECK_FALSE(is_rdcss_descriptor(val));
    CHECK_FALSE(is_mcas_descriptor(val));
}

// =============================================================================
// Step 1.5 — mcas() full operation
// =============================================================================

TEST_CASE("mcas: single-word success") {
    std::atomic<atom_t> a{100};
    mcas_entry entries[1] = {{&a, 100, 200}};
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 1;
    CHECK(mcas(&desc));
    CHECK(a.load() == 200);
}

TEST_CASE("mcas: single-word failure (wrong expected)") {
    std::atomic<atom_t> a{100};
    mcas_entry entries[1] = {{&a, 200, 300}};  // expected=200 but actual=100
    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 1;
    CHECK_FALSE(mcas(&desc));
    CHECK(a.load() == 100);  // unchanged
}

TEST_CASE("mcas: 2-word success") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};

    // Sort by address
    mcas_entry entries[2];
    if (&a < &b) {
        entries[0] = {&a, 100, 104};
        entries[1] = {&b, 200, 204};
    } else {
        entries[0] = {&b, 200, 204};
        entries[1] = {&a, 100, 104};
    }

    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 2;

    CHECK(mcas(&desc));
    CHECK(a.load() == 104);
    CHECK(b.load() == 204);
}

TEST_CASE("mcas: 2-word failure (second word wrong)") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};

    mcas_entry entries[2];
    if (&a < &b) {
        entries[0] = {&a, 100, 104};
        entries[1] = {&b, 300, 304};  // expected=300, actual=200 → fail
    } else {
        entries[0] = {&b, 300, 304};
        entries[1] = {&a, 100, 104};
    }

    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 2;

    CHECK_FALSE(mcas(&desc));
    CHECK(a.load() == 100);  // rolled back
    CHECK(b.load() == 200);  // unchanged
}

TEST_CASE("mcas: 3-word success") {
    std::atomic<atom_t> a{4};
    std::atomic<atom_t> b{8};
    std::atomic<atom_t> c{12};

    // Sort by address
    std::atomic<atom_t>* ptrs[3] = {&a, &b, &c};
    atom_t exps[3] = {4, 8, 12};
    atom_t dess[3] = {40, 80, 120};

    // Simple bubble sort by address
    for (int i = 0; i < 3; ++i)
        for (int j = i + 1; j < 3; ++j)
            if (ptrs[j] < ptrs[i]) {
                std::swap(ptrs[i], ptrs[j]);
                std::swap(exps[i], exps[j]);
                std::swap(dess[i], dess[j]);
            }

    mcas_entry entries[3] = {
        {ptrs[0], exps[0], dess[0]},
        {ptrs[1], exps[1], dess[1]},
        {ptrs[2], exps[2], dess[2]},
    };

    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 3;

    CHECK(mcas(&desc));
    CHECK(a.load() == 40);
    CHECK(b.load() == 80);
    CHECK(c.load() == 120);
}

TEST_CASE("mcas: 4-word success") {
    std::atomic<atom_t> w[4];
    for (int i = 0; i < 4; ++i)
        w[i].store(static_cast<atom_t>(i * 4), std::memory_order_relaxed);

    // Build entries sorted by address
    struct idx_entry { int idx; std::atomic<atom_t>* ptr; };
    idx_entry idxs[4];
    for (int i = 0; i < 4; ++i) idxs[i] = {i, &w[i]};
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j)
            if (idxs[j].ptr < idxs[i].ptr)
                std::swap(idxs[i], idxs[j]);

    mcas_entry entries[4];
    for (int i = 0; i < 4; ++i)
        entries[i] = {idxs[i].ptr,
                      static_cast<atom_t>(idxs[i].idx * 4),
                      static_cast<atom_t>(idxs[i].idx * 4 + 400)};

    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 4;

    CHECK(mcas(&desc));
    for (int i = 0; i < 4; ++i)
        CHECK(w[i].load() == static_cast<atom_t>(i * 4 + 400));
}

TEST_CASE("mcas: 3-word failure (first word wrong)") {
    std::atomic<atom_t> a{4};
    std::atomic<atom_t> b{8};
    std::atomic<atom_t> c{12};

    std::atomic<atom_t>* ptrs[3] = {&a, &b, &c};
    atom_t exps[3] = {4, 8, 12};
    atom_t dess[3] = {40, 80, 120};

    for (int i = 0; i < 3; ++i)
        for (int j = i + 1; j < 3; ++j)
            if (ptrs[j] < ptrs[i]) {
                std::swap(ptrs[i], ptrs[j]);
                std::swap(exps[i], exps[j]);
                std::swap(dess[i], dess[j]);
            }

    // Corrupt the first entry's expected value
    exps[0] = 9999;

    mcas_entry entries[3] = {
        {ptrs[0], exps[0], dess[0]},
        {ptrs[1], exps[1], dess[1]},
        {ptrs[2], exps[2], dess[2]},
    };

    mcas_descriptor desc;
    desc.entries = entries;
    desc.count = 3;

    CHECK_FALSE(mcas(&desc));
    // All values should be unchanged
    CHECK(a.load() == 4);
    CHECK(b.load() == 8);
    CHECK(c.load() == 12);
}

TEST_CASE("mcas: sequential 2-word MCAS operations") {
    std::atomic<atom_t> a{0};
    std::atomic<atom_t> b{0};

    // First: set both to 100, 200
    {
        mcas_entry entries[2];
        if (&a < &b) {
            entries[0] = {&a, 0, 100};
            entries[1] = {&b, 0, 200};
        } else {
            entries[0] = {&b, 0, 200};
            entries[1] = {&a, 0, 100};
        }
        mcas_descriptor desc;
        desc.entries = entries;
        desc.count = 2;
        CHECK(mcas(&desc));
    }
    CHECK(a.load() == 100);
    CHECK(b.load() == 200);

    // Second: update both to 104, 204
    {
        mcas_entry entries[2];
        if (&a < &b) {
            entries[0] = {&a, 100, 104};
            entries[1] = {&b, 200, 204};
        } else {
            entries[0] = {&b, 200, 204};
            entries[1] = {&a, 100, 104};
        }
        mcas_descriptor desc;
        desc.entries = entries;
        desc.count = 2;
        CHECK(mcas(&desc));
    }
    CHECK(a.load() == 104);
    CHECK(b.load() == 204);

    // Third: fail (wrong expected for b)
    {
        mcas_entry entries[2];
        if (&a < &b) {
            entries[0] = {&a, 104, 108};
            entries[1] = {&b, 0, 4};  // wrong expected
        } else {
            entries[0] = {&b, 0, 4};
            entries[1] = {&a, 104, 108};
        }
        mcas_descriptor desc;
        desc.entries = entries;
        desc.count = 2;
        CHECK_FALSE(mcas(&desc));
    }
    CHECK(a.load() == 104);  // unchanged
    CHECK(b.load() == 204);  // unchanged
}

// =============================================================================
// Step 1.6 — Concurrent stress tests
// =============================================================================

// Helper: sort entries by address (required by mcas).
static void sort_entries(mcas_entry* entries, std::size_t n) {
    std::sort(entries, entries + n, [](const mcas_entry& a, const mcas_entry& b) {
        return a.addr < b.addr;
    });
}

// Concurrent tests heap-allocate descriptors and entries because a helper
// thread may still hold a pointer to a descriptor after the owning thread's
// mcas() returns.  No reclamation — same policy as skip list nodes.

TEST_CASE("mcas concurrent: 4 threads, 2-word MCAS on overlapping pairs") {
    constexpr int kIters = 50000;
    constexpr int kThreads = 4;

    std::atomic<atom_t> x{0};
    std::atomic<atom_t> y{0};

    std::atomic<int> total_success{0};

    auto worker = [&](int tid) {
        int successes = 0;
        for (int i = 0; i < kIters; ++i) {
            atom_t cur_x = mcas_read(&x);
            atom_t cur_y = mcas_read(&y);

            atom_t new_x = static_cast<atom_t>((tid + 1) * 4);
            atom_t new_y = static_cast<atom_t>((tid + 1) * 400);

            auto* entries = new mcas_entry[2]{{&x, cur_x, new_x}, {&y, cur_y, new_y}};
            sort_entries(entries, 2);

            auto* desc = new mcas_descriptor;
            desc->entries = entries;
            desc->count = 2;

            if (mcas(desc))
                ++successes;
            // Intentionally leaked — helpers may still reference desc.
        }
        total_success.fetch_add(successes, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    atom_t fx = x.load();
    atom_t fy = y.load();
    CHECK_FALSE(is_mcas_descriptor(fx));
    CHECK_FALSE(is_rdcss_descriptor(fx));
    CHECK_FALSE(is_mcas_descriptor(fy));
    CHECK_FALSE(is_rdcss_descriptor(fy));

    CHECK(total_success.load() > 0);

    MESSAGE("  [mcas 4T 2-word] " << total_success.load() << " / "
            << kIters * kThreads << " succeeded");
}

TEST_CASE("mcas concurrent: 4 threads, 3-word MCAS with contention") {
    constexpr int kIters = 20000;
    constexpr int kThreads = 4;

    std::atomic<atom_t> a{0};
    std::atomic<atom_t> b{0};
    std::atomic<atom_t> c{0};

    std::atomic<int> total_success{0};

    auto worker = [&](int tid) {
        int successes = 0;
        for (int i = 0; i < kIters; ++i) {
            atom_t ca = mcas_read(&a);
            atom_t cb = mcas_read(&b);
            atom_t cc = mcas_read(&c);

            atom_t val = static_cast<atom_t>((tid + 1) * 4);

            auto* entries = new mcas_entry[3]{{&a, ca, val}, {&b, cb, val}, {&c, cc, val}};
            sort_entries(entries, 3);

            auto* desc = new mcas_descriptor;
            desc->entries = entries;
            desc->count = 3;

            if (mcas(desc))
                ++successes;
        }
        total_success.fetch_add(successes, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    // Linearizability: a == b == c after completion.
    atom_t fa = a.load();
    atom_t fb = b.load();
    atom_t fc = c.load();

    CHECK_FALSE(is_mcas_descriptor(fa));
    CHECK_FALSE(is_mcas_descriptor(fb));
    CHECK_FALSE(is_mcas_descriptor(fc));

    CHECK(fa == fb);
    CHECK(fb == fc);

    CHECK(total_success.load() > 0);

    MESSAGE("  [mcas 4T 3-word] " << total_success.load() << " / "
            << kIters * kThreads << " succeeded, final=" << fa);
}

TEST_CASE("mcas concurrent: linearizability — 2-word consistent pairs") {
    constexpr int kIters = 30000;
    constexpr int kThreads = 4;

    std::atomic<atom_t> x{0};
    std::atomic<atom_t> y{0};

    std::atomic<bool> violation{false};

    auto worker = [&](int tid) {
        for (int i = 0; i < kIters; ++i) {
            atom_t cx = mcas_read(&x);
            atom_t cy = mcas_read(&y);

            atom_t new_val = static_cast<atom_t>((tid * kIters + i) * 4 + 4);

            auto* entries = new mcas_entry[2]{{&x, cx, new_val}, {&y, cy, new_val}};
            sort_entries(entries, 2);

            auto* desc = new mcas_descriptor;
            desc->entries = entries;
            desc->count = 2;

            (void)mcas(desc);
        }
    };

    // Reader thread: continuously verify mcas_read returns plain values.
    std::atomic<bool> stop{false};
    std::thread reader([&] {
        while (!stop.load(std::memory_order_relaxed)) {
            atom_t rx = mcas_read(&x);
            atom_t ry = mcas_read(&y);
            if (is_mcas_descriptor(rx) || is_mcas_descriptor(ry) ||
                is_rdcss_descriptor(rx) || is_rdcss_descriptor(ry)) {
                violation.store(true, std::memory_order_relaxed);
            }
        }
    });

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    stop.store(true, std::memory_order_relaxed);
    reader.join();

    CHECK_FALSE(violation.load());

    // Final state: x == y.
    atom_t fx = x.load();
    atom_t fy = y.load();
    CHECK(fx == fy);

    MESSAGE("  [mcas linearizability] final x=y=" << fx);
}

// =============================================================================
// Step 1.7 — Convenience wrapper tests
// =============================================================================

TEST_CASE("mcas convenience: 2-word success") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};

    std::atomic<atom_t>* addrs[]   = {&a, &b};
    atom_t               expected[] = {100, 200};
    atom_t               desired[]  = {104, 204};

    CHECK(mcas(addrs, expected, desired, 2));
    CHECK(a.load() == 104);
    CHECK(b.load() == 204);
}

TEST_CASE("mcas convenience: 2-word failure") {
    std::atomic<atom_t> a{100};
    std::atomic<atom_t> b{200};

    std::atomic<atom_t>* addrs[]   = {&a, &b};
    atom_t               expected[] = {100, 999};  // b mismatch
    atom_t               desired[]  = {104, 204};

    CHECK_FALSE(mcas(addrs, expected, desired, 2));
    CHECK(a.load() == 100);  // unchanged
    CHECK(b.load() == 200);  // unchanged
}

TEST_CASE("mcas convenience: 3-word via arrays") {
    std::atomic<atom_t> x{0};
    std::atomic<atom_t> y{0};
    std::atomic<atom_t> z{0};

    std::atomic<atom_t>* addrs[]   = {&z, &x, &y};  // unsorted — wrapper sorts
    atom_t               expected[] = {0, 0, 0};
    atom_t               desired[]  = {12, 4, 8};

    CHECK(mcas(addrs, expected, desired, 3));
    CHECK(x.load() == 4);
    CHECK(y.load() == 8);
    CHECK(z.load() == 12);
}

TEST_CASE("mcas convenience: concurrent 4-thread stress") {
    constexpr int kIters = 20000;
    constexpr int kThreads = 4;

    std::atomic<atom_t> a{0};
    std::atomic<atom_t> b{0};

    std::atomic<int> total_success{0};

    auto worker = [&](int tid) {
        int successes = 0;
        for (int i = 0; i < kIters; ++i) {
            atom_t ca = mcas_read(&a);
            atom_t cb = mcas_read(&b);
            atom_t val = static_cast<atom_t>((tid + 1) * 4);

            std::atomic<atom_t>* addrs[]   = {&a, &b};
            atom_t               expected[] = {ca, cb};
            atom_t               desired[]  = {val, val};

            if (mcas(addrs, expected, desired, 2))
                ++successes;
        }
        total_success.fetch_add(successes, std::memory_order_relaxed);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t);
    for (auto& th : threads)
        th.join();

    atom_t fa = a.load();
    atom_t fb = b.load();
    CHECK(fa == fb);  // linearizability
    CHECK(total_success.load() > 0);

    MESSAGE("  [mcas convenience 4T] " << total_success.load() << " / "
            << kIters * kThreads << " succeeded");
}
