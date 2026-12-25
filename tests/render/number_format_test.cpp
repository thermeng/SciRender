#include "doctest/doctest.h"
#include "render/foundation/NumberFormat.h"

#include <limits>
#include <string>

TEST_CASE("render.number_format.degenerate_values") {
    CHECK(formatLabel(std::numeric_limits<double>::infinity()) == "inf");
    CHECK(formatLabel(-std::numeric_limits<double>::infinity()) == "-inf");
    CHECK(formatLabel(std::numeric_limits<double>::quiet_NaN()) == "nan");
    CHECK(formatLabel(1e308) == "1e308");
    // denorm: just must not crash/empty and must be a tiny exp form
    {
        const std::string d = formatLabel(std::numeric_limits<double>::denorm_min());
        CHECK(!d.empty());
        CHECK(d.find('e') != std::string::npos);
    }
    // sigDigits clamps to [1,15]
    CHECK(formatLabel(103.7, 0) == "1e2");
    CHECK(formatLabel(103.7, -4) == "1e2");
    CHECK(formatLabel(0.0, 0) == "0");
}

TEST_CASE("render.number_format.compact_general") {
    const std::string zero = formatLabel(0.0);
    CHECK(zero == "0");
    CHECK(formatLabel(1024.0) == "1024");
    CHECK(formatLabel(0.001) == "0.001");
    CHECK(formatLabel(1.5e6) == "1.5e6");
    CHECK(formatLabel(1.5e-6) == "1.5e-6");
    CHECK(formatLabel(-2.5) == "-2.5");
}
