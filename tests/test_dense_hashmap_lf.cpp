#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap_lf.hpp>

#include <thread>
#include <vector>

TEST_CASE("dense_hashmap_lf: construction") {
    thetis::dense_hashmap_lf<int, int, 16> m;
    CHECK(m.empty());
    CHECK(m.size() == 0);
    CHECK(m.capacity() == 16);
}

TEST_CASE("dense_hashmap_lf: basic insert/find") {
    thetis::dense_hashmap_lf<int, int, 16> m;

    REQUIRE(m.insert(1, 100));
    REQUIRE(m.insert(2, 200));
    REQUIRE(m.insert(3, 300));
    CHECK(m.size() == 3);

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 100);

    v = m.find(2);
    REQUIRE(v.has_value());
    CHECK(*v == 200);

    v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == 300);

    CHECK_FALSE(m.find(99).has_value());
}

TEST_CASE("dense_hashmap_lf: update existing key") {
    thetis::dense_hashmap_lf<int, int, 8> m;
    REQUIRE(m.insert(1, 100));       // new
    REQUIRE(m.insert(1, 200));       // update (also returns true in lf)

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 200);
}

TEST_CASE("dense_hashmap_lf: erase") {
    thetis::dense_hashmap_lf<int, int, 8> m;
    m.insert(1, 10);
    m.insert(2, 20);
    m.insert(3, 30);

    CHECK(m.contains(2));
    REQUIRE(m.erase(2));
    CHECK_FALSE(m.contains(2));
    CHECK_FALSE(m.erase(2));
}

TEST_CASE("dense_hashmap_lf: insert after erase") {
    thetis::dense_hashmap_lf<int, int, 8> m;
    REQUIRE(m.insert(1, 10));
    REQUIRE(m.insert(2, 20));

    REQUIRE(m.erase(1));
    CHECK_FALSE(m.contains(1));

    REQUIRE(m.insert(3, 30));
    auto v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == 30);
}

TEST_CASE("dense_hashmap_lf: fill to capacity") {
    thetis::dense_hashmap_lf<int, int, 8> m;
    for (int i = 0; i < 8; ++i)
        REQUIRE(m.insert(i, i * 10));
    CHECK(m.size() == 8);

    // No room for new key
    CHECK_FALSE(m.insert(99, 990));
}

TEST_CASE("dense_hashmap_lf: concurrent inserts different keys") {
    thetis::dense_hashmap_lf<int, int, 256> m;
    constexpr int kPerThread = 50;
    constexpr int kThreads = 4;

    auto worker = [&](int base) {
        for (int i = 0; i < kPerThread; ++i)
            m.insert(base + i, (base + i) * 10);
    };

    std::vector<std::thread> threads;
    for (int t = 0; t < kThreads; ++t)
        threads.emplace_back(worker, t * kPerThread);
    for (auto& th : threads)
        th.join();

    // All keys should be findable
    for (int i = 0; i < kThreads * kPerThread; ++i) {
        auto v = m.find(i);
        REQUIRE(v.has_value());
        CHECK(*v == i * 10);
    }
}

TEST_CASE("dense_hashmap_lf: concurrent reads") {
    thetis::dense_hashmap_lf<int, int, 256> m;

    for (int i = 0; i < 100; ++i)
        m.insert(i, i * 10);

    auto reader = [&]() {
        for (int i = 0; i < 100; ++i) {
            auto v = m.find(i);
            REQUIRE(v.has_value());
            CHECK(*v == i * 10);
        }
    };

    std::thread t1(reader);
    std::thread t2(reader);
    std::thread t3(reader);
    t1.join();
    t2.join();
    t3.join();
}

TEST_CASE("dense_hashmap_lf: concurrent insert and read same keys") {
    thetis::dense_hashmap_lf<int, int, 256> m;
    constexpr int kIters = 1000;
    constexpr int kKeys = 10;

    std::atomic<bool> done{false};

    // Writer: repeatedly update keys 0..kKeys-1
    std::thread writer([&] {
        for (int round = 0; round < kIters; ++round) {
            for (int k = 0; k < kKeys; ++k)
                m.insert(k, round);
        }
        done.store(true, std::memory_order_release);
    });

    // Reader: verify any found value is a valid round number
    std::thread reader([&] {
        while (!done.load(std::memory_order_acquire)) {
            for (int k = 0; k < kKeys; ++k) {
                auto v = m.find(k);
                if (v.has_value()) {
                    CHECK(*v >= 0);
                    CHECK(*v < kIters);
                }
            }
        }
    });

    writer.join();
    reader.join();
}

TEST_CASE("dense_hashmap_lf: concurrent insert and erase") {
    thetis::dense_hashmap_lf<int, int, 256> m;
    constexpr int kIters = 500;

    // Insert keys, then erase them, in parallel on disjoint ranges
    auto insert_worker = [&](int base) {
        for (int i = 0; i < kIters; ++i)
            m.insert(base + i, i);
    };

    auto erase_worker = [&](int base) {
        for (int i = 0; i < kIters; ++i)
            m.erase(base + i);
    };

    // First insert everything
    std::thread t1(insert_worker, 0);
    std::thread t2(insert_worker, kIters);
    t1.join();
    t2.join();

    // Then erase everything in parallel
    std::thread t3(erase_worker, 0);
    std::thread t4(erase_worker, kIters);
    t3.join();
    t4.join();

    // Everything should be gone
    for (int i = 0; i < 2 * kIters; ++i) {
        CHECK_FALSE(m.contains(i));
    }
}
