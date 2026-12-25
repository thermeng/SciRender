// Surface growth-rate grading pass (Task 4): splits interior edges longer
// than surfaceGrowthRate times the adjacent quad's longest perimeter edge,
// protects feature edges, is a no-op at growth 1.0, and is idempotent.
#include "doctest/doctest.h"

#include "meshgen/size_field.h"
#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_remesh_staged.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace {

meshgen::SurfaceMesh diamondFlat() {
    // Planar rhombus; the long diagonal a-b is 2x the short edges, so it
    // violates growth 1.3 but is not a feature edge (coplanar).
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {0.5, 0.02, 0}, {0.5, -0.02, 0}};
    s.tris = {{0, 2, 1}, {0, 1, 3}};
    return s;
}

meshgen::SurfaceMesh roofRidge() {
    // Long ridge a-b with ~90-degree dihedral: a feature edge that must be
    // protected even though it is long next to short perimeter edges.
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {0.5, 0.02, 0}, {0.5, 0, 0.02}};
    s.tris = {{0, 2, 1}, {0, 1, 3}};
    return s;
}

meshgen::SizeField makeSizes(const meshgen::SurfaceMesh& s, double hMin) {
    std::array<double, 3> mn{std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::infinity(),
                           std::numeric_limits<double>::infinity()};
    std::array<double, 3> mx{-std::numeric_limits<double>::infinity(),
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
    return meshgen::SizeField(s, mn, mx, lim);
}

// Tetrahedron with outward winding (the face opposite each vertex is
// oriented away from the centroid), so watertightReport accepts it.
meshgen::SurfaceMesh outwardTetra(std::array<double, 3> p0, std::array<double, 3> p1,
                                  std::array<double, 3> p2, std::array<double, 3> p3) {
    const std::array<std::array<double, 3>, 4> p = {p0, p1, p2, p3};
    meshgen::SurfaceMesh s;
    for (const auto& v : p) s.verts.push_back(v);
    std::array<double, 3> cent{0.0, 0.0, 0.0};
    for (const auto& v : p)
        for (int d = 0; d < 3; ++d) cent[d] += v[d];
    for (double& x : cent) x /= 4.0;
    for (int f = 0; f < 4; ++f) {
        int a = (f + 1) % 4, b = (f + 2) % 4, c = (f + 3) % 4;
        const auto& pa = p[a], pb = p[b], pc = p[c];
        const double ux = pb[0] - pa[0], uy = pb[1] - pa[1], uz = pb[2] - pa[2];
        const double vx = pc[0] - pa[0], vy = pc[1] - pa[1], vz = pc[2] - pa[2];
        const double nx = uy * vz - uz * vy;
        const double ny = uz * vx - ux * vz;
        const double nz = ux * vy - uy * vx;
        const double toward = (cent[0] - pa[0]) * nx + (cent[1] - pa[1]) * ny +
                              (cent[2] - pa[2]) * nz;
        if (toward < 0.0) std::swap(b, c);
        s.tris.push_back({static_cast<std::uint32_t>(a), static_cast<std::uint32_t>(b),
                          static_cast<std::uint32_t>(c)});
    }
    return s;
}

meshgen::RemeshLimits gradingLimits(double growth) {
    meshgen::RemeshLimits lim;
    lim.surfaceGrowthRate = growth;
    lim.minAngleFloorDeg = 5.0;
    lim.featureAngleDeg = 45.0;
    lim.maxAreaDrift = 2e-2;
    return lim;
}

} // namespace

TEST_CASE("meshgen.growth.grading_splits_long_edge_next_to_short_edges") {
    auto surf = diamondFlat();
    const auto sizes = makeSizes(surf, 0.01);
    const auto lim = gradingLimits(1.3);
    const auto origIndex = meshgen::TriIndex(surf);

    const auto g = meshgen::remesh_detail::gradingPass(surf, origIndex, sizes, lim, 8);
    INFO("splits=" << g.splits << " faces=" << g.mesh.tris.size()
                   << " maxRatio=" << g.maxNeighborEdgeRatio);
    REQUIRE(g.active);
    CHECK(g.splits == 1);
    CHECK(g.mesh.tris.size() == 4);
    CHECK(g.mesh.verts.size() == surf.verts.size() + 1);
    // The long diagonal is gone; the worst remaining edge/perimeter ratio is
    // within the growth limit (feature/boundary edges excluded).
    CHECK(g.maxNeighborEdgeRatio <= 1.3 + 1e-9);
}

