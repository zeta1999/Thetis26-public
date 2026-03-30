#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/ring_buffer.hpp>

#include <string>
#include <thread>
#include <vector>

TEST_CASE("ring_buffer: basic push/pop") {
    thetis::ring_buffer<int, 4> rb;

    CHECK(rb.empty());
    CHECK_FALSE(rb.full());
    CHECK(rb.size() == 0);
    CHECK(rb.capacity() == 4);

    REQUIRE(rb.try_push(10));
    REQUIRE(rb.try_push(20));
    REQUIRE(rb.try_push(30));
    REQUIRE(rb.try_push(40));
    CHECK(rb.full());
    CHECK(rb.size() == 4);

    // Push on full should fail
    CHECK_FALSE(rb.try_push(50));

    // Pop in FIFO order
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 10);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 20);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 30);

    v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == 40);

    // Pop on empty should fail
    CHECK_FALSE(rb.try_pop().has_value());
    CHECK(rb.empty());
}

TEST_CASE("ring_buffer: wraparound") {
    thetis::ring_buffer<int, 4> rb;

    for (int round = 0; round < 2; ++round) {
        for (int i = 0; i < 4; ++i)
            REQUIRE(rb.try_push(round * 100 + i));
        CHECK(rb.full());
        for (int i = 0; i < 4; ++i) {
            auto v = rb.try_pop();
            REQUIRE(v.has_value());
            CHECK(*v == round * 100 + i);
        }
        CHECK(rb.empty());
    }
}

TEST_CASE("ring_buffer: move semantics") {
    thetis::ring_buffer<std::string, 2> rb;
    std::string s = "hello";
    REQUIRE(rb.try_push(std::move(s)));
    auto v = rb.try_pop();
    REQUIRE(v.has_value());
    CHECK(*v == "hello");
}

TEST_CASE("ring_buffer: multi-threaded producer-consumer") {
    constexpr int kItems = 10000;
    thetis::ring_buffer<int, 1024> rb;

    std::thread producer([&] {
        for (int i = 0; i < kItems; ++i) {
            while (!rb.try_push(i)) {}
        }
    });

    std::vector<int> consumed;
    consumed.reserve(kItems);

    std::thread consumer([&] {
        while (static_cast<int>(consumed.size()) < kItems) {
            auto v = rb.try_pop();
            if (v.has_value())
                consumed.push_back(*v);
        }
    });

    producer.join();
    consumer.join();

    REQUIRE(static_cast<int>(consumed.size()) == kItems);
    for (int i = 0; i < kItems; ++i)
        CHECK(consumed[static_cast<std::size_t>(i)] == i);
}
