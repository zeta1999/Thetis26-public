#if defined(__GNUC__) || defined(__clang__)
# pragma GCC diagnostic ignored "-Wpedantic"
#endif

#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/atomic.hpp"

using namespace thetis;

TEST_CASE("cas2 strong: success") {
    alignas(16) atom_big_t val = atom_join(0xDEAD, 0xBEEF);
    atom_big_t exp = atom_join(0xDEAD, 0xBEEF);
    atom_big_t des = atom_join(0xCAFE, 0xBABE);

    REQUIRE(cas2(&val, exp, des));
    CHECK(val == des);
}

TEST_CASE("cas2 strong: failure") {
    alignas(16) atom_big_t val = atom_join(0xCAFE, 0xBABE);
    atom_big_t exp = atom_join(0x1111, 0x2222);
    atom_big_t des = atom_join(0, 0);

    REQUIRE_FALSE(cas2(&val, exp, des));
    CHECK(exp == val);             // expected updated to current value
    CHECK(val == atom_join(0xCAFE, 0xBABE)); // val unchanged
}

TEST_CASE("cas2_weak: loop until success") {
    alignas(16) atom_big_t val = atom_join(0xAAAA, 0xBBBB);
    atom_big_t exp = val;
    atom_big_t des = atom_join(0x1111, 0x2222);

    while (!cas2_weak(&val, exp, des))
        ;
    CHECK(val == des);
}

TEST_CASE("store2 / load2 round-trip") {
    alignas(16) atom_big_t val{};
    store2(&val, atom_join(0x1234, 0x5678));
    atom_big_t loaded = load2(&val);
    CHECK(atom_high(loaded) == 0x1234);
    CHECK(atom_low(loaded)  == 0x5678);
}

TEST_CASE("load2_atomic") {
    alignas(16) atom_big_t val{};
    store2(&val, atom_join(0x1234, 0x5678));
    CHECK(load2_atomic(&val) == atom_join(0x1234, 0x5678));
}

TEST_CASE("store2_atomic") {
    alignas(16) atom_big_t val{};
    store2_atomic(&val, atom_join(0x9999, 0x8888));
    CHECK(load2_atomic(&val) == atom_join(0x9999, 0x8888));
}

TEST_CASE("fetch_and2") {
    alignas(16) atom_big_t val{};
    store2(&val, atom_join(0xFF00, 0x00FF));
    atom_big_t old = fetch_and2(&val, atom_join(0x0F0F, 0x0F0F));
    CHECK(old == atom_join(0xFF00, 0x00FF));
    CHECK(load2(&val) == atom_join(0x0F00, 0x000F));
}

TEST_CASE("fetch_or2") {
    alignas(16) atom_big_t val{};
    store2(&val, atom_join(0x0F00, 0x000F));
    atom_big_t old = fetch_or2(&val, atom_join(0xF000, 0xF000));
    CHECK(old == atom_join(0x0F00, 0x000F));
    CHECK(load2(&val) == atom_join(0xFF00, 0xF00F));
}

TEST_CASE("backoff and cpu_pause") {
    backoff bo;
    for (int i = 0; i < 20; ++i)
        bo();
    bo.reset();
    cpu_pause();
}

TEST_CASE("compile-time constants") {
#if UINTPTR_MAX == 0xFFFFFFFF  // 32-bit (e.g. RV32)
    static_assert(kAtomWidth    == 32);
    static_assert(kAtomBigWidth == 64);
    static_assert(sizeof(atom_t)     == 4);
    static_assert(sizeof(atom_big_t) == 8);
    static_assert(alignof(atom_big_aligned) == 8);
    static_assert(kCacheBytes == 64);
#else  // 64-bit
    static_assert(kAtomWidth    == 64);
    static_assert(kAtomBigWidth == 128);
    static_assert(sizeof(atom_t)     == 8);
    static_assert(sizeof(atom_big_t) == 16);
    static_assert(alignof(atom_big_aligned) == 16);
    static_assert(kCacheBytes == 128);
#endif
}
