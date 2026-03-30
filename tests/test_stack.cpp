#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/stack.hpp>

using namespace thetis;

TEST_CASE("stack: push and pop LIFO order") {
    stack<int> s;
    s.push(1);
    s.push(2);
    s.push(3);

    CHECK(s.pop() == 3);
    CHECK(s.pop() == 2);
    CHECK(s.pop() == 1);
}

TEST_CASE("stack: pop from empty returns nullopt") {
    stack<int> s;
    CHECK(s.pop() == std::nullopt);

    s.push(42);
    CHECK(s.pop() == 42);
    CHECK(s.pop() == std::nullopt);
}

TEST_CASE("stack: size and empty") {
    stack<int> s;
    CHECK(s.empty());
    CHECK(s.size() == 0);

    s.push(10);
    CHECK_FALSE(s.empty());
    CHECK(s.size() == 1);

    s.push(20);
    CHECK(s.size() == 2);

    s.pop();
    CHECK(s.size() == 1);

    s.pop();
    CHECK(s.empty());
    CHECK(s.size() == 0);
}

TEST_CASE("stack: many elements maintain LIFO") {
    stack<int> s;
    constexpr int N = 1000;

    for (int i = 0; i < N; ++i)
        s.push(i);

    CHECK(s.size() == N);

    for (int i = N - 1; i >= 0; --i)
        CHECK(s.pop() == i);

    CHECK(s.empty());
}
