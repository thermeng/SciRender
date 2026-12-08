// Energy session-level gates: invalid thermal properties must be rejected
// at run start (alpha = k/(rho*cp) would otherwise divide by zero or go
// negative). Full energy behaviour lives in tests/fvm/energy_solve_test.cpp.
#include "cfd/cfd_session.h"
#include "cfd/cfd_mesh_adapter.h"
#include "io/Checkpoint.h"
#include "mesh/Mesh.h"
#include "support/test_support.h"

#include <doctest/doctest.h>

#include <cmath>
#include <filesystem>
#include <string>

TEST_CASE("cfd.energy.invalid_properties_rejected") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    const cfd::InitConditions ic;
    const cfd::RunHooks hooks;

    cfd::CaseSettings badCp;
    badCp.energy = true;
    badCp.cp = 0.0;
    const auto restart1 = session->initialize(ic, badCp);
    std::string error;
    CHECK_FALSE(session->startRun(badCp, {}, restart1, hooks, error));
    CHECK_MESSAGE(error.find("cp") != std::string::npos,
                  "error names cp, got: " << error);

    cfd::CaseSettings badK;
    badK.energy = true;
    badK.conductivity = -1.0;
    const auto restart2 = session->initialize(ic, badK);
    error.clear();
    CHECK_FALSE(session->startRun(badK, {}, restart2, hooks, error));
    CHECK_MESSAGE(error.find("conductivity") != std::string::npos,
                  "error names conductivity, got: " << error);
}

// Snapshot round-trip: capture() carries temperature + energy normalization
// refs; a fresh session restored from that snapshot continues with the same
// field and scaling (the .scfd file layer built on this is GUI-verified).
TEST_CASE("cfd.energy.snapshot_roundtrip_keeps_temperature_and_refs") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    REQUIRE(res.mesh2 != nullptr);
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    // Lid = boundary group with the highest face centres (session_continue pattern).
    std::string lid;
    double lidY = -1e300;
    for (const auto& [name, faces] : res.mesh2->boundaryGroups()) {
        for (std::size_t f : faces) {
            const double y = res.mesh2->faceCenterPtr(f)[1];
            if (y > lidY) { lidY = y; lid = name; }
        }
    }
    REQUIRE_FALSE(lid.empty());
    std::vector<cfd::PatchBC> bcs;
    for (const auto& name : res.mesh2->boundaryGroupNames()) {
        cfd::PatchBC bc;
        bc.patchName = name;
        if (name == lid) {
            bc.type = cfd::BCType::MovingWall;
            bc.u = 1.0;
            bc.temperature = 1.0;
        } else {
            bc.temperature = 0.0;
        }
        bcs.push_back(bc);
    }

    cfd::CaseSettings settings;
    settings.energy = true;
    settings.cp = 1005.0;
    settings.conductivity = 10.0; // alpha ~= 0.01 at rho=1: visible diffusion in 10 iters
    settings.stopping.steady.fixedIterations = 10;
    settings.stopping.steady.maxIterations = 10;

    cfd::InitConditions ic;
    ic.temperature = 0.5;
    const auto restart = session->initialize(ic, settings);
    REQUIRE(restart.hasFields());
    REQUIRE(restart.hasEnergy());

    const cfd::RunHooks hooks;
    std::string error;
    REQUIRE(session->startRun(settings, bcs, restart, hooks, error));
    session->solve();

    const auto captured = session->capture();
    REQUIRE(captured.hasEnergy());
    REQUIRE(captured.energyResidRef > 0.0);
    REQUIRE(captured.energyRefSamples > 0);
    bool diffused = false;
    for (double v : captured.energy.temperature)
        if (std::abs(v - 0.5) > 1e-3) { diffused = true; break; }
    CHECK(diffused);

    // Fresh session + setState(captured) + capture again: T and refs survive.
    auto session2 = cfd::makeSession(res);
    REQUIRE(session2 != nullptr);
    REQUIRE(session2->setState(captured, error));
    const auto recaptured = session2->capture();
    REQUIRE(recaptured.hasEnergy());
    REQUIRE(recaptured.energy.temperature.size() == captured.energy.temperature.size());
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < captured.energy.temperature.size(); ++i)
        maxDiff = std::max(maxDiff, std::abs(recaptured.energy.temperature[i] -
                                             captured.energy.temperature[i]));
    CHECK(maxDiff == doctest::Approx(0.0));
    CHECK(recaptured.energyResidRef == doctest::Approx(captured.energyResidRef));
    CHECK(recaptured.lastEnergy == doctest::Approx(captured.lastEnergy));
}

