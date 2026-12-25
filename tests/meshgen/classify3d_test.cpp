// 3D classification predicates: ray-parity point-in-solid (with tie
// fallbacks), triangle/AABB overlap, watertight report, spatial index.
#include "doctest/doctest.h"

#include "meshgen/classify3d.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <random>
#include <set>
#include <vector>

namespace {

using meshgen::fixtures::finiteCylinder;
using meshgen::fixtures::icosphere;

bool contains(const std::vector<std::uint32_t>& v, std::uint32_t x) {
    return std::find(v.begin(), v.end(), x) != v.end();
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.classify3d.point_in_out") {
    const auto sphere = icosphere(1.0, 2);
    const meshgen::SurfaceClassifier sphereCls(sphere);
    CHECK(meshgen::watertightReport(sphere).watertight);
    CHECK(sphereCls.inside({0.0, 0.0, 0.0}));
    CHECK(sphereCls.inside({0.5, 0.2, 0.1}));
    CHECK_FALSE(sphereCls.inside({2.0, 0.0, 0.0}));
    CHECK_FALSE(sphereCls.inside({0.0, 0.0, -1.5}));
    // One-off wrapper agrees with the classifier.
    CHECK(meshgen::pointInside3D(sphere, {0.5, 0.2, 0.1}) == sphereCls.inside({0.5, 0.2, 0.1}));

    const auto cyl = finiteCylinder(0.5, -1.5, 1.5, 32);
    const meshgen::SurfaceClassifier cylCls(cyl);
    CHECK(meshgen::watertightReport(cyl).watertight);
    CHECK(cylCls.inside({0.0, 0.0, 0.0}));
    CHECK(cylCls.inside({0.4, 0.0, 1.4}));
    CHECK_FALSE(cylCls.inside({0.0, 0.0, 1.6}));
    CHECK_FALSE(cylCls.inside({1.0, 0.0, 0.0}));
}

TEST_CASE("meshgen.classify3d.ray_tie_on_vertex") {
    const auto sphere = icosphere(1.0, 2);
    // Points scaled halfway toward the centre along a vertex direction
    // and an edge-midpoint direction: ties in the +X ray path are
    // likely; the answer must still be the geometrically true one and
    // deterministic across calls.
    const auto v = sphere.verts[3];
    const std::array<double, 3> pv{0.5 * v[0], 0.5 * v[1], 0.5 * v[2]};
    const auto& t0 = sphere.tris[0];
    const auto& ea = sphere.verts[t0[0]];
    const auto& eb = sphere.verts[t0[1]];
    const std::array<double, 3> pe{0.25 * (ea[0] + eb[0]), 0.25 * (ea[1] + eb[1]),
                                   0.25 * (ea[2] + eb[2])};
    const meshgen::SurfaceClassifier sphereCls(sphere);
    CHECK(sphereCls.inside(pv));
    CHECK(sphereCls.inside(pv));
    CHECK(sphereCls.inside(pe));
    // Exactly on a vertex: ambiguous by construction, but must be
    // deterministic (fallback chain terminates consistently).
    const bool a = sphereCls.inside(sphere.verts[0]);
    const bool b = sphereCls.inside(sphere.verts[0]);
    CHECK(a == b);
}

TEST_CASE("meshgen.classify3d.on_facet_point") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    const meshgen::SurfaceClassifier cls(sphere);
    const auto& t = sphere.tris[0];
    const auto& a = sphere.verts[t[0]];
    const auto& b = sphere.verts[t[1]];
    const auto& c = sphere.verts[t[2]];
    // Facet centroid (exactly on the facet) and its outward normal.
    std::array<double, 3> cen{(a[0] + b[0] + c[0]) / 3.0, (a[1] + b[1] + c[1]) / 3.0,
                              (a[2] + b[2] + c[2]) / 3.0};
    const double e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    double n[3] = {e1[1] * e2[2] - e1[2] * e2[1], e1[2] * e2[0] - e1[0] * e2[2],
                   e1[0] * e2[1] - e1[1] * e2[0]};
    const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
    for (double& v : n) v /= nl;
    // Orient outward (away from sphere centre).
    if (n[0] * cen[0] + n[1] * cen[1] + n[2] * cen[2] < 0.0)
        for (double& v : n) v = -v;
    const std::array<double, 3> pIn{cen[0] - n[0] * 1e-7, cen[1] - n[1] * 1e-7,
                                    cen[2] - n[2] * 1e-7};
    const std::array<double, 3> pOut{cen[0] + n[0] * 1e-7, cen[1] + n[1] * 1e-7,
                                     cen[2] + n[2] * 1e-7};
    CHECK(cls.inside(pIn));
    CHECK_FALSE(cls.inside(pOut));
    // On-facet point: must classify like its inward neighbour (the ray
    // fallback chain engages instead of counting a crossing at t~0).
    CHECK(cls.inside(cen) == cls.inside(pIn));
}

