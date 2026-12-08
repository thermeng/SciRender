// Passive energy equation: temperature transported by SIMPLE/PISO flow
// fields with constant properties, no buoyancy feedback. Conduction and
// lid-driven-cavity checks pin the discretization (Dirichlet wall masks,
// boundedness under SOU+limiter, adiabatic-by-default patches).
#include "doctest/doctest.h"

#include "fvm/SIMPLE.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <vector>

namespace {

constexpr int kN = 20;
constexpr double kL = 1.0;
constexpr double kRho = 1.0;
constexpr double kNu = 0.01;
constexpr double kAlpha = 0.01;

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

fvm::SIMPLE<2>::Config solverConfig(int iterations) {
    fvm::SIMPLE<2>::Config cfg;
    cfg.stopping.steady.fixedIterations = static_cast<std::size_t>(iterations);
    cfg.stopping.steady.maxIterations = static_cast<std::size_t>(iterations);
    cfg.printFrequency = 1000000;
    return cfg;
}

// Max |T - (1 - x)| over the centre row (y nearest the midline).
double centrelineDeviation(const fvm::Mesh<2>& mesh, const fvm::Field<2>& temperature) {
    const double dx = kL / kN;
    double worst = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        if (std::abs(mesh.cellCenter(i)[1] - 0.5 * kL) > dx) continue;
        worst = std::max(worst, std::abs(temperature[i] - (1.0 - mesh.cellCenter(i)[0])));
    }
    return worst;
}

struct RunResult {
    double minT = 1e300;
    double maxT = -1e300;
    double energyResid = 0.0;
    bool finite = true;
};

RunResult boundsOf(const fvm::Field<2>& temperature) {
    RunResult r;
    for (std::size_t i = 0; i < temperature.size(); ++i) {
        const double v = temperature[i];
        if (!std::isfinite(v)) r.finite = false;
        r.minT = std::min(r.minT, v);
        r.maxT = std::max(r.maxT, v);
    }
    return r;
}

} // namespace

TEST_CASE("cfd.energy.steady_conduction_profile") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);
    REQUIRE_FALSE(w.left.empty());
    REQUIRE_FALSE(w.right.empty());

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(300));
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::NoSlip);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.0);
    solver.solve(u, p);

    REQUIRE(solver.energy() != nullptr);
    const auto& temperature = solver.energy()->temperature();
    // Dirichlet masks pin the boundary *cell* value (the same cell-centred
    // semantics k/omega use), so the discrete profile is shifted by dx/2
    // against the continuum face-value line: tolerance is 3e-2 > dx/2.
    CHECK(centrelineDeviation(mesh, temperature) < 3e-2);
    const double dx = kL / kN;
    double leftCellT = -1.0, rightCellT = -1.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        if (std::abs(c[1] - 0.5 * kL) >= dx) continue;
        if (std::abs(c[0] - 0.5 * dx) < 1e-12) leftCellT = temperature[i];
        if (std::abs(c[0] - (kL - 0.5 * dx)) < 1e-12) rightCellT = temperature[i];
    }
    CHECK(std::abs(leftCellT - 1.0) < 1e-9);
    CHECK(std::abs(rightCellT - 0.0) < 1e-9);
}

TEST_CASE("cfd.energy.symmetry_is_adiabatic") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(300));
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::Symmetry);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.0);
    // A temperature recorded on a symmetry patch must stay inert.
    solver.setTemperatureOnFaces(w.top, 0.99);
    solver.solve(u, p);

    REQUIRE(solver.energy() != nullptr);
    const auto& temperature = solver.energy()->temperature();
    CHECK(centrelineDeviation(mesh, temperature) < 3e-2);
    // Top row follows the same linear profile (adiabatic top wall).
    const double dx = kL / kN;
    double worst = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        if (std::abs(c[1] - (kL - 0.5 * dx)) > 1e-12) continue;
        worst = std::max(worst, std::abs(temperature[i] - (1.0 - c[0])));
    }
    CHECK(worst < 3e-2);
}

