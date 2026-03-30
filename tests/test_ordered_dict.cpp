#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ordered_dict.hpp>

#include <string>
#include <thread>

TEST_CASE("ordered_dict: basic insert/find") {
    thetis::ordered_dict<int, std::string> d;

    CHECK(d.empty());
    CHECK(d.size() == 0);

    REQUIRE(d.insert(3, "three"));
    REQUIRE(d.insert(1, "one"));
    REQUIRE(d.insert(2, "two"));
    CHECK(d.size() == 3);

    auto v = d.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == "one");

    v = d.find(2);
    REQUIRE(v.has_value());
    CHECK(*v == "two");

    v = d.find(3);
    REQUIRE(v.has_value());
    CHECK(*v == "three");

    CHECK_FALSE(d.find(99).has_value());
}

TEST_CASE("ordered_dict: update existing key") {
    thetis::ordered_dict<int, int> d;
    REQUIRE(d.insert(1, 100));       // new insert
    CHECK_FALSE(d.insert(1, 200));   // update

    auto v = d.find(1);
    REQUIRE(v.has_value());
    CHECK(*v == 200);
    CHECK(d.size() == 1);
}

TEST_CASE("ordered_dict: erase") {
    thetis::ordered_dict<int, int> d;
    d.insert(1, 10);
    d.insert(2, 20);
    d.insert(3, 30);

    CHECK(d.contains(2));
    REQUIRE(d.erase(2));
    CHECK_FALSE(d.contains(2));
    CHECK_FALSE(d.erase(2));
    CHECK(d.size() == 2);
}

TEST_CASE("ordered_dict: contains") {
    thetis::ordered_dict<std::string, int> d;
    d.insert("a", 1);
    CHECK(d.contains("a"));
    CHECK_FALSE(d.contains("b"));
}

TEST_CASE("ordered_dict: multi-threaded stress") {
    constexpr int kItems = 5000;
    thetis::ordered_dict<int, int> d;

    auto writer = [&](int start) {
        for (int i = start; i < start + kItems; ++i)
            d.insert(i, i * 10);
    };

    std::thread t1(writer, 0);
    std::thread t2(writer, kItems);
    t1.join();
    t2.join();

    CHECK(d.size() == static_cast<std::size_t>(kItems * 2));

    auto reader = [&](int start) {
        for (int i = start; i < start + kItems; ++i) {
            auto v = d.find(i);
            REQUIRE(v.has_value());
            CHECK(*v == i * 10);
        }
    };

    std::thread r1(reader, 0);
    std::thread r2(reader, kItems);
    r1.join();
    r2.join();
}
