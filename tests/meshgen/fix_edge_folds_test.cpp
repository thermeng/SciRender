// STAR stage 1/7: Fix Edge Folds — overlapping face detection and repair.
#include "doctest/doctest.h"

#include "meshgen/fix_edge_folds.h"
#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_remesh_staged.h"
#include "meshgen/triangle_quality.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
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

meshgen::RemeshLimits foldLimits() {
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

// Build a watertight box with one duplicate triangle appended (overlapping
// face on top of an existing face).
meshgen::SurfaceMesh boxWithDuplicateFace() {
    const auto box = meshgen::fixtures::boxSurface({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
    meshgen::SurfaceMesh out = box;
    // Duplicate the first triangle (exact same 3 vertices) -> overlapping face.
    out.tris.push_back(box.tris[0]);
    return out;
}

} // namespace

TEST_CASE("meshgen.fix_edge_folds.noop_on_clean_input") {
    const auto box = meshgen::fixtures::boxSurface({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
    const auto sizes = makeSizes(box, 0.1);
    const auto lim = foldLimits();
    const meshgen::TriIndex origIndex(box);

    const auto r = meshgen::runFixEdgeFoldsStage({box, origIndex, sizes, lim});
    CHECK(r.ok);
    CHECK(r.foldFacesFixed == 0);
    CHECK(r.watertight);
    CHECK(r.areaDrift == 0.0);
    CHECK(r.mesh.tris.size() == box.tris.size());
    CHECK(r.mesh.verts.size() == box.verts.size());
}

TEST_CASE("meshgen.fix_edge_folds.detects_overlapping_faces") {
    const auto box = boxWithDuplicateFace();
    const auto sizes = makeSizes(box, 0.1);
    const auto lim = foldLimits();
    const meshgen::TriIndex origIndex(box);

    const auto r = meshgen::runFixEdgeFoldsStage({box, origIndex, sizes, lim});
    CHECK(r.ok);
    CHECK(r.foldFacesFixed > 0); // duplicate triangle creates overlapping edges
    CHECK(r.watertight);
    CHECK(std::isfinite(r.areaDrift));
    // After repair, the duplicate triangle should be gone (fold fixed).
    CHECK(r.mesh.tris.size() <= box.tris.size());
}

TEST_CASE("meshgen.fix_edge_folds.rolls_back_on_non_watertight_input") {
    // A single triangle is not watertight (has boundary edges).
    meshgen::SurfaceMesh tri;
    tri.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}};
    tri.tris = {{0, 1, 2}};
    const auto sizes = makeSizes(tri, 0.1);
    const auto lim = foldLimits();
    const meshgen::TriIndex origIndex(tri);

    const auto r = meshgen::runFixEdgeFoldsStage({tri, origIndex, sizes, lim});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
    CHECK(r.foldFacesFixed == 0);
}

TEST_CASE("meshgen.fix_edge_folds.empty_input_rejected") {
    meshgen::SurfaceMesh empty;
    const auto sizes = makeSizes(empty, 0.1);
    const auto lim = foldLimits();
    const meshgen::TriIndex origIndex(empty);

    const auto r = meshgen::runFixEdgeFoldsStage({empty, origIndex, sizes, lim});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}
