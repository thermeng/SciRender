// Pressure solve uses an automatic convergence test instead of a user-set
// non-orthogonal sweep count.
#include "doctest/doctest.h"
#include "fvm/PressureCorrection.h"
#include "support/fvm_fixtures.h"

#include <cmath>
#include <vector>

using namespace test_support;

TEST_SUITE("cfd") {

TEST_CASE("cfd.nonorth.pressure_solve_is_automatic") {
    const fvm::Mesh<2> mesh = triangles2D();
    fvm::PressureCorrection<2> pc(mesh);

    fvm::VectorField<2> uStar(mesh, 0.0);
    fvm::Field<2> pressure(mesh, 0.0);
    fvm::Field<2> pPrime(mesh, 0.0);
    const std::array<std::vector<double>, 2> dCoeff{
        std::vector<double>(mesh.nCells(), 1.0),
        std::vector<double>(mesh.nCells(), 1.0)};

    pc.solve(uStar, dCoeff, pressure, pPrime, fvm::BCDiscretization{});

    CHECK(pc.pressureStats().solves >= 1);
    CHECK(pc.pressureStats().solves <= 11);
    CHECK(std::isfinite(pc.lastSolveResidual()));
}

TEST_CASE("cfd.nonorth.pressure_solve_zero_rhs_stays_zero") {
    const fvm::Mesh<2> mesh = uniform2D(6);
    fvm::PressureCorrection<2> pc(mesh);

    fvm::VectorField<2> uStar(mesh, 0.0);
    fvm::Field<2> pressure(mesh, 0.0);
    fvm::Field<2> pPrime(mesh, 1.0);
    const std::array<std::vector<double>, 2> dCoeff{
        std::vector<double>(mesh.nCells(), 1.0),
        std::vector<double>(mesh.nCells(), 1.0)};

    pc.solve(uStar, dCoeff, pressure, pPrime, fvm::BCDiscretization{});
    for (std::size_t i = 0; i < mesh.nCells(); ++i)
        CHECK(std::abs(pPrime[i]) < 1e-8);
}

} // TEST_SUITE("cfd")
