#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/dense_hashmap.hpp>

#include <string>
#include <thread>

TEST_CASE("dense_hashmap: basic insert/find") {
    thetis::dense_hashmap<int, std::string, 16> m;

    CHECK(m.empty());
    CHECK(m.size() == 0);
    CHECK(m.capacity() == 16);

    REQUIRE(m.insert(1, "one"));
    REQUIRE(m.insert(2, "two"));
    REQUIRE(m.insert(3, "three"));
    CHECK(m.size() == 3);

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == "one");

    v = m.find(2);
    REQUIRE(v.has_value());
    CHECK(*v == "two");

    v = m.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == "three");

    CHECK_FALSE(m.find(99).has_value());
}

TEST_CASE("dense_hashmap: update existing key") {
    thetis::dense_hashmap<int, int, 8> m;
    REQUIRE(m.insert(1, 100));       // new
    CHECK_FALSE(m.insert(1, 200));   // update

    auto v = m.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 200);
    CHECK(m.size() == 1);
}

TEST_CASE("dense_hashmap: erase") {
    thetis::dense_hashmap<int, int, 8> m;
    m.insert(1, 10);
    m.insert(2, 20);
    m.insert(3, 30);

    CHECK(m.contains(2));
    REQUIRE(m.erase(2));
    CHECK_FALSE(m.contains(2));
    CHECK_FALSE(m.erase(2));
    CHECK(m.size() == 2);
}

TEST_CASE("dense_hashmap: fill to capacity") {
    thetis::dense_hashmap<int, int, 8> m;
    for (int i = 0; i < 8; ++i)
        REQUIRE(m.insert(i, i * 10));
    CHECK(m.size() == 8);

    CHECK_FALSE(m.insert(99, 990));
}

TEST_CASE("dense_hashmap: tombstone reuse") {
    thetis::dense_hashmap<int, int, 4> m;

    m.insert(1, 10);
    m.insert(2, 20);
    CHECK(m.size() == 2);

    m.erase(1);
    CHECK(m.size() == 1);

    REQUIRE(m.insert(3, 30));
    CHECK(m.size() == 2);
    CHECK(m.find(3).has_value());
}

TEST_CASE("dense_hashmap: concurrent reads") {
    thetis::dense_hashmap<int, int, 256> m;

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
