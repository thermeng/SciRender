// Thermally driven cavity (natural convection) with Boussinesq buoyancy:
// hot left wall, cold right wall, insulated top/bottom. Validates the
// average Nusselt number against de Vahl Davis (1983) at Ra = 1e4
// (Pr = 1), Nu = 2.243. Slow: steady SIMPLE iterations on a 40x40 grid.
#include "doctest/doctest.h"

#include "fvm/SIMPLE.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace {

constexpr int kN = 40;
constexpr double kL = 1.0;
constexpr double kRho = 1.0;
constexpr double kNu = 0.01;
constexpr double kAlpha = 0.01; // thermal diffusivity: k/(rho*cp), cp = 1
constexpr double kBeta = 1.0;
constexpr double kTRef = 0.5;
constexpr double kRa = 1e4;

struct Walls {
    std::vector<std::size_t> left, right, bottom, top;
};

Walls classify(const fvm::Mesh<2>& mesh) {
    Walls w;
    const double eps = 1e-9;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) != std::size_t(-1)) continue;
        const auto c = mesh.faceCenter(f);
        if (std::abs(c[0]) < eps) w.left.push_back(f);
        else if (std::abs(c[0] - kL) < eps) w.right.push_back(f);
        else if (std::abs(c[1]) < eps) w.bottom.push_back(f);
        else if (std::abs(c[1] - kL) < eps) w.top.push_back(f);
    }
    return w;
}

} // namespace

TEST_CASE("slow.thermal_cavity.de_vahl_davis_ra1e4") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);
    REQUIRE_FALSE(w.left.empty());
    REQUIRE_FALSE(w.right.empty());

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2>::Config cfg;
    const std::size_t iterations = 3000;
    cfg.stopping.steady.fixedIterations = iterations;
    cfg.stopping.steady.maxIterations = iterations;
    cfg.printFrequency = 1000000;
    cfg.energy = true;
    cfg.buoyancy = true;
    cfg.beta = kBeta;
    cfg.tRef = kTRef;
    // Ra = g*beta*dT*L^3/(nu*alpha) = 1e4 with dT = 1, L = 1.
    cfg.gravityX = 0.0;
    cfg.gravityY = -kRa * kNu * kAlpha / (kBeta * 1.0);
    cfg.gravityZ = 0.0;

    fvm::SIMPLE<2> solver(mesh, kRho, kNu, cfg);
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::NoSlip);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, kTRef));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.0);
    solver.solve(u, p);

    REQUIRE(solver.energy() != nullptr);
    const auto& temperature = solver.energy()->temperature();

    // Buoyancy must actually drive flow (enclosed cavity, no lid motion).
    double maxSpeed = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const double vx = u[0][i], vy = u[1][i];
        maxSpeed = std::max(maxSpeed, std::sqrt(vx * vx + vy * vy));
        CHECK(std::isfinite(vx));
        CHECK(std::isfinite(vy));
        CHECK(temperature[i] >= -1e-6);
        CHECK(temperature[i] <= 1.0 + 1e-6);
    }
    CHECK(maxSpeed > 0.01);

    // Average Nusselt at the hot wall from the near-wall gradient:
    // Dirichlet pins the boundary cell to the wall value, so use the
    // second column: dT/dx ~= (T2 - T_wall)/dx, q = -k*dT/dx.
    const double dx = kL / kN;
    const double kCond = kRho * 1.0 * kAlpha; // rho*cp*alpha, cp = 1
    double qSum = 0.0;
    int rows = 0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        if (std::abs(c[0] - 1.5 * dx) > 1e-12) continue;
        const double dtdx = (temperature[i] - 1.0) / dx;
        qSum += -kCond * dtdx;
        ++rows;
    }
    REQUIRE(rows > 0);
    const double qAvg = qSum / rows;
    const double nuAvg = qAvg * kL / (kCond * 1.0);
    // de Vahl Davis (1983), Ra = 1e4, Pr = 1: Nu = 2.243.
    CHECK(std::abs(nuAvg - 2.243) / 2.243 < 0.07);
}