TEST_CASE("cfd.energy.lid_driven_cavity_passive") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    auto run = [&](int iterations) {
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(iterations));
        solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::MovingWall, 1.0, 0.0, 0.0);
        solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
        solver.setTemperatureOnFaces(w.left, 1.0);
        solver.setTemperatureOnFaces(w.right, 0.0);
        solver.solve(u, p);
        REQUIRE(solver.energy() != nullptr);
        RunResult r = boundsOf(solver.energy()->temperature());
        r.energyResid = solver.energy()->finalResid();
        return r;
    };

    const RunResult first = run(1);
    const RunResult settled = run(200);
    CHECK(first.finite);
    CHECK(settled.finite);
    CHECK(settled.minT >= -1e-6);
    CHECK(settled.maxT <= 1.0 + 1e-6);
    CHECK(std::isfinite(settled.energyResid));
    CHECK(settled.energyResid < first.energyResid);
}

TEST_CASE("cfd.energy.turbulent_diffusivity_smoke") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(200));
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::MovingWall, 1.0, 0.0, 0.0);
    solver.enableTurbulence(1e-3, 1.0, 0.8, 0.8, false);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.0);
    solver.solve(u, p);

    REQUIRE(solver.energy() != nullptr);
    const RunResult r = boundsOf(solver.energy()->temperature());
    CHECK(r.finite);
    CHECK(r.minT >= -1e-6);
    CHECK(r.maxT <= 1.0 + 1e-6);
}

// With energy enabled and a 1e-3 gate tolerance, the conduction run must
// declare convergence from the residuals (not exhaust the iteration cap).
TEST_CASE("cfd.energy.residual_gates_convergence") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    auto cfg = solverConfig(1000);
    cfg.stopping.steady.fixedIterations.reset();
    cfg.stopping.steady.maxIterations = 1000;
    cfg.stopping.defaultTolerance = 1e-3;
    cfg.energy = true;
    // Gate on Energy alone: with u identically zero the scaled cont/mom
    // residuals stay pinned at 1.0 (zero raw residual, zero reference).
    for (auto id : {cfd::ResidualEquation::Continuity, cfd::ResidualEquation::MomentumX,
                    cfd::ResidualEquation::MomentumY, cfd::ResidualEquation::MomentumW})
        cfg.stopping.equations[static_cast<std::size_t>(id)].enabled = false;

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, cfg);
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::NoSlip);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.0);
    solver.solve(u, p);

    CHECK(solver.status() == fvm::SIMPLE<2>::Status::Converged);
    CHECK(solver.lastIterations() < 1000);
    CHECK(solver.lastEnergyResidScaled() < 1e-3);
}

// Restart seeding: with last-scaled energy residual carried but no
// normalization ref (pre-v11 snapshot shape), the first scaled residual
// reproduces the carried target instead of snapping to 1.0, and the next
// iteration falls below it as the raw residual decays.
TEST_CASE("cfd.energy.continue_seeds_energy_scaling") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    auto runSeeded = [&](int iterations) {
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(iterations));
        solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::NoSlip);
        solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
        solver.setTemperatureOnFaces(w.left, 1.0);
        solver.setTemperatureOnFaces(w.right, 0.0);
        fvm::SIMPLE<2>::RestartState rs;
        rs.hasLastResid = true;
        rs.lastEnergy = 0.5;
        solver.setRestartState(rs);
        solver.solve(u, p);
        return solver.lastEnergyResidScaled();
    };

    const double scaled1 = runSeeded(1);
    const double scaled2 = runSeeded(2);
    CHECK(std::abs(scaled1 - 0.5) < 1e-9);
    CHECK(scaled2 < scaled1);
}

