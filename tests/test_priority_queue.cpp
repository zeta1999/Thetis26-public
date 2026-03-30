#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/priority_queue.hpp>

using namespace thetis;

TEST_CASE("priority_queue: insert and delete_min returns ascending order") {
    priority_queue<int, int> pq;
    pq.insert(5, 50);
    pq.insert(1, 10);
    pq.insert(3, 30);
    pq.insert(2, 20);
    pq.insert(4, 40);

    for (int i = 1; i <= 5; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == i);
        CHECK(r->second == i * 10);
    }
}

TEST_CASE("priority_queue: delete_min on empty returns nullopt") {
    priority_queue<int, int> pq;
    CHECK(pq.delete_min() == std::nullopt);

    pq.insert(42, 1);
    CHECK(pq.delete_min().has_value());
    CHECK(pq.delete_min() == std::nullopt);
}

TEST_CASE("priority_queue: peek_min") {
    priority_queue<int, int> pq;
    CHECK(pq.peek_min() == std::nullopt);

    pq.insert(3, 30);
    pq.insert(1, 10);
    pq.insert(2, 20);

    auto r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 1);
    CHECK(r->second == 10);

    // Peek doesn't remove.
    CHECK(pq.size() == 3);

    // After deleting min, peek returns next.
    pq.delete_min();
    r = pq.peek_min();
    REQUIRE(r.has_value());
    CHECK(r->first == 2);
}

TEST_CASE("priority_queue: size and empty") {
    priority_queue<int, int> pq;
    CHECK(pq.empty());
    CHECK(pq.size() == 0);

    pq.insert(1, 10);
    CHECK_FALSE(pq.empty());
    CHECK(pq.size() == 1);

    pq.insert(2, 20);
    CHECK(pq.size() == 2);

    pq.delete_min();
    CHECK(pq.size() == 1);

    pq.delete_min();
    CHECK(pq.empty());
}

TEST_CASE("priority_queue: duplicate keys") {
    priority_queue<int, int> pq;
    pq.insert(1, 100);
    pq.insert(1, 200);
    pq.insert(1, 300);

    CHECK(pq.size() == 3);

    // All three have key=1, order among duplicates is unspecified.
    for (int i = 0; i < 3; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == 1);
    }
    CHECK(pq.empty());
}

TEST_CASE("priority_queue: 1000 random priorities") {
    priority_queue<int, int> pq;
    constexpr int N = 1000;

    // Insert in reverse order.
    for (int i = N; i > 0; --i)
        pq.insert(i, i * 10);

    CHECK(pq.size() == N);

    // Should come out in ascending order.
    for (int i = 1; i <= N; ++i) {
        auto r = pq.delete_min();
        REQUIRE(r.has_value());
        CHECK(r->first == i);
    }
    CHECK(pq.empty());
}