// Continue with energy newly enabled: the restart snapshot has no T, so the
// run reseeds uniform initial temperature and proceeds; capture carries T.
TEST_CASE("cfd.energy.enable_on_continue_keeps_temperature") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    cfd::CaseSettings settings;
    settings.stopping.steady.fixedIterations = 3;
    settings.stopping.steady.maxIterations = 3;

    const cfd::InitConditions ic;
    const auto restart = session->initialize(ic, settings);
    REQUIRE(restart.hasFields());
    REQUIRE_FALSE(restart.hasEnergy());

    // Same run continued with energy switched on (snapshot still has no T).
    settings.energy = true;
    settings.conductivity = 10.0;
    settings.stopping.steady.fixedIterations = 6;
    settings.stopping.steady.maxIterations = 6;
    const cfd::RunHooks hooks;
    std::string error;
    REQUIRE(session->startRun(settings, {}, restart, hooks, error,
                              /*steadyIteration=*/3, 0.0, 0.0));
    session->solve();

    const auto captured = session->capture();
    REQUIRE(captured.hasEnergy());
    CHECK(captured.energy.temperature.size() == res.mesh2->nCells());
}

// Publishing: buildResult exposes Temperature only when energy is on, with
// per-cell values matching the snapshot.
TEST_CASE("cfd.energy.publishing_temperature_scalar") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    REQUIRE(res.mesh2 != nullptr);
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    std::string lid;
    double lidY = -1e300;
    for (const auto& [name, faces] : res.mesh2->boundaryGroups()) {
        for (std::size_t f : faces) {
            const double y = res.mesh2->faceCenterPtr(f)[1];
            if (y > lidY) { lidY = y; lid = name; }
        }
    }
    REQUIRE_FALSE(lid.empty());
    std::vector<cfd::PatchBC> bcs;
    for (const auto& name : res.mesh2->boundaryGroupNames()) {
        cfd::PatchBC bc;
        bc.patchName = name;
        if (name == lid) {
            bc.type = cfd::BCType::MovingWall;
            bc.u = 1.0;
            bc.temperature = 1.0;
        } else {
            bc.temperature = 0.0;
        }
        bcs.push_back(bc);
    }

    cfd::CaseSettings settings;
    settings.energy = true;
    settings.conductivity = 10.0;
    settings.stopping.steady.fixedIterations = 3;
    settings.stopping.steady.maxIterations = 3;

    cfd::InitConditions ic;
    ic.temperature = 0.5;
    const auto restart = session->initialize(ic, settings);
    const cfd::RunHooks hooks;
    std::string error;
    REQUIRE(session->startRun(settings, bcs, restart, hooks, error));
    session->solve();
    const auto captured = session->capture();
    REQUIRE(captured.hasEnergy());

    const auto rm = session->buildResult(res.renderMesh, captured, settings, bcs);
    REQUIRE(rm != nullptr);
    CHECK(std::find(rm->availableScalarNames.begin(), rm->availableScalarNames.end(),
                    "Temperature") != rm->availableScalarNames.end());
    REQUIRE(rm->attributes.has_value());
    const auto it = rm->attributes->cellScalars.find("Temperature");
    REQUIRE(it != rm->attributes->cellScalars.end());
    REQUIRE(it->second.size() == captured.energy.temperature.size());
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < it->second.size(); ++i)
        maxDiff = std::max(maxDiff, std::abs(static_cast<double>(it->second[i]) -
                                             captured.energy.temperature[i]));
    CHECK(maxDiff < 1e-6);

    // Energy off in settings: no Temperature scalar published.
    cfd::CaseSettings offSettings = settings;
    offSettings.energy = false;
    const auto rmOff = session->buildResult(res.renderMesh, captured, offSettings, bcs);
    REQUIRE(rmOff != nullptr);
    CHECK(std::find(rmOff->availableScalarNames.begin(), rmOff->availableScalarNames.end(),
                    "Temperature") == rmOff->availableScalarNames.end());
}

