// Staged remesher driver: stage metrics, best-stage retention, and the
// phase runner refactor. The driver is header-only and Qt-free.
#include "doctest/doctest.h"

#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_remesh_staged.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

namespace {

meshgen::SizeField makeSizes(const meshgen::SurfaceMesh& s, double hMin) {
    double mn[3] = {std::numeric_limits<double>::infinity(),
                    std::numeric_limits<double>::infinity(),
                    std::numeric_limits<double>::infinity()};
    double mx[3] = {-std::numeric_limits<double>::infinity(),
                    -std::numeric_limits<double>::infinity(),
                    -std::numeric_limits<double>::infinity()};
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) {
            mn[d] = std::min(mn[d], v[d]);
            mx[d] = std::max(mx[d], v[d]);
        }
    meshgen::SizeFieldLimits lim;
    lim.hMin = hMin;
    lim.lfsScale = 0.0;
    return meshgen::SizeField(s, {mn[0], mn[1], mn[2]}, {mx[0], mx[1], mx[2]}, lim);
}

double minAngleDeg(const meshgen::SurfaceMesh& s) {
    double best = 180.0;
    for (const auto& t : s.tris)
        for (int i = 0; i < 3; ++i) {
            const auto& p = s.verts[t[i]];
            const auto& a = s.verts[t[(i + 1) % 3]];
            const auto& b = s.verts[t[(i + 2) % 3]];
            const double ux = a[0] - p[0], uy = a[1] - p[1], uz = a[2] - p[2];
            const double vx = b[0] - p[0], vy = b[1] - p[1], vz = b[2] - p[2];
            const double lu = std::sqrt(ux * ux + uy * uy + uz * uz);
            const double lv = std::sqrt(vx * vx + vy * vy + vz * vz);
            if (lu <= 0.0 || lv <= 0.0) return 0.0;
            double cs = std::clamp((ux * vx + uy * vy + uz * vz) / (lu * lv), -1.0, 1.0);
            best = std::min(best, std::acos(cs) * 180.0 / 3.14159265358979323846);
        }
    return best;
}

meshgen::RemeshLimits coarseLimits() {
    meshgen::RemeshLimits lim;
    lim.maxAreaDrift = 2e-2;
    lim.iterations = 5;
    return lim;
}

} // namespace

TEST_CASE("meshgen.remesh.staged_near_duplicate_feature_pair_collapses") {
    // Wedge (airfoil-like) prism: sharp TE edge U-D along z, with two
    // stations 0.02 apart (z=5 and z=5.02) creating near-duplicate vertex
    // pairs along every longitudinal edge. The short-edge collapse used to
    // skip feature-involved edges forever, leaving needle strip triangles
    // (min angle ~0.1 deg) through every staged pass.
    meshgen::SurfaceMesh surf;
    const double stations[] = {0.0, 2.5, 5.0, 5.02, 7.5, 10.0};
    for (const double z : stations) {
        surf.verts.push_back({0.0, 0.0, z});   // L (index 3j)
        surf.verts.push_back({10.0, 1.0, z});  // U (index 3j+1)
        surf.verts.push_back({10.0, -1.0, z}); // D (index 3j+2)
    }
    auto V = [](std::size_t j, std::size_t k) { return static_cast<std::uint32_t>(3 * j + k); };
    for (std::size_t j = 0; j + 1 < 6; ++j) {
        const auto L0 = V(j, 0), U0 = V(j, 1), D0 = V(j, 2);
        const auto L1 = V(j + 1, 0), U1 = V(j + 1, 1), D1 = V(j + 1, 2);
        surf.tris.push_back({L0, U1, U0}); // top (+y)
        surf.tris.push_back({L0, L1, U1});
        surf.tris.push_back({D0, L1, L0}); // bottom (-y)
        surf.tris.push_back({D0, D1, L1});
        surf.tris.push_back({U0, D1, D0}); // TE (+x)
        surf.tris.push_back({U0, U1, D1});
    }
    surf.tris.push_back({V(0, 0), V(0, 1), V(0, 2)}); // near cap (-z)
    surf.tris.push_back({V(5, 0), V(5, 2), V(5, 1)}); // far cap (+z)
    REQUIRE(meshgen::watertightReport(surf).watertight);
    REQUIRE(minAngleDeg(surf) < 5.0); // fixture really has the needle strip

    const auto sizes = makeSizes(surf, 1.0);
    meshgen::RemeshLimits lim;
    lim.maxAreaDrift = 2e-2;
    meshgen::RemeshStageOptions opts;
    opts.useGrading = true;
    opts.useQualityCleanup = true;
    const auto rep = meshgen::remeshSurfaceStaged(surf, sizes, lim, opts);
    INFO(rep.final.error);
    REQUIRE(rep.final.ok);
    CHECK(meshgen::watertightReport(surf).watertight);
    // The wedge's own LE corner angle is ~11.3 deg, so 10 deg is the
    // geometric floor here; the needle strip was at ~1 deg before the fix.
    CHECK(minAngleDeg(surf) >= 10.0);
}

