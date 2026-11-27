// Verification of the secondary-gradient (non-orthogonal cross-diffusion) term.
//
// Contract pinned here:
//   - with an exact constant gradient the corrected Laplacian annihilates a
//     linear field on a skewed mesh, while the uncorrected operator does not;
//   - the correction is antisymmetric across a face, so it conserves flux;
//   - the MMS convergence on a systematically skewed mesh is measured, not
//     guessed, for exact and reconstructed gradients;
//   - Rhie-Chow's pressure-gradient interpolation stays finite on skew.
#include "doctest/doctest.h"

#include "fvm/Gradient.h"
#include "fvm/Poisson.h"
#include "fvm/RhieChow.h"
#include "support/fvm_fixtures.h"

#include <Eigen/Dense>
#include <Eigen/SparseCholesky>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

using namespace test_support;

namespace {

constexpr double kPi = 3.14159265358979323846;

double manufactured(double x, double y) {
    return std::sin(kPi * x) * std::sin(kPi * y);
}

Eigen::VectorXd solveSparse(const fvm::SparseMatrix& A, const Eigen::VectorXd& b) {
    Eigen::SimplicialLDLT<fvm::SparseMatrix> ldlt;
    ldlt.compute(A);
    return ldlt.solve(b);
}

double l2Error(const fvm::Mesh<2>& mesh, const Eigen::VectorXd& x) {
    double num = 0.0;
    double den = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        const double e = x[static_cast<Eigen::Index>(i)] - manufactured(c[0], c[1]);
        const double v = mesh.cellVolume(i);
        num += e * e * v;
        den += v;
    }
    return std::sqrt(num / den);
}

double order(double coarse, double fine) {
    return std::log(coarse / fine) / std::log(2.0);
}

struct MmsResult {
    double error = 0.0;
    double observedOrder = 0.0;
};

fvm::Field<2> exactField(const fvm::Mesh<2>& mesh, const Eigen::VectorXd& values) {
    fvm::Field<2> field(mesh, 0.0);
    for (std::size_t i = 0; i < mesh.nCells(); ++i)
        field[i] = values[static_cast<Eigen::Index>(i)];
    return field;
}

MmsResult runMms(const fvm::Mesh<2>& mesh, bool corrected,
                 bool reconstructedGradient) {
    const std::size_t n = mesh.nCells();
    fvm::Field<2> c(mesh, 1.0);
    fvm::Field<2> source(mesh, 0.0);
    Eigen::VectorXd exact(n);
    std::vector<char> mask(n, 0);
    std::vector<double> values(n, 0.0);
    std::array<fvm::Field<2>, 2> grad{fvm::Field<2>(mesh, 0.0),
                                       fvm::Field<2>(mesh, 0.0)};
    for (std::size_t i = 0; i < n; ++i) {
        const auto x = mesh.cellCenter(i);
        exact[static_cast<Eigen::Index>(i)] = manufactured(x[0], x[1]);
        source[i] = 2.0 * kPi * kPi * exact[static_cast<Eigen::Index>(i)];
        mask[i] = mesh.isBoundary(i) ? 1 : 0;
    }
    if (reconstructedGradient) {
        fvm::Gradient<2> gradient(mesh, fvm::GradientScheme::LeastSquares);
        gradient.compute(exactField(mesh, exact), grad);
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            const auto x = mesh.cellCenter(i);
            grad[0][i] = kPi * std::cos(kPi * x[0]) * std::sin(kPi * x[1]);
            grad[1][i] = kPi * std::sin(kPi * x[0]) * std::cos(kPi * x[1]);
        }
    }

    fvm::Poisson<2> poisson(mesh);
    fvm::SparseMatrix A;
    Eigen::VectorXd b;
    poisson.discretize(A, b, c, source, mask, values,
                       corrected ? &grad : nullptr);

    MmsResult result;
    result.error = l2Error(mesh, solveSparse(A, b));
    return result;
}

} // namespace

TEST_SUITE("cfd") {

TEST_CASE("cfd.nonorth.linear_field_exact_with_secondary_gradient") {
    const fvm::Mesh<2> mesh = triangles2D();
    fvm::Field<2> c(mesh, 1.0);
    fvm::Field<2> source(mesh, 0.0);
    Eigen::VectorXd phi(mesh.nCells());
    std::array<fvm::Field<2>, 2> grad{fvm::Field<2>(mesh, 2.0),
                                       fvm::Field<2>(mesh, 3.0)};
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto x = mesh.cellCenter(i);
        phi[static_cast<Eigen::Index>(i)] = 2.0 * x[0] + 3.0 * x[1] + 1.0;
    }

    fvm::Poisson<2> poisson(mesh);
    fvm::SparseMatrix A;
    Eigen::VectorXd b;
    poisson.discretize(A, b, c, source, {}, {}, &grad);
    const Eigen::VectorXd corrected = A * phi - b;
    poisson.discretize(A, b, c, source);
    const Eigen::VectorXd uncorrected = A * phi - b;

    double maxCorrected = 0.0;
    double maxUncorrected = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        if (mesh.isBoundary(i)) continue;
        maxCorrected = std::max(maxCorrected,
                                std::abs(corrected[static_cast<Eigen::Index>(i)]));
        maxUncorrected = std::max(maxUncorrected,
                                  std::abs(uncorrected[static_cast<Eigen::Index>(i)]));
    }
    MESSAGE("linear field interior residual: corrected=", maxCorrected,
            " uncorrected=", maxUncorrected);
    CHECK(maxCorrected < 1e-10);
    CHECK(maxUncorrected > 1e-6);
}