TEST_CASE("meshgen.growth.grading_skips_feature_edges") {
    auto surf = roofRidge();
    const auto sizes = makeSizes(surf, 0.01);
    const auto lim = gradingLimits(1.3);
    const auto origIndex = meshgen::TriIndex(surf);

    const meshgen::HalfEdgeIndex idx(surf, {45.0});
    CHECK(idx.isFeatureEdge(0, 1)); // the long ridge is a ~90-degree crease

    const auto g = meshgen::remesh_detail::gradingPass(surf, origIndex, sizes, lim, 8);
    REQUIRE(g.active);
    CHECK(g.splits == 0);
    CHECK(g.mesh.verts == surf.verts);
    CHECK(g.mesh.tris == surf.tris);
    // The only interior edge is the protected feature, so there is no
    // non-feature ratio violation to report.
    CHECK(g.maxNeighborEdgeRatio == 0.0);
}

TEST_CASE("meshgen.growth.disabled_at_one_is_noop") {
    auto surf = diamondFlat();
    const auto copy = surf;
    const auto sizes = makeSizes(surf, 0.01);
    const auto lim = gradingLimits(1.0);
    const auto origIndex = meshgen::TriIndex(surf);

    const auto g = meshgen::remesh_detail::gradingPass(surf, origIndex, sizes, lim, 8);
    CHECK_FALSE(g.active);
    CHECK(g.splits == 0);
    CHECK(g.mesh.verts == copy.verts);
    CHECK(g.mesh.tris == copy.tris);
}

TEST_CASE("meshgen.grading_pass_is_idempotent") {
    auto surf = diamondFlat();
    const auto sizes = makeSizes(surf, 0.01);
    const auto lim = gradingLimits(1.3);

    const auto origIndex = meshgen::TriIndex(surf);
    const auto once = meshgen::remesh_detail::gradingPass(surf, origIndex, sizes, lim, 8);
    REQUIRE(once.splits == 1);

    const auto againIndex = meshgen::TriIndex(once.mesh);
    const auto twice = meshgen::remesh_detail::gradingPass(
        once.mesh, againIndex, sizes, lim, 8);
    CHECK(twice.splits == 0);
    CHECK(twice.mesh.verts == once.mesh.verts);
    CHECK(twice.mesh.tris == once.mesh.tris);
    CHECK(twice.maxNeighborEdgeRatio <= 1.3 + 1e-9);
}

TEST_CASE("meshgen.growth.staged_grading_stage_splits_and_reports") {
    // Flat quad split by its long diagonal a-b: global limits (h=1.0) leave
    // it alone (1.2 < 1.3*h, short edges > 0.7*h), but the 1.3 growth rate
    // requires splitting it (1.2 / 0.72 > 1.3).
    const auto surf =
        outwardTetra({0, 0, 0}, {1.2, 0, 0}, {0.6, 0.4, 0.05}, {0.6, -0.4, 0.02});

    const auto sizes = makeSizes(surf, 1.0);
    meshgen::RemeshLimits lim;
    lim.surfaceGrowthRate = 1.3;
    lim.minAngleFloorDeg = 5.0;
    lim.featureAngleDeg = 45.0;
    lim.maxAreaDrift = 2e-2;

    meshgen::RemeshStageOptions opts;
    opts.useGrading = true;
    opts.gradingPasses = 8;

    auto work = surf;
    const auto rep = meshgen::remeshSurfaceStaged(work, sizes, lim, opts);
    INFO("stages=" << rep.stages.size() << " kept=" << rep.keptStage
                   << " finalF=" << work.tris.size());
    REQUIRE(rep.final.ok);
    CHECK(meshgen::watertightReport(work).watertight);

    bool foundGrading = false;
    for (const auto& st : rep.stages) {
        if (st.name != "grading") continue;
        foundGrading = true;
        CHECK(st.gradingSplits == 1);
        CHECK(st.facesAfter == 6); // 4 input + 2 from splitting the diagonal
        CHECK(st.maxNeighborEdgeRatio <= 1.3 + 1e-9);
    }
    CHECK(foundGrading);
    CHECK(rep.stages[rep.keptStage].facesAfter == work.tris.size());
}