TEST_CASE("meshgen.remesh.staged_reports_stages_and_best") {
    const auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    const auto sizes = makeSizes(cube, 0.25);
    meshgen::RemeshLimits lim = coarseLimits();
    meshgen::RemeshStageOptions opts; // grading/cleanup are off in this task
    auto work = cube;
    const auto rep = meshgen::remeshSurfaceStaged(work, sizes, lim, opts);
    INFO("stages=" << rep.stages.size() << " kept=" << rep.keptStage
                  << " finalF=" << work.tris.size());
    REQUIRE(rep.final.ok);
    CHECK(work.tris.size() == rep.stages[rep.keptStage].facesAfter);
    CHECK(rep.stages.front().name == "input");
    CHECK(rep.stages.back().name == "post");
    CHECK(rep.stages.back().ok);
    CHECK(rep.keptStage < rep.stages.size());
    CHECK(rep.stages[rep.keptStage].ok);
    CHECK(rep.stages[rep.keptStage].facesAfter == work.tris.size());
    CHECK(rep.stages[0].facesAfter == cube.tris.size());
}


TEST_CASE("meshgen.remesh.staged_invalid_input_keeps_input") {
    meshgen::SurfaceMesh bad;
    bad.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    bad.tris = {{0, 1, 2}}; // single open triangle: not watertight
    const auto sizes = makeSizes(bad, 0.1);
    const auto rep = meshgen::remeshSurfaceStaged(bad, sizes, coarseLimits());
    CHECK_FALSE(rep.final.ok);
    CHECK(rep.keptFromInput);
    CHECK(rep.final.error.find("watertight") != std::string::npos);
    CHECK(rep.stages.front().facesAfter == 1);
}

TEST_CASE("meshgen.remesh.apply_phases_full_matches_remesh_surface") {
    const auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    const auto sizes = makeSizes(cube, 0.3);
    meshgen::RemeshLimits lim = coarseLimits();
    lim.iterations = 2;

    auto a = cube;
    const auto ra = meshgen::remeshSurface(a, sizes, lim);
    REQUIRE(ra.ok);

    auto b = cube;
    const meshgen::SurfaceMesh orig = cube;
    const meshgen::TriIndex origIndex(orig);
    meshgen::RemeshReport counts;
    for (int i = 0; i < 2; ++i)
        b = meshgen::remesh_detail::applyRemeshPhases(
            b, origIndex, sizes, lim, meshgen::kAllPhases, counts);

    CHECK(b.verts == a.verts);
    CHECK(b.tris == a.tris);
    CHECK(counts.splits == ra.splits);
    CHECK(counts.collapses == ra.collapses);
    CHECK(counts.flips == ra.flips);
}

TEST_CASE("meshgen.remesh.global_runs_to_no_change") {
    // The global limits stage has no user-tunable iteration/convergence
    // controls: it sweeps until a sweep changes nothing.
    const auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    const auto sizes = makeSizes(cube, 0.25);
    auto work = cube;
    const auto rep = meshgen::remeshSurfaceStaged(work, sizes, coarseLimits());
    REQUIRE(rep.final.ok);
    bool foundGlobal = false;
    for (const auto& st : rep.stages) {
        if (st.name != "global") continue;
        foundGlobal = true;
        CHECK(st.ok);
        CHECK(st.stoppedReason == "no-change");
        CHECK(st.iterationsUsed >= 1);
    }
    CHECK(foundGlobal);
}
