// STAR stage 5/7: Curve Remeshing — curved feature chain detection + subdivision.
#include "doctest/doctest.h"

#include "meshgen/curve_remesh.h"
#include "meshgen/surface.h"
#include "meshgen/surface_halfedge.h"
#include "meshgen/surface_remesh.h"

#include "surface_fixtures.h"

#include <cmath>
#include <cstddef>
#include <string>
#include <vector>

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

meshgen::RemeshLimits curveLimits() {
    meshgen::RemeshLimits lim;
    lim.splitFactor = 1.3;
    lim.collapseFactor = 0.7;
    lim.minFaceQuality = 0.05;
    lim.minAngleDeg = 20.0;
    lim.minAngleFloorDeg = 5.0;
    lim.featureAngleDeg = 45.0;
    lim.maxAreaDrift = 2e-2;
    return lim;
}

} // namespace

TEST_CASE("meshgen.curve_remesh.box_chains_stay_watertight") {
    // Box edges are 90-degree feature edges → chains detected, but
    // subdivision must keep the closed surface watertight.
    const auto box = meshgen::fixtures::boxSurface({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
    const auto sizes = makeSizes(box, 0.1);
    const auto lim = curveLimits();
    const meshgen::TriIndex origIndex(box);

    const auto r = meshgen::runCurveRemeshStage({box, origIndex, sizes, lim});
    CHECK(r.ok);
    CHECK(r.watertight);
    CHECK(r.curveChainsProcessed > 0);       // box corners are feature chains
    CHECK(r.mesh.tris.size() >= box.tris.size()); // split or unchanged
}

TEST_CASE("meshgen.curve_remesh.cylinder_refines_rim_loops") {
    // Cylinder has 90-degree rim circles (top/bottom) = feature-edge chains.
    // With a fine target size the rim edges are coarser than h and get
    // subdivided → more vertices.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 32);
    const auto sizes = makeSizes(cyl, 0.05);
    const meshgen::TriIndex origIndex(cyl);
    const auto chains = meshgen::findCurvedFeatureChains(cyl, 45.0);
    CHECK(chains.size() >= 2); // top + bottom rim loops
    const auto subdivided = meshgen::subdivideCurveChains(cyl, sizes, origIndex, chains);
    CHECK(subdivided.tris.size() > cyl.tris.size());
    CHECK(subdivided.verts.size() > cyl.verts.size());

    const auto lim = curveLimits();
    const auto r = meshgen::runCurveRemeshStage({cyl, origIndex, sizes, lim});
    CHECK(r.ok);
    CHECK(r.watertight);
    CHECK(r.curveChainsProcessed > 0);
    CHECK(r.vertsAdded > 0);
}

TEST_CASE("meshgen.curve_remesh.no_split_when_rim_already_fine") {
    // Coarse target (h = 1) on a 32-segment cylinder: rim edges (~0.19) are
    // already much finer than h, so no split happens.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 32);
    const auto sizes = makeSizes(cyl, 1.0);
    const meshgen::TriIndex origIndex(cyl);
    const auto chains = meshgen::findCurvedFeatureChains(cyl, 45.0);
    CHECK(chains.size() >= 2);
    const auto subdivided = meshgen::subdivideCurveChains(cyl, sizes, origIndex, chains);
    CHECK(subdivided.tris.size() == cyl.tris.size());
    CHECK(subdivided.verts.size() == cyl.verts.size());
}

TEST_CASE("meshgen.curve_remesh.empty_input_rejected") {
    meshgen::SurfaceMesh empty;
    const auto sizes = makeSizes(empty, 0.1);
    const auto lim = curveLimits();
    const meshgen::TriIndex origIndex(empty);

    const auto r = meshgen::runCurveRemeshStage({empty, origIndex, sizes, lim});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}

TEST_CASE("meshgen.curve_remesh.non_watertight_rejected") {
    // Single triangle — not watertight.
    meshgen::SurfaceMesh tri;
    tri.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}};
    tri.tris = {{0, 1, 2}};
    const auto sizes = makeSizes(tri, 0.1);
    const auto lim = curveLimits();
    const meshgen::TriIndex origIndex(tri);

    const auto r = meshgen::runCurveRemeshStage({tri, origIndex, sizes, lim});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}