// PISO transient: T starts uniform, walls drive it toward the Dirichlet
// values; a fresh solver seeded from the captured field continues smoothly.
TEST_CASE("cfd.energy.transient_piso_startup_and_restart") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    auto runTransient = [&](double tEnd, const fvm::Field<2>& initialT) {
        auto cfg = solverConfig(1);
        cfg.transient.enabled = true;
        cfg.transient.dt = 0.01;
        cfg.transient.minDt = 1e-6;
        cfg.transient.maxDt = 0.01;
        cfg.stopping.transient.tEnd = tEnd;
        fvm::SIMPLE<2> solver(mesh, kRho, kNu, cfg);
        solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::MovingWall, 1.0, 0.0, 0.0);
        solver.enableEnergy(kAlpha, initialT);
        solver.setTemperatureOnFaces(w.left, 1.0);
        solver.setTemperatureOnFaces(w.right, 0.0);
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        solver.solveTransient(u, p);
        REQUIRE(solver.energy() != nullptr);
        return solver.energy()->temperature();
    };

    const fvm::Field<2> t1 = runTransient(0.03, fvm::Field<2>(mesh, 0.5));

    const RunResult r = boundsOf(t1);
    CHECK(r.finite);
    CHECK(r.minT >= -1e-6);
    CHECK(r.maxT <= 1.0 + 1e-6);

    // Wall-adjacent means moved from the uniform 0.5 toward Dirichlet values.
    const double dx = kL / kN;
    double leftMean = 0.0, rightMean = 0.0;
    int leftCount = 0, rightCount = 0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        if (std::abs(c[0] - 0.5 * dx) < 1e-12) { leftMean += t1[i]; ++leftCount; }
        if (std::abs(c[0] - (kL - 0.5 * dx)) < 1e-12) { rightMean += t1[i]; ++rightCount; }
    }
    REQUIRE(leftCount > 0);
    REQUIRE(rightCount > 0);
    CHECK(leftMean / leftCount > 0.5);
    CHECK(rightMean / rightCount < 0.5);

    // Restart from the captured field for one more step: the change from the
    // captured state is smaller than the change the startup produced.
    const fvm::Field<2> t2 = runTransient(0.01, t1);
    double maxChangeFromT1 = 0.0, maxChangeFromUniform = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        maxChangeFromT1 = std::max(maxChangeFromT1, std::abs(t2[i] - t1[i]));
        maxChangeFromUniform = std::max(maxChangeFromUniform, std::abs(t1[i] - 0.5));
    }
    CHECK(maxChangeFromUniform > 0.0);
    CHECK(maxChangeFromT1 < maxChangeFromUniform);
}

// The clamp must bound by initial field extrema as well as BC values:
// a uniform hot initial field with one cooler wall must not collapse.
TEST_CASE("cfd.energy.clamp_keeps_initial_extrema") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    auto run = [&](int iterations, bool bothWalls) {
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(iterations));
        solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::NoSlip);
        solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 2.0));
        solver.setTemperatureOnFaces(w.left, 1.0);
        if (bothWalls) solver.setTemperatureOnFaces(w.right, 0.0);
        solver.solve(u, p);
        REQUIRE(solver.energy() != nullptr);
        return boundsOf(solver.energy()->temperature());
    };

    const RunResult single = run(2, false);
    CHECK(single.maxT > 1.5);
    const RunResult both = run(1, true);
    CHECK(both.maxT > 1.5);
}

