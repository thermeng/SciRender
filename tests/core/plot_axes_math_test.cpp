#include "core/plot_axes_math.h"
#include "doctest/doctest.h"
#include <cmath>

TEST_CASE("core.plot_axes.nice_step_picks_1_2_5") {
    CHECK(plotmath::niceStep(100.0, 4) == doctest::Approx(20.0));   // raw 25 -> 2*10^1
    CHECK(plotmath::niceStep(4.0, 4) == doctest::Approx(1.0));
    CHECK(plotmath::niceStep(0.0, 4) == doctest::Approx(1.0));       // guarded
}
TEST_CASE("core.plot_axes.linear_ticks_stay_in_range") {
    auto t = plotmath::linearTicks(-1.5, 2.5, 1.0);
    REQUIRE(t.size() == 4);
    CHECK(t.front() == doctest::Approx(-1.0));
    CHECK(t.back() == doctest::Approx(2.0));
    CHECK(plotmath::linearTicks(0.0, 1000.0, 1.0).empty()); // >500 intervals: guarded empty (copied behavior)
}
TEST_CASE("core.plot_axes.log_ticks_have_decade_majors") {
    auto t = plotmath::logTicks(-3.0, 1.0);
    int majors = 0; for (auto& e : t) if (e.major) ++majors;
    CHECK(majors >= 4);
}
TEST_CASE("core.plot_axes.linear_axis_ticks_major_and_minor") {
    auto t = plotmath::linearAxisTicks(0.0, 1.0);
    REQUIRE(t.major.size() == 6); // 0, .2, .4, .6, .8, 1
    CHECK(t.major.front() == doctest::Approx(0.0));
    CHECK(t.major.back() == doctest::Approx(1.0));
    CHECK(t.minor.size() == 20); // step/5 subdivisions, majors excluded
    for (double v : t.minor)
        for (double m : t.major)
            CHECK(std::abs(v - m) > 1e-9);
    auto u = plotmath::linearAxisTicks(-1.018, 0.7183, 4, 5);
    CHECK_FALSE(u.major.empty());
    CHECK_FALSE(u.minor.empty());
    CHECK(u.minor.front() > -1.018);
    CHECK(u.minor.back() < 0.7183);
}
TEST_CASE("core.plot_axes.log_minors_span_many_decades") {
    auto t = plotmath::logTicks(-12.0, 2.0); // 14 decades: minors must still exist
    int minors = 0;
    bool minorInTopDecade = false;
    for (auto& e : t) if (!e.major) { ++minors; if (e.logV > 1.0 && e.logV < 2.0) minorInTopDecade = true; }
    CHECK(minors > 50);
    CHECK(minorInTopDecade);
}
TEST_CASE("core.plot_axes.log_minors_fill_partial_bottom_decade") {
    auto t = plotmath::logTicks(-2.5, 0.5);
    bool minorBelow = false;
    for (auto& e : t) if (!e.major && e.logV < -2.0 && e.logV > -2.5) minorBelow = true;
    CHECK(minorBelow);
}
TEST_CASE("core.plot_axes.clamp_view_shift_left_and_degenerate") {
    double lo = 3, hi = 7; plotmath::clampView(lo, hi, 0.0, 5.0);   // hi beyond: shift left
    CHECK(lo == doctest::Approx(1.0)); CHECK(hi == doctest::Approx(5.0));
    lo = 2; hi = 3; plotmath::clampView(lo, hi, 4.0, 4.0);           // degenerate data: collapse
    CHECK(lo == doctest::Approx(4.0)); CHECK(hi == doctest::Approx(4.0));
}
TEST_CASE("core.plot_axes.clamp_view_never_exceeds_data") {
    double lo = -10, hi = 10;                       // wider than data
    plotmath::clampView(lo, hi, 0.0, 5.0);
    CHECK(lo == doctest::Approx(0.0)); CHECK(hi == doctest::Approx(5.0));
    lo = 2; hi = 3; plotmath::clampView(lo, hi, 0.0, 5.0);   // inside: unchanged
    CHECK(lo == doctest::Approx(2.0)); CHECK(hi == doctest::Approx(3.0));
}