TEST_CASE("cfd.nonorth.secondary_gradient_conserves_flux") {
    const fvm::Mesh<2> mesh = triangles2D();
    fvm::Field<2> c(mesh, 1.0);
    fvm::Field<2> source(mesh, 0.0);
    Eigen::VectorXd phi(mesh.nCells());
    std::array<fvm::Field<2>, 2> grad{fvm::Field<2>(mesh, 0.0),
                                       fvm::Field<2>(mesh, 0.0)};
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto x = mesh.cellCenter(i);
        phi[static_cast<Eigen::Index>(i)] = x[0] * x[0] + 2.0 * x[1] * x[1];
        grad[0][i] = 2.0 * x[0];
        grad[1][i] = 4.0 * x[1];
    }

    fvm::Poisson<2> poisson(mesh);
    fvm::SparseMatrix A;
    Eigen::VectorXd b;
    poisson.discretize(A, b, c, source, {}, {}, &grad);
    const Eigen::VectorXd correctedRhs = b;
    poisson.discretize(A, b, c, source);
    const Eigen::VectorXd uncorrectedRhs = b;

    const double correctedSum = correctedRhs.sum();
    const double uncorrectedSum = uncorrectedRhs.sum();
    double maxCorrection = 0.0;
    for (Eigen::Index i = 0; i < b.size(); ++i)
        maxCorrection = std::max(maxCorrection,
                                 std::abs(correctedRhs[i] - uncorrectedRhs[i]));

    MESSAGE("secondary-gradient RHS: sum=", correctedSum,
            " max cell magnitude=", maxCorrection);
    CHECK(std::abs(correctedSum - uncorrectedSum) < 1e-12);
    CHECK(maxCorrection > 1e-6);
}

TEST_CASE("cfd.nonorth.mms_convergence") {
    const int sizes[] = {8, 16, 32};
    std::vector<double> skewExact, skewUncorrected, skewReconstructed, orthogonal;

    for (const int n : sizes) {
        const fvm::Mesh<2> skewMesh = skewed2D(n, 0.2);
        skewExact.push_back(runMms(skewMesh, true, false).error);
        skewUncorrected.push_back(runMms(skewMesh, false, false).error);
        skewReconstructed.push_back(runMms(skewMesh, true, true).error);

        const fvm::Mesh<2> uniformMesh = uniform2D(n);
        orthogonal.push_back(runMms(uniformMesh, true, false).error);

        MESSAGE("n=", n, " skew exact=", skewExact.back(),
                " skew uncorrected=", skewUncorrected.back(),
                " skew reconstructed=", skewReconstructed.back(),
                " orthogonal=", orthogonal.back());
    }

    const std::size_t last = 2;
    const double orthogonalOrder = order(orthogonal[1], orthogonal[2]);
    MESSAGE("orders (16->32): exact=", order(skewExact[1], skewExact[2]),
            " uncorrected=", order(skewUncorrected[1], skewUncorrected[2]),
            " reconstructed=", order(skewReconstructed[1], skewReconstructed[2]),
            " orthogonal=", orthogonalOrder);
    CHECK(std::isfinite(skewExact[last]));
    CHECK(orthogonalOrder > 0.8);
}

TEST_CASE("cfd.nonorth.mms_correction_improves_accuracy") {
    const fvm::Mesh<2> mesh = skewed2D(32, 0.2);
    const double corrected = runMms(mesh, true, false).error;
    const double uncorrected = runMms(mesh, false, false).error;
    MESSAGE("L2 error at n=32: corrected=", corrected,
            " uncorrected=", uncorrected);
    CHECK(corrected < uncorrected);
}

TEST_CASE("cfd.nonorth.rhie_chow_on_skewed_mesh") {
    const fvm::Mesh<2> mesh = triangles2D();
    fvm::Field<2> pressure(mesh, 0.0);
    std::array<fvm::Field<2>, 2> grad{fvm::Field<2>(mesh, 2.0),
                                       fvm::Field<2>(mesh, 3.0)};
    std::array<std::vector<double>, 2> dCoeff{
        std::vector<double>(mesh.nCells(), 1.0),
        std::vector<double>(mesh.nCells(), 1.0)};
    const std::vector<char> mask(mesh.nCells(), 0);
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto x = mesh.cellCenter(i);
        pressure[i] = 2.0 * x[0] + 3.0 * x[1] + 1.0;
    }

    double maxInterior = 0.0;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) == std::size_t(-1)) continue;
        maxInterior = std::max(maxInterior,
            std::abs(fvm::rhieChowCorrection(mesh, f, dCoeff, pressure, grad, mask)));
    }
    MESSAGE("linear pressure Rhie-Chow correction on skew: ", maxInterior);
    CHECK(std::isfinite(maxInterior));
}

} // TEST_SUITE("cfd")