// A temperature recorded on an outlet patch is inert (zero-gradient), like
// symmetry: outlet-adjacent cells convect interior temperature, not pinned.
TEST_CASE("cfd.energy.outlet_temperature_is_inert") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(300));
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::Inlet, 1.0, 0.0, 0.0);
    solver.setPressureOutletOnFaces(w.right, 0.0);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::SlipWall);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::SlipWall);
    solver.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.0));
    solver.setTemperatureOnFaces(w.left, 1.0);
    solver.setTemperatureOnFaces(w.right, 0.99);
    solver.solve(u, p);

    REQUIRE(solver.energy() != nullptr);
    const auto& temperature = solver.energy()->temperature();
    const double dx = kL / kN;
    double leftMean = 0.0, rightMean = 0.0;
    int leftCount = 0, rightCount = 0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const auto c = mesh.cellCenter(i);
        if (std::abs(c[0] - 0.5 * dx) < 1e-12) { leftMean += temperature[i]; ++leftCount; }
        if (std::abs(c[0] - (kL - 0.5 * dx)) < 1e-12) { rightMean += temperature[i]; ++rightCount; }
    }
    REQUIRE(leftCount > 0);
    REQUIRE(rightCount > 0);
    CHECK(leftMean / leftCount > 0.9);
    // Outlet inert: cells convect to the inlet temperature (1.0). A pinned
    // outlet mask would hold them at exactly the recorded 0.99 instead.
    CHECK(rightMean / rightCount > 0.995);
}

// Transient restart from a checkpoint written without energy history must
// seed temperatureN_/NM1_ from the restored field instead of reading
// empty history fields.
TEST_CASE("cfd.energy.transient_checkpoint_without_history_restarts") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);
    const std::string path =
        (std::filesystem::temp_directory_path() / "scirender_energy_nohist_cpt.bin").string();

    auto transientConfig = [&](double tEnd) {
        auto cfg = solverConfig(1);
        cfg.transient.enabled = true;
        cfg.transient.dt = 0.01;
        cfg.transient.minDt = 1e-6;
        cfg.transient.maxDt = 0.01;
        cfg.stopping.transient.tEnd = tEnd;
        return cfg;
    };
    auto setLidBCs = [&](fvm::SIMPLE<2>& solver) {
        solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
        solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::MovingWall, 1.0, 0.0, 0.0);
    };

    {   // Writer: energy off, checkpoint every step.
        auto cfg = transientConfig(0.02);
        cfg.checkpoint.saveEvery = 1;
        cfg.checkpoint.file = path;
        fvm::SIMPLE<2> writer(mesh, kRho, kNu, cfg);
        setLidBCs(writer);
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        writer.solveTransient(u, p);
        CHECK(writer.energy() == nullptr);
    }

    {   // Reader: energy on, restart from the energy-less checkpoint.
        auto cfg = transientConfig(0.01);
        cfg.checkpoint.restartFrom = path;
        fvm::SIMPLE<2> reader(mesh, kRho, kNu, cfg);
        setLidBCs(reader);
        reader.enableEnergy(kAlpha, fvm::Field<2>(mesh, 0.5));
        reader.setTemperatureOnFaces(w.left, 1.0);
        reader.setTemperatureOnFaces(w.right, 0.0);
        fvm::VectorField<2> u(mesh, 0.0);
        fvm::Field<2> p(mesh, 0.0);
        reader.solveTransient(u, p);
        REQUIRE(reader.energy() != nullptr);
        // History fields must have been seeded from the restored temperature
        // (an empty temperatureNM1_ here means the transient term read
        // out-of-bounds during the step).
        CHECK(reader.temperatureNM1().size() == mesh.nCells());
        const RunResult r = boundsOf(reader.energy()->temperature());
        CHECK(r.finite);
        CHECK(r.minT >= -1e-6);
        CHECK(r.maxT <= 1.0 + 1e-6);
    }

    std::error_code ec;
    std::filesystem::remove(path, ec);
}

TEST_CASE("cfd.energy.disabled_is_inert") {
    fvm::Mesh<2> mesh({static_cast<std::size_t>(kN), static_cast<std::size_t>(kN)},
                      {kL, kL});
    const Walls w = classify(mesh);

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::SIMPLE<2> solver(mesh, kRho, kNu, solverConfig(5));
    solver.setVelocityBCOnFaces(w.left, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.right, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.bottom, fvm::VelocityBCType::NoSlip);
    solver.setVelocityBCOnFaces(w.top, fvm::VelocityBCType::MovingWall, 1.0, 0.0, 0.0);
    solver.solve(u, p);

    CHECK(solver.energy() == nullptr);
}
