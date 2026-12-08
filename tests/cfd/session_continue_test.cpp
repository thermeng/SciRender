// Continue-run regression: a session started with a steady-iteration
// offset must keep numbering from that offset (the monitor/report plots
// append by absolute iteration). A second queueRestartState call without
// the offset used to overwrite the first, restarting numbering at 1.
#include "cfd/cfd_session.h"
#include "cfd/cfd_mesh_adapter.h"
#include "mesh/Mesh.h"
#include "support/test_support.h"

#include <doctest/doctest.h>

#include <string>
#include <vector>

TEST_CASE("cfd.session.continue_keeps_iteration_offset") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    cfd::CaseSettings settings;
    settings.stopping.steady.fixedIterations = 8; // absolute iteration limit
    settings.stopping.steady.maxIterations = 8;

    std::vector<int> seen;
    cfd::RunHooks hooks;
    hooks.iteration = [&seen](int iter, double, double) { seen.push_back(iter); };

    std::string error;
    // A populated restart snapshot, as a real Continue passes (the captured
    // live state) — an empty snapshot would skip the restart queue entirely.
    const cfd::InitConditions ic;
    const auto restart = session->initialize(ic, settings);
    REQUIRE(restart.hasFields());
    REQUIRE(session->startRun(settings, {}, restart, hooks, error,
                              /*steadyIteration=*/5, 0.0, 0.0));
    session->solve();

    // Fixed budget to iteration 8 from offset 5: hooks see 6, 7, 8.
    REQUIRE(seen.size() == 3);
    CHECK(seen.front() == 6);
    CHECK(seen.back() == 8);
}

// Residual normalization references are solver state: after restoring a
// snapshot and continuing, the first scaled continuity must not snap to
// 1.0 (the signature of a fresh normalization window).
TEST_CASE("cfd.session.continue_keeps_residual_normalization") {
    test_support::requireSample("cfd/CavityQuad_129x129.msh");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/CavityQuad_129x129.msh").string());
    REQUIRE(res.error.empty());
    REQUIRE(res.mesh2 != nullptr);
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    // Lid = boundary group with the highest face centres; drive it at u=1.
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
        if (name == lid) { bc.type = cfd::BCType::MovingWall; bc.u = 1.0; }
        bcs.push_back(bc);
    }

    cfd::CaseSettings settings;
    settings.stopping.steady.fixedIterations = 8;

    std::vector<double> cont1;
    cfd::RunHooks hooks1;
    hooks1.iteration = [&cont1](int, double cont, double) { cont1.push_back(cont); };
    std::string error;
    const cfd::InitConditions ic;
    const auto init = session->initialize(ic, settings);
    REQUIRE(session->startRun(settings, bcs, init, hooks1, error));
    session->solve();
    REQUIRE(cont1.size() == 8);

    const auto snap = session->capture();
    REQUIRE(snap.hasResidRefs);
    REQUIRE(snap.contResidRef > 0.0);

    settings.stopping.steady.fixedIterations = 11;
    std::vector<double> cont2;
    cfd::RunHooks hooks2;
    hooks2.iteration = [&cont2](int, double cont, double) { cont2.push_back(cont); };
    REQUIRE(session->startRun(settings, bcs, snap, hooks2, error,
                              /*steadyIteration=*/8, 0.0, 0.0));
    session->solve();
    REQUIRE(cont2.size() == 3);

    // Fresh normalization would report exactly 1.0 on the first step.
    CHECK(cont2.front() < 0.9);
    const auto snap2 = session->capture();
    CHECK(snap2.contResidRef == doctest::Approx(snap.contResidRef));
    // Refs stay frozen after the window; the sample counter keeps counting.
    CHECK(snap2.contRefSamples == snap.contRefSamples + 3);
}
