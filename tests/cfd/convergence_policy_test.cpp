#include "doctest/doctest.h"
#include "cfd/convergence_policy.h"

#include <algorithm>
#include <optional>

TEST_SUITE("cfd") {

// The Energy equation joins the gate only when energy is enabled in the
// solve context (mirrors the turbulence availability rule).
TEST_CASE("cfd.energy.stopping_gate_requires_energy_enabled") {
    const auto s = cfd::defaultStoppingCriteria();
    REQUIRE(s.equations.size() == cfd::kResidualEquationCount);

    const auto off = cfd::resolveStoppingPolicy(s, /*dim3=*/false, /*turbulence=*/false,
                                                /*transient=*/false, /*energyEnabled=*/false);
    REQUIRE(off.has_value());
    CHECK(std::find(off->steady.activeEquations.begin(), off->steady.activeEquations.end(),
                    cfd::ResidualEquation::Energy) == off->steady.activeEquations.end());

    const auto on = cfd::resolveStoppingPolicy(s, /*dim3=*/false, /*turbulence=*/false,
                                               /*transient=*/false, /*energyEnabled=*/true);
    REQUIRE(on.has_value());
    CHECK(std::find(on->steady.activeEquations.begin(), on->steady.activeEquations.end(),
                    cfd::ResidualEquation::Energy) != on->steady.activeEquations.end());

    // Monitor: energy above tolerance blocks convergence; three held
    // below-tolerance updates (default hold) trip it.
    cfd::ConvergenceMonitor gated(on->steady);
    const std::optional<double> none;
    CHECK_FALSE(gated.update(0.0, 0.0, 0.0, none, none, none, 1.0));
    CHECK_FALSE(gated.update(0.0, 0.0, 0.0, none, none, none, 0.0));
    CHECK_FALSE(gated.update(0.0, 0.0, 0.0, none, none, none, 0.0));
    CHECK(gated.update(0.0, 0.0, 0.0, none, none, none, 0.0));

    // Energy off: the same monitor converges without an energy value.
    cfd::ConvergenceMonitor ungated(off->steady);
    CHECK_FALSE(ungated.update(0.0, 0.0, 0.0, none, none, none, none));
    CHECK_FALSE(ungated.update(0.0, 0.0, 0.0, none, none, none, none));
    CHECK(ungated.update(0.0, 0.0, 0.0, none, none, none, none));
}

} // TEST_SUITE("cfd")