TEST_CASE("meshgen.classify3d.tri_box_overlap") {
    const std::array<double, 3> mn{0.0, 0.0, 0.0}, mx{1.0, 1.0, 1.0};
    // Piercing the box centre.
    CHECK(meshgen::triBoxOverlap({-1.0, 0.5, 0.5}, {2.0, 0.5, 0.5}, {0.5, 2.0, -1.0}, mn, mx));
    // Fully inside.
    CHECK(meshgen::triBoxOverlap({0.2, 0.2, 0.5}, {0.8, 0.2, 0.5}, {0.5, 0.8, 0.5}, mn, mx));
    // Tangent: triangle lying in the x=1 face plane (inclusive).
    CHECK(meshgen::triBoxOverlap({1.0, 0.2, 0.2}, {1.0, 0.8, 0.2}, {1.0, 0.5, 0.8}, mn, mx));
    // Same triangle offset 1e-6 outside the face.
    const double e = 1.0 + 1e-6;
    CHECK_FALSE(meshgen::triBoxOverlap({e, 0.2, 0.2}, {e, 0.8, 0.2}, {e, 0.5, 0.8}, mn, mx));
    // Diagonally displaced, no axis contact.
    CHECK_FALSE(meshgen::triBoxOverlap({2.0, 2.0, 2.0}, {3.0, 2.0, 2.0}, {2.0, 3.0, 2.0}, mn, mx));
    // Triangle beside the +X face with a clear margin: no overlap.
    CHECK_FALSE(meshgen::triBoxOverlap({1.4, 0.2, 0.2}, {1.4, 0.8, 0.2}, {2.2, 0.5, 0.5}, mn, mx));
}

TEST_CASE("meshgen.classify3d.point_triangle_distance_degenerate") {
    // Degenerate triangles collapse to their edges: the closest point may lie
    // on the one non-trivial segment, not on the repeated vertex.
    const std::array<double, 3> a{0.0, 0.0, 0.0}, b{0.0, 0.0, 0.0}, c{1.0, 0.0, 0.0};
    const std::array<double, 3> p{0.5, 1.0, 0.0};
    CHECK(meshgen::pointTriangleDistance2(p, a, b, c) == doctest::Approx(1.0));
    // Collinear third vertex: closest point is the segment midpoint again.
    const std::array<double, 3> d{2.0, 0.0, 0.0};
    CHECK(meshgen::pointTriangleDistance2(p, a, c, d) == doctest::Approx(1.0));
    // Fully collapsed: distance to the single point.
    CHECK(meshgen::pointTriangleDistance2(p, a, a, a) == doctest::Approx(1.25));
}

