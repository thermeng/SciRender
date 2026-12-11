// Boussinesq buoyancy source: sign/magnitude of the momentum source
// term computed from the temperature field.
#include "doctest/doctest.h"

#include "fvm/Buoyancy.h"

#include <array>
#include <cmath>
#include <vector>

TEST_SUITE("fvm") {

TEST_CASE("fvm.buoyancy.source_hot_rises") {
    const std::vector<double> T = {300.0, 310.0, 290.0};
    std::array<std::vector<double>, 3> out;
    for (auto& v : out) v.assign(T.size(), 0.0);
    double* ptrs[3] = {out[0].data(), out[1].data(), out[2].data()};
    fvm::computeBuoyancySources(1.2, 0.1, 300.0, {0.0, -9.81, 0.0}, T.data(), T.size(), ptrs);
    // source_y = -rho*beta*(T-Tref)*g_y = +rho*beta*(T-Tref)*9.81
    CHECK(out[0][1] == doctest::Approx(0.0));
    CHECK(out[1][0] == doctest::Approx(0.0));
    CHECK(out[1][1] == doctest::Approx(1.2 * 0.1 * 10.0 * 9.81));
    CHECK(out[1][2] == doctest::Approx(-1.2 * 0.1 * 10.0 * 9.81));
    CHECK(out[2][1] == doctest::Approx(0.0));
}

TEST_CASE("fvm.buoyancy.zero_beta_no_force") {
    const std::vector<double> T = {300.0, 400.0};
    std::array<std::vector<double>, 3> out;
    for (auto& v : out) v.assign(T.size(), 0.0);
    double* ptrs[3] = {out[0].data(), out[1].data(), out[2].data()};
    fvm::computeBuoyancySources(1.0, 0.0, 300.0, {0.0, -9.81, 0.0}, T.data(), T.size(), ptrs);
    for (int d = 0; d < 3; ++d)
        for (double v : out[d]) CHECK(v == doctest::Approx(0.0));
}

} // TEST_SUITE("fvm")
