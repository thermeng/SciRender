#include "doctest/doctest.h"
#include "cfd/cfd_types.h"

TEST_SUITE("cfd") {

TEST_CASE("cfd.amg.defaults_match_supported_cycles") {
    const auto p = cfd::AmgSettings::pressureDefaults();
    CHECK(p.preSweeps == 0);
    CHECK(p.postSweeps == 1);
    CHECK(p.maxIterations == 30);
    CHECK(p.maxLevels == 40);
    CHECK(p.coarseningGroupSize == 2);
    CHECK(p.cycleType == cfd::AmgSettings::CycleType::VCycle);
    CHECK(p.flexTerminationTol == doctest::Approx(0.1));
    CHECK(p.flexResidualReduction == doctest::Approx(0.7));
}

TEST_CASE("cfd.amg.only_implemented_cycle_values_exist") {
    // Wire values stay compatible with earlier case files.
    CHECK(static_cast<int>(cfd::AmgSettings::CycleType::VCycle) == 0);
    CHECK(static_cast<int>(cfd::AmgSettings::CycleType::Flexible) == 3);
}

} // TEST_SUITE("cfd")