// Live frames published during a run carry temperature (the display path
// contours from frame snapshots, not only from pause/end captures).
TEST_CASE("cfd.energy.live_frame_carries_temperature") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    cfd::CaseSettings settings;
    settings.energy = true;
    settings.conductivity = 10.0;
    settings.stopping.steady.fixedIterations = 3;
    settings.stopping.steady.maxIterations = 3;

    cfd::InitConditions ic;
    ic.temperature = 0.5;
    const auto restart = session->initialize(ic, settings);

    auto lastFrame = std::make_shared<cfd::SolutionSnapshot>();
    cfd::RunHooks hooks;
    hooks.frame = [lastFrame](const cfd::SolutionSnapshot& state) { *lastFrame = state; };
    std::string error;
    REQUIRE(session->startRun(settings, {}, restart, hooks, error));
    session->solve();

    REQUIRE(lastFrame->hasEnergy());
    CHECK(lastFrame->energy.temperature.size() == res.mesh2->nCells());
    bool finite = true;
    for (double v : lastFrame->energy.temperature)
        if (!std::isfinite(v)) finite = false;
    CHECK(finite);
}

// File checkpoint: temperature survives save/load, and mismatched loads
// (energy file read without a temperature field, and vice versa) still
// parse with the stream aligned.
TEST_CASE("cfd.energy.checkpoint_roundtrip") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    REQUIRE(res.mesh2 != nullptr);
    const auto& mesh = *res.mesh2;
    const std::size_t n = mesh.nCells();

    fvm::VectorField<2> u(mesh, 0.0);
    fvm::Field<2> p(mesh, 0.0);
    fvm::Field<2> temperature(mesh, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        u[0][i] = static_cast<double>(i % 7) * 0.01;
        p[i] = static_cast<double>(i % 5) * 0.1;
        temperature[i] = static_cast<double>(i % 11) * 0.05;
    }

    const auto tmpDir = std::filesystem::temp_directory_path();
    const std::string pathWithT = (tmpDir / "scirender_energy_cpt_with_t.bin").string();
    const std::string pathNoT = (tmpDir / "scirender_energy_cpt_without_t.bin").string();

    fvm::CheckpointConfig cfg;
    cfg.file = pathWithT;
    REQUIRE(fvm::Checkpoint::save<2>(cfg, 7, 0.1, 0.2, u, p, nullptr, nullptr, nullptr, &temperature));

    fvm::VectorField<2> u2(mesh, 0.0);
    fvm::Field<2> p2(mesh, 0.0);
    fvm::Field<2> temperature2(mesh, 0.0);
    std::size_t iter = 0;
    double cont = 0.0, mom = 0.0;
    REQUIRE(fvm::Checkpoint::load<2>(pathWithT, mesh, iter, cont, mom, u2, p2,
                                  nullptr, nullptr, nullptr, &temperature2));
    CHECK(iter == 7);
    double maxDiff = 0.0;
    for (std::size_t i = 0; i < n; ++i)
        maxDiff = std::max(maxDiff, std::abs(temperature2[i] - temperature[i]));
    CHECK(maxDiff == doctest::Approx(0.0));

    // Same file loaded without a temperature field: parses, T skipped.
    fvm::VectorField<2> u3(mesh, 0.0);
    fvm::Field<2> p3(mesh, 0.0);
    REQUIRE(fvm::Checkpoint::load<2>(pathWithT, mesh, iter, cont, mom, u3, p3,
                                  nullptr, nullptr, nullptr, nullptr));

    // File saved without T loaded with a field waiting: field untouched.
    cfg.file = pathNoT;
    REQUIRE(fvm::Checkpoint::save<2>(cfg, 3, 0.1, 0.2, u, p, nullptr, nullptr, nullptr, nullptr));
    fvm::Field<2> temperature3(mesh, -3.25);
    fvm::VectorField<2> u4(mesh, 0.0);
    fvm::Field<2> p4(mesh, 0.0);
    REQUIRE(fvm::Checkpoint::load<2>(pathNoT, mesh, iter, cont, mom, u4, p4,
                                  nullptr, nullptr, nullptr, &temperature3));
    CHECK(temperature3[0] == doctest::Approx(-3.25));

    std::error_code ec;
    std::filesystem::remove(pathWithT, ec);
    std::filesystem::remove(pathNoT, ec);
}
