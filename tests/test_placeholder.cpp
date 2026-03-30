#define DOCTEST_CONFIG_IMPLEMENT_WITH_MAIN
#include <doctest/doctest.h>

#include "thetis/thetis.hpp"

TEST_CASE("version returns non-null") {
    REQUIRE(thetis::version() != nullptr);
}