TEST_CASE("meshgen.classify3d.watertight_report") {
    const auto sphere = icosphere(1.0, 1);
    const auto ok = meshgen::watertightReport(sphere);
    CHECK(ok.watertight);
    CHECK(ok.tris == static_cast<int>(sphere.tris.size()));
    CHECK(ok.degenerate == 0);
    CHECK(ok.openEdges == 0);
    CHECK(ok.nonManifoldEdges == 0);

    auto holed = sphere;
    holed.tris.pop_back();
    const auto holedRep = meshgen::watertightReport(holed);
    CHECK_FALSE(holedRep.watertight);
    CHECK(holedRep.openEdges == 3);

    auto dup = sphere;
    dup.tris.push_back(sphere.tris[0]);
    const auto dupRep = meshgen::watertightReport(dup);
    CHECK_FALSE(dupRep.watertight);
    CHECK(dupRep.nonManifoldEdges == 3);

    const meshgen::SurfaceMesh empty;
    CHECK_FALSE(meshgen::watertightReport(empty).watertight);

    // Flipped winding on one triangle: its 3 edges lose their 1+1
    // directed balance (invalid winding -> non-manifold edges).
    auto flipped = sphere;
    std::swap(flipped.tris[0][1], flipped.tris[0][2]);
    const auto flipRep = meshgen::watertightReport(flipped);
    CHECK_FALSE(flipRep.watertight);
    CHECK(flipRep.nonManifoldEdges == 3);
    CHECK(flipRep.openEdges == 0);

    // Pinch vertex: two tetrahedra sharing exactly one vertex. Edge
    // counts are clean, but the shared vertex has two disjoint fans.
    meshgen::SurfaceMesh pinch;
    pinch.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                   {-1.0, 0.0, 0.0}, {0.0, -1.0, 0.0}, {0.0, 0.0, -1.0}};
    pinch.tris = {// tet 1 (apex 0), outward winding
                  {0, 2, 1}, {0, 1, 3}, {0, 3, 2}, {1, 2, 3},
                  // tet 2 (apex 0), outward winding
                  {0, 4, 5}, {0, 6, 4}, {0, 5, 6}, {4, 6, 5}};
    const auto pinchRep = meshgen::watertightReport(pinch);
    CHECK_FALSE(pinchRep.watertight);
    CHECK(pinchRep.openEdges == 0);
    CHECK(pinchRep.nonManifoldEdges == 0);
    CHECK(pinchRep.nonManifoldVerts == 1);

    // Degenerate detection needs the true cross product: the z component
    // used to be ux*vy - ux*vx, which reports the slanted triangle below
    // (normal exactly +z) as degenerate.
    meshgen::SurfaceMesh slanted;
    slanted.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}};
    slanted.tris = {{0, 1, 2}};
    CHECK(meshgen::watertightReport(slanted).degenerate == 0);
    slanted.verts[2] = {2.0, 0.0, 0.0}; // collinear
    CHECK(meshgen::watertightReport(slanted).degenerate == 1);
}

TEST_CASE("meshgen.classify3d.tri_index_candidates") {
    meshgen::SurfaceMesh s;
    std::mt19937 rng(42);
    std::uniform_real_distribution<double> dist(-2.0, 2.0);
    for (int i = 0; i < 200; ++i) {
        const auto base = static_cast<std::uint32_t>(s.verts.size());
        for (int k = 0; k < 3; ++k) s.verts.push_back({dist(rng), dist(rng), dist(rng)});
        s.tris.push_back({base, base + 1, base + 2});
    }
    const meshgen::TriIndex index(s);
    const std::array<double, 3> mn{-0.5, -0.5, -0.5}, mx{0.5, 0.5, 0.5};
    const auto cand = index.candidates(mn, mx);
    // Uniqueness.
    std::set<std::uint32_t> seen;
    for (auto id : cand) CHECK(seen.insert(id).second);
    // Superset: every truly overlapping tri is a candidate.
    for (std::uint32_t i = 0; i < s.tris.size(); ++i) {
        const auto& t = s.tris[i];
        if (meshgen::triBoxOverlap(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]], mn, mx))
            CHECK(contains(cand, i));
    }
    // Far-away query returns nothing.
    CHECK(index.candidates({10.0, 10.0, 10.0}, {11.0, 11.0, 11.0}).empty());
}

TEST_CASE("meshgen.classify3d.distance_capped_exact_cap") {
    // Regression: a true distance exactly equal to maxDist must be
    // reported as that distance, not +inf (strict-< pruning bug).
    const auto cyl = finiteCylinder(0.5, -1.5, 1.5, 32);
    const meshgen::SurfaceClassifier cls(cyl);
    const std::array<double, 3> p{0.0, 0.0, 2.5}; // exactly 1.0 above cap centre
    CHECK(cls.distanceCapped(p, 1.0) == doctest::Approx(1.0));
    CHECK(std::isinf(cls.distanceCapped(p, 0.999)));
    const meshgen::TriIndex index(cyl);
    CHECK(index.distanceCapped(p, 1.0) == doctest::Approx(1.0));
    CHECK(std::isinf(index.distanceCapped(p, 0.999)));
}

} // TEST_SUITE("meshgen")
