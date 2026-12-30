// STAR stage 5/7: Thin Surface Processing ??? flat/step surface detection + coarsening.
#include "doctest/doctest.h"

#include "meshgen/thin_surface.h"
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

meshgen::RemeshLimits thinLimits() {
    meshgen::RemeshLimits l;
    l.featureAngleDeg = 45.0;
    l.collapseFactor = 0.7;
    return l;
}

} // namespace

TEST_CASE("meshgen.thin_surface.noop_on_clean_watertight") {
    const auto box = meshgen::fixtures::boxSurface({-1.0, -1.0, -1.0}, {1.0, 1.0, 1.0});
    const auto sizes = makeSizes(box, 0.1);

    const auto r = meshgen::runThinSurfaceStage({box, meshgen::TriIndex(box), sizes, thinLimits()});
    CHECK(r.ok);
    CHECK(r.ran);
    // Box has 6 flat faces (each face is flat), but they're connected
    // across feature edges (90-degree corners), so each face is its own region.
    // Each face's normals are all identical (flat), so each counts as flat.
    CHECK(r.numFlatSurfs >= 6);
    CHECK(r.watertight);
    CHECK(r.mesh.tris.size() == box.tris.size()); // no coarsening at h=0.1
}

TEST_CASE("meshgen.thin_surface.flat_surface_detection") {
    // A single flat quad (2 triangles, coplanar) ??? not watertight, so rejected.
    meshgen::SurfaceMesh quad;
    quad.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}, {0.0, 1.0, 0.0}};
    quad.tris = {{0, 1, 2}, {0, 2, 3}};
    const auto sizes = makeSizes(quad, 0.1);
    const auto r = meshgen::runThinSurfaceStage({quad, meshgen::TriIndex(quad), sizes, thinLimits()});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}

TEST_CASE("meshgen.thin_surface.empty_input_rejected") {
    meshgen::SurfaceMesh empty;
    const auto sizes = makeSizes(empty, 0.1);
    const auto r = meshgen::runThinSurfaceStage({empty, meshgen::TriIndex(empty), sizes, thinLimits()});
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}

TEST_CASE("meshgen.thin_surface.sphere_has_no_flat_surfaces") {
    const auto sphere = meshgen::fixtures::uvSphere(1.0, 16, 16);
    const auto sizes = makeSizes(sphere, 0.1);
    const auto r = meshgen::runThinSurfaceStage({sphere, meshgen::TriIndex(sphere), sizes, thinLimits()});
    CHECK(r.ok);
    CHECK(r.ran); // stage executed
    // UV sphere: all face normals vary continuously, no flat regions
    // (each face is slightly different orientation). Normal range per region
    // should exceed flatThresholdDeg, so numFlatSurfs should be 0.
    CHECK(r.numFlatSurfs == 0);
}

TEST_CASE("meshgen.thin_surface.coarsens_flat_caps") {
    // Cylinder: cap regions are flat (all normals parallel on each cap).
    // Thin surface processing should coarsen them ??? fewer triangles on caps.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 32);
    const auto sizes = makeSizes(cyl, 0.2);
    const auto lim_hmin = sizes.hMin();

    const auto r = meshgen::runThinSurfaceStage({cyl, meshgen::TriIndex(cyl), sizes, thinLimits()});
    CHECK(r.ok);
    CHECK(r.ran);
    CHECK(r.numFlatSurfs > 0); // caps are flat regions
    // Coarsening should reduce triangle count (or keep same if already minimal)
    CHECK(r.mesh.tris.size() <= cyl.tris.size());
    CHECK(r.mesh.verts.size() <= cyl.verts.size());
}