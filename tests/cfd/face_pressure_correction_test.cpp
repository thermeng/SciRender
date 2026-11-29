// One face-pressure-correction operator shared by the pressure RHS, the face
// flux, and the velocity reconstruction.
#include "doctest/doctest.h"
#include "fvm/FacePressureCorrection.h"
#include "support/fvm_fixtures.h"

#include <array>
#include <cmath>
#include <vector>

using namespace test_support;

namespace {

std::array<std::vector<double>, 2> unitDCoeff(const fvm::Mesh<2>& mesh) {
    return {std::vector<double>(mesh.nCells(), 1.0),
            std::vector<double>(mesh.nCells(), 1.0)};
}

fvm::Field<2> linearField(const fvm::Mesh<2>& mesh) {
    fvm::Field<2> p(mesh, 0.0);
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto x = mesh.cellCenter(i);
        p[i] = 2.0 * x[0] + 3.0 * x[1] + 1.0;
    }
    return p;
}

std::array<fvm::Field<2>, 2> linearGradient(const fvm::Mesh<2>& mesh) {
    std::array<fvm::Field<2>, 2> g{fvm::Field<2>(mesh, 2.0), fvm::Field<2>(mesh, 3.0)};
    return g;
}

} // namespace

TEST_SUITE("cfd") {

// With an exact gradient of a linear p', the full face correction equals
// -d_f A_f n_f . grad(p') even on a skewed mesh.
TEST_CASE("cfd.nonorth.face_correction_linear_exact_on_skew") {
    const fvm::Mesh<2> mesh = triangles2D();
    const auto p = linearField(mesh);
    const auto g = linearGradient(mesh);
    const auto out = fvm::computeFacePressureCorrection<2>(mesh, unitDCoeff(mesh), p, g);

    double maxError = 0.0;
    std::size_t checked = 0;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) == std::size_t(-1)) continue;
        const auto P = mesh.owner(f);
        const auto N = mesh.neighbor(f);
        double dFace = 0.0;
        for (int d = 0; d < 2; ++d)
            dFace += mesh.faceNormal(f)[d] * mesh.faceNormal(f)[d];
        double expected = 0.0;
        for (int d = 0; d < 2; ++d)
            expected -= dFace * mesh.faceArea(f) * mesh.faceNormal(f)[d] * g[d][P];
        maxError = std::max(maxError, std::abs(out.faceFluxDelta[f] - expected));
        ++checked;
    }
    CHECK(checked > 0);
    CHECK(maxError < 1e-12);
}

// The explicit source is antisymmetric across each face, so it cannot create
// or destroy mass in the pressure RHS.
TEST_CASE("cfd.nonorth.face_correction_rhs_is_conservative") {
    const fvm::Mesh<2> mesh = triangles2D();
    const auto p = linearField(mesh);
    const auto g = linearGradient(mesh);
    const auto out = fvm::computeFacePressureCorrection<2>(mesh, unitDCoeff(mesh), p, g);

    double sum = 0.0;
    for (double v : out.cellExplicitRhs) sum += v;
    CHECK(std::abs(sum) < 1e-12);
}

// On an orthogonal mesh the non-orthogonal part is exactly zero, so extra
// correctors cannot change the face flux.
TEST_CASE("cfd.nonorth.face_correction_orthogonal_noop") {
    const fvm::Mesh<2> mesh = uniform2D(6);
    const auto p = linearField(mesh);
    const auto g = linearGradient(mesh);
    const auto nonOrth = fvm::computeFacePressureCorrection<2>(mesh, unitDCoeff(mesh), p, g);
    const auto orthogonal = fvm::computeFacePressureCorrection<2>(
        mesh, unitDCoeff(mesh), p, std::array<fvm::Field<2>, 2>{
            fvm::Field<2>(mesh, 0.0), fvm::Field<2>(mesh, 0.0)});

    for (std::size_t f = 0; f < mesh.nFaces(); ++f)
        CHECK(std::abs(nonOrth.faceFluxDelta[f] - orthogonal.faceFluxDelta[f]) < 1e-12);
}

// Zero dCoeff (prescribed cell) and degenerate faces must stay finite.
TEST_CASE("cfd.nonorth.face_correction_zero_dcoeff_finite") {
    const fvm::Mesh<2> mesh = triangles2D();
    auto d = unitDCoeff(mesh);
    d[0][0] = 0.0;
    d[1][0] = 0.0;
    const auto out = fvm::computeFacePressureCorrection<2>(mesh, d, linearField(mesh),
                                                            linearGradient(mesh));
    for (double v : out.faceFluxDelta) CHECK(std::isfinite(v));
    for (double v : out.cellExplicitRhs) CHECK(std::isfinite(v));
}

} // TEST_SUITE("cfd")
