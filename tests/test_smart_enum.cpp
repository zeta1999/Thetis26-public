#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include <thetis/smart_enum.hpp>

#include <string>

// ── Test enums ─────────────────────────────────────────────────

enum class Color { Red, Green, Blue };

enum class Flags : unsigned { None = 0, Read = 1, Write = 2, Exec = 4 };

enum class Offset : int { Back2 = -2, Back1 = -1, Zero = 0, Fwd1 = 1 };

enum Season { kSpring, kSummer, kAutumn, kWinter };

enum class Empty : int {};

enum class Single { Only = 42 };

enum class Wide { Lo = -200, Hi = 500 };
template <> struct thetis::enum_range<Wide> {
    static constexpr int min = -250;
    static constexpr int max =  550;
};

// ── enum_count ─────────────────────────────────────────────────

TEST_CASE("enum_count") {
    CHECK(thetis::enum_count<Color>()  == 3);
    CHECK(thetis::enum_count<Flags>()  == 4);
    CHECK(thetis::enum_count<Offset>() == 4);
    CHECK(thetis::enum_count<Season>() == 4);
    CHECK(thetis::enum_count<Empty>()  == 0);
    CHECK(thetis::enum_count<Single>() == 1);
    CHECK(thetis::enum_count<Wide>()   == 2);
}

// ── enum_values ordering ───────────────────────────────────────

TEST_CASE("enum_values: ordering by integer value") {
    SUBCASE("Color") {
        const auto& v = thetis::enum_values<Color>();
        REQUIRE(v.size() == 3);
        CHECK(v[0] == Color::Red);
        CHECK(v[1] == Color::Green);
        CHECK(v[2] == Color::Blue);
    }
    SUBCASE("Offset: negative values first") {
        const auto& v = thetis::enum_values<Offset>();
        REQUIRE(v.size() == 4);
        CHECK(v[0] == Offset::Back2);
        CHECK(v[1] == Offset::Back1);
        CHECK(v[2] == Offset::Zero);
        CHECK(v[3] == Offset::Fwd1);
    }
    SUBCASE("Single") {
        const auto& v = thetis::enum_values<Single>();
        REQUIRE(v.size() == 1);
        CHECK(v[0] == Single::Only);
    }
}

// ── enum_names format ──────────────────────────────────────────

TEST_CASE("enum_names: scoped enums use Type::Value format") {
    const auto& n = thetis::enum_names<Color>();
    REQUIRE(n.size() == 3);
    CHECK(n[0] == "Color::Red");
    CHECK(n[1] == "Color::Green");
    CHECK(n[2] == "Color::Blue");
}

TEST_CASE("enum_names: unscoped enums use bare name") {
    const auto& n = thetis::enum_names<Season>();
    REQUIRE(n.size() == 4);
    CHECK(n[0] == "kSpring");
    CHECK(n[1] == "kSummer");
    CHECK(n[2] == "kAutumn");
    CHECK(n[3] == "kWinter");
}

// ── enum_name valid + invalid ──────────────────────────────────

TEST_CASE("enum_name: valid values") {
    CHECK(thetis::enum_name(Color::Red)   == "Color::Red");
    CHECK(thetis::enum_name(Color::Green) == "Color::Green");
    CHECK(thetis::enum_name(Color::Blue)  == "Color::Blue");
    CHECK(thetis::enum_name(Offset::Back2) == "Offset::Back2");
    CHECK(thetis::enum_name(Single::Only)  == "Single::Only");
}

TEST_CASE("enum_name: invalid value returns empty") {
    CHECK(thetis::enum_name(static_cast<Color>(42)).empty());
    CHECK(thetis::enum_name(static_cast<Flags>(99)).empty());
}

// ── enum_cast ──────────────────────────────────────────────────

TEST_CASE("enum_cast: valid name") {
    auto v = thetis::enum_cast<Color>("Color::Blue");
    REQUIRE(v.has_value());
    CHECK(*v == Color::Blue);
}

TEST_CASE("enum_cast: invalid name") {
    CHECK_FALSE(thetis::enum_cast<Color>("Purple").has_value());
    CHECK_FALSE(thetis::enum_cast<Color>("").has_value());
}

TEST_CASE("enum_cast: unscoped enum") {
    auto v = thetis::enum_cast<Season>("kAutumn");
    REQUIRE(v.has_value());
    CHECK(*v == kAutumn);
}

// ── enum_contains ──────────────────────────────────────────────

TEST_CASE("enum_contains") {
    CHECK(thetis::enum_contains<Color>(0));   // Red
    CHECK(thetis::enum_contains<Color>(1));   // Green
    CHECK(thetis::enum_contains<Color>(2));   // Blue
    CHECK_FALSE(thetis::enum_contains<Color>(42));

    CHECK(thetis::enum_contains<Flags>(0u));  // None
    CHECK(thetis::enum_contains<Flags>(4u));  // Exec
    CHECK_FALSE(thetis::enum_contains<Flags>(3u));
}

// ── static_assert compile-time checks ──────────────────────────

TEST_CASE("static_assert: compile-time") {
    static_assert(thetis::enum_count<Color>() == 3);
    static_assert(thetis::enum_count<Empty>() == 0);
    static_assert(thetis::enum_count<Single>() == 1);

    static_assert(thetis::enum_name(Color::Red) == "Color::Red");
    static_assert(thetis::enum_name(static_cast<Color>(99)).empty());

    static_assert(thetis::enum_cast<Color>("Color::Green").has_value());
    static_assert(*thetis::enum_cast<Color>("Color::Green") == Color::Green);
    static_assert(!thetis::enum_cast<Color>("nope").has_value());

    static_assert(thetis::enum_contains<Color>(0));
    static_assert(!thetis::enum_contains<Color>(42));
}

// ── Round-trip: name -> cast -> value ──────────────────────────

TEST_CASE("round-trip: name -> cast -> value") {
    const auto& vals  = thetis::enum_values<Color>();
    const auto& names = thetis::enum_names<Color>();
    for (std::size_t i = 0; i < thetis::enum_count<Color>(); ++i) {
        auto parsed = thetis::enum_cast<Color>(names[i]);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == vals[i]);
        CHECK(thetis::enum_name(*parsed) == names[i]);
    }
}

TEST_CASE("round-trip: Offset (negative values)") {
    for (auto v : thetis::enum_values<Offset>()) {
        auto nm = thetis::enum_name(v);
        REQUIRE_FALSE(nm.empty());
        auto parsed = thetis::enum_cast<Offset>(nm);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == v);
    }
}

TEST_CASE("round-trip: Flags (sparse)") {
    for (auto v : thetis::enum_values<Flags>()) {
        auto nm = thetis::enum_name(v);
        REQUIRE_FALSE(nm.empty());
        auto parsed = thetis::enum_cast<Flags>(nm);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == v);
    }
}

TEST_CASE("round-trip: Wide (custom range)") {
    for (auto v : thetis::enum_values<Wide>()) {
        auto nm = thetis::enum_name(v);
        REQUIRE_FALSE(nm.empty());
        auto parsed = thetis::enum_cast<Wide>(nm);
        REQUIRE(parsed.has_value());
        CHECK(*parsed == v);
    }
}
