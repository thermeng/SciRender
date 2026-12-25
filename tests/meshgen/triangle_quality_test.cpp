// Shared 2r/R triangle quality, histogram, and report-only
// self-intersection counting used by the surface remesher.
#include "doctest/doctest.h"

#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_repair.h"
#include "meshgen/triangle_quality.h"

#include "surface_fixtures.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>

TEST_CASE("meshgen.quality.two_r_equilateral_is_one") {
    const auto q = meshgen::triangleQuality2rR({0, 0, 0}, {1, 0, 0},
                                              {0.5, std::sqrt(3.0) / 2.0, 0});
    CHECK(q == doctest::Approx(1.0).epsilon(1e-12));
}

TEST_CASE("meshgen.quality.two_r_345_is_point_eight") {
    // 3-4-5 right triangle: area 6, s 6, r 1, R 2.5 -> 2r/R = 0.8.
    const auto q = meshgen::triangleQuality2rR({0, 0, 0}, {3, 0, 0}, {0, 4, 0});
    CHECK(q == doctest::Approx(0.8).epsilon(1e-12));
}

TEST_CASE("meshgen.quality.two_r_degenerate_is_zero") {
    CHECK(meshgen::triangleQuality2rR({0, 0, 0}, {1, 0, 0}, {2, 0, 0}) == 0.0);
    CHECK(meshgen::triangleQuality2rR({0, 0, 0}, {0, 0, 0}, {1, 1, 0}) == 0.0);
}

TEST_CASE("meshgen.quality.histogram_matches_star_bins") {
    meshgen::QualityHistogram h;
    const double qs[] = {0.0005, 0.009, 0.049, 0.099, 0.199, 0.299, 0.399,
                        0.499, 0.599, 0.699, 0.799, 0.899, 1.0};
    for (const double q : qs) h.add(q);
    CHECK(h.total == 13);
    for (int i = 0; i < meshgen::QualityHistogram::kBins; ++i)
        CHECK(h.counts[i] == 1);
    CHECK(h.worst() == doctest::Approx(0.0005).epsilon(1e-15));
}

TEST_CASE("meshgen.quality.assess_reports_worst_histogram_and_subthreshold") {
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {0.5, std::sqrt(3.0) / 2.0, 0},
               {0, 0, 0}, {1, 0, 0}, {0.5, 1e-6, 0}};
    s.tris = {{0, 1, 2}, {3, 4, 5}};
    const auto r = meshgen::assessSurfaceQuality(s, 0.05);
    CHECK(r.faces == 2);
    CHECK(r.worst < 0.05);
    CHECK(r.subQuality == 1);
    CHECK(r.histogram.total == 2);
    CHECK(r.histogram.worst() == doctest::Approx(r.worst).epsilon(1e-15));
    CHECK(r.mean > r.worst);
}

TEST_CASE("meshgen.quality.assess_empty_and_single_triangle_are_safe") {
    meshgen::SurfaceMesh empty;
    const auto e = meshgen::assessSurfaceQuality(empty, 0.05);
    CHECK(e.faces == 0);
    CHECK(e.worst == 0.0);
    CHECK(e.histogram.total == 0);

    meshgen::SurfaceMesh one;
    one.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    one.tris = {{0, 1, 2}};
    const auto o = meshgen::assessSurfaceQuality(one, 0.0);
    CHECK(o.faces == 1);
    CHECK(o.worst > 0.0);
    CHECK(o.subQuality == 0);
}

TEST_CASE("meshgen.quality.self_intersections_manifold_is_zero") {
    const auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    CHECK(meshgen::countSelfIntersections(cube) == 0);
    const auto cyl = meshgen::fixtures::finiteCylinder(0.5, -1.0, 1.0, 24);
    CHECK(meshgen::countSelfIntersections(cyl) == 0);
}

TEST_CASE("meshgen.quality.self_intersections_crossing_pair_detected") {
    // T1 lies in z=0; T2 lies in x=1 and pierces T1's interior along a
    // segment (no shared vertices or edges).
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {2, 0, 0}, {0, 2, 0},
               {1, -1, -1}, {1, 3, -1}, {1, 1, 1}};
    s.tris = {{0, 1, 2}, {3, 4, 5}};
    CHECK(meshgen::countSelfIntersections(s) > 0);
}

TEST_CASE("meshgen.quality.remesh_report_carries_quality") {
    const auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    const std::array<double, 3> mn{-1, -1, -1}, mx{2, 2, 2};
    meshgen::SizeFieldLimits slim;
    slim.hMin = 0.25;
    slim.lfsScale = 0.0;
    const meshgen::SizeField sizes(cube, mn, mx, slim);
    meshgen::RemeshLimits lim;
    lim.maxAreaDrift = 2e-2;
    lim.iterations = 3;
    auto work = cube;
    const auto rep = meshgen::remeshSurface(work, sizes, lim);
    REQUIRE(rep.ok);
    CHECK(rep.qualityHistogram.total == work.tris.size());
    CHECK(rep.worstFaceQuality > 0.0);
    CHECK(rep.worstFaceQuality == doctest::Approx(rep.qualityHistogram.worst()).epsilon(1e-15));
    CHECK(rep.selfIntersectingPairs == 0);
    CHECK(rep.subFloorTriangles == 0);
}