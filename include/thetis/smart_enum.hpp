#pragma once

#include <array>
#include <cstddef>
#include <optional>
#if __has_include(<source_location>)
#include <source_location>
#define THETIS_HAS_SOURCE_LOCATION 1
#else
#define THETIS_HAS_SOURCE_LOCATION 0
#endif
#include <string_view>
#include <type_traits>
#include <utility>

// Clang warns on out-of-range enum values in constexpr context —
// suppress because we intentionally probe the full integer range.
#if defined(__clang__)
#  pragma clang diagnostic push
#  pragma clang diagnostic ignored "-Wenum-constexpr-conversion"
#endif

namespace thetis {

// ── Customisation point: scan range ────────────────────────────
// Specialise for enums whose values fall outside [-128, 128).
template <typename E>
struct enum_range {
    static constexpr int min = -128;
    static constexpr int max =  128;
};

namespace detail {

// ── Raw name extraction via source_location ────────────────────
// Struct wrapper ensures GCC includes template args in function_name()
// at constexpr time (free-function source_location strips them in GCC <14).
// Clang: "... enum_probe<Color::Red>::fn() [V = Color::Red]"
// GCC:   "... enum_probe<V>::fn() [with auto V = Color::Red; ...]"
// Both embed the value after "V = "; Clang ends at ']', GCC at ';'.
// Invalid values appear as "(Type)N" or bare integers — we detect those.
template <auto V>
struct enum_probe {
    static constexpr std::string_view fn() noexcept {
#if THETIS_HAS_SOURCE_LOCATION
        return std::source_location::current().function_name();
#else
        // __PRETTY_FUNCTION__ produces the same decorated name on GCC/Clang.
        return __PRETTY_FUNCTION__;
#endif
    }
};

template <auto V>
constexpr std::string_view enum_name_raw() noexcept {
    constexpr std::string_view fn = enum_probe<V>::fn();
    constexpr auto marker = fn.find("V = ");
    static_assert(marker != std::string_view::npos, "unsupported compiler");
    constexpr auto start = marker + 4;
    constexpr auto end   = fn.rfind(']');
    static_assert(end != std::string_view::npos && end > start, "unsupported compiler");
    // GCC appends "; std::string_view = ..." before ']' — truncate at ';'.
    constexpr auto semi  = fn.find(';', start);
    constexpr auto stop  = (semi != std::string_view::npos && semi < end) ? semi : end;
    constexpr auto name  = fn.substr(start, stop - start);
    // Invalid enum values: compiler writes "(EnumType)42"
    if (name.front() == '(') return {};
    // GCC sometimes writes just the integer for invalid values
    if (name.front() == '-' || (name.front() >= '0' && name.front() <= '9')) return {};
    return name;
}

// ── Check if a raw integer is a valid enum value ───────────────
template <typename E, int I>
constexpr bool is_valid() noexcept {
    return !enum_name_raw<static_cast<E>(I)>().empty();
}

// ── Integer sequence for the scan range [min, max) ─────────────
template <int Min, int Max, int... Is>
constexpr auto make_shifted_seq_impl(std::integer_sequence<int, Is...>) noexcept {
    return std::integer_sequence<int, (Min + Is)...>{};
}

template <typename E>
constexpr auto make_shifted_seq() noexcept {
    constexpr int lo = enum_range<E>::min;
    constexpr int hi = enum_range<E>::max;
    static_assert(lo < hi, "enum_range: min must be less than max");
    return make_shifted_seq_impl<lo, hi>(std::make_integer_sequence<int, hi - lo>{});
}

// ── Count valid values using array + loop (avoids fold nesting limit) ──
template <typename E, int... Is>
constexpr std::size_t count_values(std::integer_sequence<int, Is...>) noexcept {
    const bool valid[] = { is_valid<E, Is>()... };
    std::size_t n = 0;
    for (bool v : valid) n += v;
    return n;
}

// ── Table holding values and names ─────────────────────────────
template <typename E, std::size_t N>
struct enum_table {
    std::array<E, N>                values{};
    std::array<std::string_view, N> names{};
};

template <typename E>
struct enum_table<E, 0> {
    std::array<E, 0>                values{};
    std::array<std::string_view, 0> names{};
};

// Helper: cached count for a given enum type.
template <typename E>
inline constexpr std::size_t count_v = count_values<E>(make_shifted_seq<E>());

// ── Build the lookup table ─────────────────────────────────────
// Uses brace-enclosed pack expansion (flat) instead of fold
// expressions to avoid hitting the expression nesting limit.
template <typename E, int... Is>
constexpr auto build_table(std::integer_sequence<int, Is...>) noexcept {
    constexpr std::size_t N = count_v<E>;
    enum_table<E, N> t{};
    const std::string_view all_names[] = { enum_name_raw<static_cast<E>(Is)>()... };
    const int              all_vals[]  = { Is... };
    std::size_t idx = 0;
    for (std::size_t i = 0; i < sizeof...(Is); ++i) {
        if (!all_names[i].empty()) {
            t.values[idx] = static_cast<E>(all_vals[i]);
            t.names[idx]  = all_names[i];
            ++idx;
        }
    }
    return t;
}

// ── Cached table (one per enum type) ───────────────────────────
template <typename E>
inline constexpr auto table_v = build_table<E>(make_shifted_seq<E>());

} // namespace detail

// ── Public API ─────────────────────────────────────────────────

/// Number of named enum values.
template <typename E>
constexpr std::size_t enum_count() noexcept {
    return detail::table_v<E>.values.size();
}

/// Sorted array of valid enum values.
template <typename E>
constexpr const auto& enum_values() noexcept {
    return detail::table_v<E>.values;
}

/// Array of string names (parallel to enum_values).
template <typename E>
constexpr const auto& enum_names() noexcept {
    return detail::table_v<E>.names;
}

/// Name of a specific enum value, or empty string_view if invalid.
template <typename E>
constexpr std::string_view enum_name(E value) noexcept {
    const auto& t = detail::table_v<E>;
    for (std::size_t i = 0; i < t.values.size(); ++i) {
        if (t.values[i] == value) return t.names[i];
    }
    return {};
}

/// Parse a name back to an enum value.
template <typename E>
constexpr std::optional<E> enum_cast(std::string_view name) noexcept {
    const auto& t = detail::table_v<E>;
    for (std::size_t i = 0; i < t.names.size(); ++i) {
        if (t.names[i] == name) return t.values[i];
    }
    return std::nullopt;
}

/// Check if a raw integer corresponds to a named enum value.
template <typename E>
constexpr bool enum_contains(std::underlying_type_t<E> raw) noexcept {
    const auto& t = detail::table_v<E>;
    for (std::size_t i = 0; i < t.values.size(); ++i) {
        if (static_cast<std::underlying_type_t<E>>(t.values[i]) == raw) return true;
    }
    return false;
}

} // namespace thetis

#if defined(__clang__)
#  pragma clang diagnostic pop
#endif
