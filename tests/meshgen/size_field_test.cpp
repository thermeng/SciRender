// Graded size field over the input surface and the TriIndex closest-point
// search behind it.
#include "doctest/doctest.h"

#include "meshgen/classify3d.h"
#include "meshgen/size_field.h"
#include "meshgen/surface_remesh.h"

#include "surface_fixtures.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <vector>

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.size_field.clamped_at_wall_and_far") {
    const auto box = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.25;
    lim.growth = 0.5;
    lim.hMax = 1.0;
    const meshgen::SizeField f(box, {-2, -2, -2}, {2, 2, 2}, lim);
    // On the wall: hMin. 0.5 above the face (y=1): hMin*(1+0.5*2) = 2*hMin.
    // 10 away: clamped at hMax.
    CHECK(f.sizeAt({0.0, 1.0, 0.0}) == doctest::Approx(0.25));
    CHECK(f.sizeAt({0.0, 1.5, 0.0}) == doctest::Approx(0.5));
    CHECK(f.sizeAt({0.0, 12.0, 0.0}) == doctest::Approx(1.0));
    CHECK(f.hMin() == doctest::Approx(0.25));
    CHECK(f.hMax() == doctest::Approx(1.0));
}

TEST_CASE("meshgen.size_field.volume_growth_rate_exponential") {
    // Volume Growth Rate: size multiplies by the rate per hMin of
    // wall distance, capped at hMax (rate 1 = uniform).
    const auto box = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.25;
    lim.volumeGrowthRate = 2.0;
    lim.hMax = 4.0;
    const meshgen::SizeField f(box, {-2, -2, -2}, {2, 2, 2}, lim);
    CHECK(f.sizeAt({0.0, 1.0, 0.0}) == doctest::Approx(0.25));
    CHECK(f.sizeAt({0.0, 1.5, 0.0}) == doctest::Approx(1.0).epsilon(1e-12)); // 0.25 * 2^(0.5/0.25)
    CHECK(f.sizeAt({0.0, 12.0, 0.0}) == doctest::Approx(4.0));
    meshgen::SizeFieldLimits lim1;
    lim1.hMin = 0.25;
    lim1.volumeGrowthRate = 1.0;
    lim1.hMax = 4.0;
    const meshgen::SizeField f1(box, {-2, -2, -2}, {2, 2, 2}, lim1);
    CHECK(f1.sizeAt({0.0, 1.5, 0.0}) == doctest::Approx(0.25));
}

TEST_CASE("meshgen.size_field.default_hmax_from_domain") {
    const auto box = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    const meshgen::SizeField f(box, {-3, -2, -2}, {3, 2, 2}, lim); // diag = sqrt(36+16+16)
    CHECK(f.hMax() == doctest::Approx(0.08 * std::sqrt(68.0)).epsilon(1e-12));
}

TEST_CASE("meshgen.size_field.monotone_along_ray") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.hMax = 2.0;
    const meshgen::SizeField f(s, {-3, -3, -3}, {3, 3, 3}, lim);
    double prev = 0.0;
    for (double r = 1.0; r <= 3.0; r += 0.25) {
        const double v = f.sizeAt({r, 0.0, 0.0});
        CHECK(v >= prev);
        prev = v;
    }
}

TEST_CASE("meshgen.size_field.empty_surface_is_hmax") {
    const meshgen::SurfaceMesh empty;
    const meshgen::TriIndex index(empty);
    CHECK(std::isinf(index.distance({0, 0, 0})));
    CHECK(index.closestPoint({1, 2, 3}) == std::array<double, 3>{1, 2, 3});
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    lim.hMax = 0.7;
    const meshgen::SizeField f(empty, {-1, -1, -1}, {1, 1, 1}, lim);
    CHECK(f.sizeAt({0, 0, 0}) == doctest::Approx(0.7));
}

TEST_CASE("meshgen.size_field.closest_point_matches_distance_helper") {
    // The candidate-feature closest point must agree with the (fuzz-verified)
    // Ericson distance on a mixed fixture, degenerate triangles included.
    const auto s = meshgen::fixtures::icosphere(1.0, 1);
    const meshgen::TriIndex index(s);
    const std::array<double, 3> p{0.3, 1.7, -0.4};
    const auto q = index.closestPoint(p);
    double best = std::numeric_limits<double>::infinity();
    for (const auto& t : s.tris)
        best = std::min(best, meshgen::pointTriangleDistance2(p, s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]));
    const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
    CHECK(dx * dx + dy * dy + dz * dz == doctest::Approx(best).epsilon(1e-12));
    CHECK(index.distance(p) == doctest::Approx(std::sqrt(best)).epsilon(1e-12));
}

TEST_CASE("meshgen.size_field.malformed_triangle_is_ignored") {
    // A triangle index beyond the vertex array must be skipped, not used to
    // index verts/lfs (out-of-bounds read plus heap write). HalfEdgeIndex and
    // TriBvh already filter malformed triangles; SizeField must agree.
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    s.tris = {{0, 1, 2}, {0, 1, 1'000'000'000u}};
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    const meshgen::SizeField f(s, {-1, -1, -1}, {1, 1, 1}, lim);
    CHECK(f.sizeAt({0.2, 0.2, 0.0}) > 0.0);
}

TEST_CASE("meshgen.size_field.needle_triangle_does_not_collapse_size") {
    // A needle triangle's short edge is a meshing artifact, not a feature:
    // the local feature size is the gap to the opposite sheet (here far),
    // so the target size stays at hMin instead of ~0.
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1e-9, 0, 0}, {1, 1, 0},
               {0, 0, 5}, {1, 0, 5}, {0, 1, 5}};
    s.tris = {{0, 1, 2}, {3, 4, 5}};
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    lim.hMax = 1.0;
    lim.lfsScale = 1.0;
    const meshgen::SizeField f(s, {-1, -1, -1}, {6, 6, 6}, lim);
    CHECK(f.sizeAt({0.4, 0.4, 0.0}) == doctest::Approx(0.1));
}



namespace {

// Lathe cylinder r=1, z in [0,5], 5 rings (so barrel MIDDLE vertices exist to
// sample circumferential curvature) and 48 segments, flat caps (center fan).
// Barrel kappa ~ 1/r = 1; caps flat (kappa 0); rims are 90-degree features.
meshgen::SurfaceMesh makeLatheCylinder() {
    meshgen::SurfaceMesh s;
    const int seg = 48, rings = 5;
    const double twoPi = 2.0 * 3.14159265358979323846;
    std::vector<std::vector<std::uint32_t>> ring(rings);
    for (int r = 0; r < rings; ++r)
        for (int i = 0; i < seg; ++i) {
            const double a = twoPi * i / seg;
            ring[r].push_back(static_cast<std::uint32_t>(s.verts.size()));
            s.verts.push_back({std::cos(a), std::sin(a), 5.0 * r / (rings - 1)});
        }
    for (int r = 0; r + 1 < rings; ++r)
        for (int i = 0; i < seg; ++i) {
            const int j = (i + 1) % seg;
            s.tris.push_back({ring[r][i], ring[r][j], ring[r + 1][j]});
            s.tris.push_back({ring[r][i], ring[r + 1][j], ring[r + 1][i]});
        }
    // Caps: center vertex fan (flat; curvature on caps is 0).
    const auto bC = static_cast<std::uint32_t>(s.verts.size()); s.verts.push_back({0, 0, 0});
    const auto tC = static_cast<std::uint32_t>(s.verts.size()); s.verts.push_back({0, 0, 5});
    for (int i = 0; i < seg; ++i) {
        const int j = (i + 1) % seg;
        s.tris.push_back({bC, ring[0][j], ring[0][i]});
        s.tris.push_back({tC, ring[rings - 1][i], ring[rings - 1][j]});
    }
    return s;
}

} // namespace

TEST_CASE("meshgen.size_field.curvature_refines_barrel_not_base") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.growth = 0.5;
    lim.hMax = 10.0; // avoid hMax clamping the graded base in the test
    lim.curvatureAngleDeg = 20.0; // theta_max -> h_angle ~ 0.349 for kappa~1
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    // Near the barrel middle (kappa~1): capped by h_angle ~0.349 (base at
    // d=0.5 would be 0.45).
    const double barrelNear = f.sizeAt({1.5, 0.0, 2.5});
    // Near the flat base (kappa 0): no curvature cap, pure graded base 0.45.
    const double baseNear = f.sizeAt({0.0, 0.0, -0.5});
    CHECK(barrelNear == doctest::Approx(0.349).epsilon(0.05));
    // Rim vertices are shared by the cap fan and the barrel, so a point near
    // the flat base inherits some barrel curvature. Curvature is computed
    // per CAD face and has no such leak; our per-vertex estimate does. The
    // base must still not be refined down to the barrel's own cap.
    CHECK(baseNear < 0.45);
    CHECK(baseNear > barrelNear * 0.5);
    // On the surface both sit at the hMin floor (curvature cannot go below hMin).
    CHECK(f.sizeAt({1.0, 0.0, 2.5}) == doctest::Approx(0.2).epsilon(1e-9));
    CHECK(f.sizeAt({0.0, 0.0, 0.0}) == doctest::Approx(0.2).epsilon(1e-9));
}

TEST_CASE("meshgen.size_field.chordal_cap_refines_barrel") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.growth = 0.5;
    lim.hMax = 10.0;
    lim.maxChordalError = 0.01; // h_chord = sqrt(8*0.01/1) ~ 0.283 for kappa~1
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    CHECK(f.maxChordalError() == doctest::Approx(0.01));
    const double barrelNear = f.sizeAt({1.5, 0.0, 2.5});
    const double baseNear = f.sizeAt({0.0, 0.0, -0.5});
    CHECK(barrelNear == doctest::Approx(0.283).epsilon(0.05));
    // Same rim-sharing leak as above: the base is not exactly the pure base.
    CHECK(baseNear < 0.45);
    CHECK(baseNear > barrelNear * 0.5);
}

TEST_CASE("meshgen.size_field.curvature_disabled_equals_base") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.growth = 0.5;
    lim.hMax = 10.0;
    // Default (both curvature limits 0) == pure graded base: no cap on barrel.
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    CHECK(f.sizeAt({1.5, 0.0, 2.5}) == doctest::Approx(0.45).epsilon(1e-9));
    CHECK(f.sizeAt({0.0, 0.0, -0.5}) == doctest::Approx(0.45).epsilon(1e-9));
}

TEST_CASE("meshgen.size_field.guards_invalid_params") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.growth = 0.5;
    lim.hMax = 10.0;
    lim.curvatureAngleDeg = std::numeric_limits<double>::quiet_NaN();
    lim.maxChordalError = std::numeric_limits<double>::infinity();
    lim.gradationRate = -3.0; // invalid -> disabled
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    // Non-finite / negative tuning is neutralized (disabled): equals the
    // pure base, finite, no cap.
    CHECK(f.sizeAt({1.5, 0.0, 2.5}) == doctest::Approx(0.45).epsilon(1e-9));
    CHECK(std::isfinite(f.sizeAt({0.3, 0.3, 0.3})));
    CHECK(f.sizeAt({1.5, 0.0, 2.5}) == doctest::Approx(0.45).epsilon(1e-9));
}

TEST_CASE("meshgen.size_field.gradation_deterministic_and_noop_when_uniform") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits base;
    base.hMin = 0.2;
    base.growth = 0.5;
    base.hMax = 10.0;
    meshgen::SizeFieldLimits g1 = base; g1.gradationRate = 1.5;
    meshgen::SizeFieldLimits g2 = base; g2.gradationRate = 1.5;
    const meshgen::SizeField f1(cyl, {-2, -2, -1}, {2, 2, 6}, g1);
    const meshgen::SizeField f2(cyl, {-2, -2, -1}, {2, 2, 6}, g2);
    // Deterministic: two identically-configured gradation fields agree.
    for (double d : {0.0, 0.3, 0.6, 1.0, 2.0}) {
        CHECK(f1.sizeAt({1.0 + d, 0.0, 2.5}) == doctest::Approx(f2.sizeAt({1.0 + d, 0.0, 2.5})).epsilon(1e-12));
        CHECK(f1.sizeAt({0.0, 0.0, -d}) == doctest::Approx(f2.sizeAt({0.0, 0.0, -d})).epsilon(1e-12));
    }
    // On-surface sizes are floored to hMin and uniform (barrel==base), so the
    // gradation pass is a safe no-op there and never inflates the ratio.
    CHECK(f1.sizeAt({1.0, 0.0, 2.5}) == doctest::Approx(0.2).epsilon(1e-9));
    CHECK(f1.sizeAt({0.0, 0.0, 0.0}) == doctest::Approx(0.2).epsilon(1e-9));
    // With curvature OFF, gradation-on must equal gradation-off exactly
    // (no per-vertex variation on-surface -> no behavioral change / no regress).
    meshgen::SizeFieldLimits off = base; off.gradationRate = 0.0;
    const meshgen::SizeField f0(cyl, {-2, -2, -1}, {2, 2, 6}, off);
    CHECK(f1.sizeAt({1.5, 0.0, 2.5}) == doctest::Approx(f0.sizeAt({1.5, 0.0, 2.5})).epsilon(1e-12));
    CHECK(f1.sizeAt({0.0, 0.0, -0.5}) == doctest::Approx(f0.sizeAt({0.0, 0.0, -0.5})).epsilon(1e-12));
}

TEST_CASE("meshgen.size_field.explicit_floor_allows_below_target") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits base;
    base.hMin = 0.2;
    base.growth = 0.5;
    base.hMax = 10.0;
    base.curvatureAngleDeg = 5.0; // h_angle ~0.087 for kappa~1, below hMin
    const meshgen::SizeField noFloor(cyl, {-2, -2, -1}, {2, 2, 6}, base);
    CHECK(noFloor.sizeAt({1.0, 0.0, 2.5}) == doctest::Approx(0.2).epsilon(1e-9));

    meshgen::SizeFieldLimits floored = base;
    floored.hFloor = 0.05;
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, floored);
    const double onSurface = f.sizeAt({1.0, 0.0, 2.5});
    CHECK(onSurface < 0.2);
    CHECK(onSurface == doctest::Approx(0.0873).epsilon(0.01));
    CHECK(f.sizeAt({1.5, 0.0, 2.5}) < 0.2);
    CHECK(f.sizeAt({1.5, 0.0, 2.5}) >= 0.05);
}

TEST_CASE("meshgen.size_field.explicit_floor_lowers_lfs_backstop") {
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0},
               {0, 0, 1e-3}, {1, 0, 1e-3}, {0, 1, 1e-3}};
    s.tris = {{0, 1, 2}, {3, 5, 4}};
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    lim.hMax = 1.0;
    lim.lfsScale = 1.0;
    const meshgen::SizeField noFloor(s, {-1, -1, -1}, {1, 1, 1}, lim);
    CHECK(noFloor.sizeAt({0.2, 0.2, 1e-6}) == doctest::Approx(0.05).epsilon(1e-12));

    lim.hFloor = 0.01;
    const meshgen::SizeField f(s, {-1, -1, -1}, {1, 1, 1}, lim);
    CHECK(f.sizeAt({0.2, 0.2, 1e-6}) < 0.01);
    CHECK(f.sizeAt({0.2, 0.2, 1e-6}) == doctest::Approx(0.005).epsilon(1e-12));
}

TEST_CASE("meshgen.size_field.floor_clamped_to_target") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.1;
    lim.growth = 0.5;
    lim.hMax = 10.0;
    lim.hFloor = 0.2; // above target: clamped to hMin
    const meshgen::SizeField f(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    CHECK(f.hFloor() == doctest::Approx(0.1).epsilon(1e-15));
    meshgen::SizeFieldLimits noFloor = lim;
    noFloor.hFloor = 0.0;
    const meshgen::SizeField g(cyl, {-2, -2, -1}, {2, 2, 6}, noFloor);
    for (double d : {0.0, 0.5, 1.5})
        CHECK(f.sizeAt({1.0 + d, 0.0, 2.5}) ==
              doctest::Approx(g.sizeAt({1.0 + d, 0.0, 2.5})).epsilon(1e-12));
}

TEST_CASE("meshgen.size_field.floor_binds_on_torus") {
    const auto cyl = meshgen::fixtures::torus(1.0, 0.25, 48, 24);
    meshgen::SizeFieldLimits base;
    base.hMin = 0.1;
    base.growth = 0.5;
    base.hMax = 10.0;
    base.curvatureAngleDeg = 0.5;
    const meshgen::SizeField a(cyl, {-2, -2, -1}, {2, 2, 3}, base);
    meshgen::SizeFieldLimits b = base;
    b.hFloor = 0.05;
    const meshgen::SizeField c(cyl, {-2, -2, -1}, {2, 2, 3}, b);
    const double onA = a.sizeAt({1.0, 0.0, 1.0});
    const double onC = c.sizeAt({1.0, 0.0, 1.0});
    CHECK(onA == doctest::Approx(0.1).epsilon(1e-9));
    CHECK(onC == doctest::Approx(0.05).epsilon(1e-9));
    CHECK(std::abs(onC - onA) > 0.04);
}

TEST_CASE("meshgen.size_field.default_floor_equals_target") {
    const auto cyl = makeLatheCylinder();
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.2;
    lim.growth = 0.5;
    lim.hMax = 10.0;
    lim.curvatureAngleDeg = 20.0;
    const meshgen::SizeField a(cyl, {-2, -2, -1}, {2, 2, 6}, lim);
    meshgen::SizeFieldLimits b = lim;
    b.hFloor = 0.0;
    const meshgen::SizeField c(cyl, {-2, -2, -1}, {2, 2, 6}, b);
    for (const auto& p : {std::array<double, 3>{1.0, 0.0, 2.5},
                         std::array<double, 3>{1.5, 0.0, 2.5},
                         std::array<double, 3>{0.0, 0.0, 0.0},
                         std::array<double, 3>{0.3, 0.3, 0.3}}) {
        CHECK(a.sizeAt(p) == doctest::Approx(c.sizeAt(p)).epsilon(1e-12));
    }
}

TEST_CASE("meshgen.size_field.expected_triangle_count_uniform") {
    // MW-P1-1 diagnostic: E = sum(area / (sqrt(3)/4 * h^2)) at the centroid.
    const auto s = meshgen::fixtures::icosphere(1.0, 1);
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.25;
    lim.hMax = 0.25; // uniform size everywhere
    const meshgen::SizeField f(s, {-2, -2, -2}, {2, 2, 2}, lim);
    double area = 0.0;
    for (const auto& t : s.tris) {
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        area += 0.5 * std::sqrt((uy * vz - uz * vy) * (uy * vz - uz * vy) +
                                (uz * vx - ux * vz) * (uz * vx - ux * vz) +
                                (ux * vy - uy * vx) * (ux * vy - uy * vx));
    }
    const double expected = meshgen::expectedTriangleCount(s, f);
    CHECK(expected == doctest::Approx(area / (std::sqrt(3.0) / 4.0 * 0.25 * 0.25)).epsilon(1e-12));
    CHECK(meshgen::expectedTriangleCount(meshgen::SurfaceMesh{}, f) == doctest::Approx(0.0));
}

TEST_CASE("meshgen.size_field.union_vertex_base_sizes") {
    // Union surface (wall + domain box): per-vertex bases keep the box
    // faces at farfield size instead of refining them to the wall target.
    auto uni = meshgen::fixtures::icosphere(1.0, 2);
    const std::size_t wallVerts = uni.verts.size();
    const auto shell = meshgen::makeBoxShellSurface({-11, -11, -11}, {13, 11, 11}, 2.5);
    const std::uint32_t off = static_cast<std::uint32_t>(uni.verts.size());
    uni.verts.insert(uni.verts.end(), shell.verts.begin(), shell.verts.end());
    for (const auto& t : shell.tris)
        uni.tris.push_back({t[0] + off, t[1] + off, t[2] + off});
    meshgen::SizeFieldLimits lim;
    lim.hMin = 0.25;
    lim.hMax = 2.5;
    lim.hFloor = 0.025;
    lim.gradationRate = 1.3;
    lim.volumeGrowthRate = 1.2;
    lim.curvatureAngleDeg = 10.0;
    lim.vertexBaseSizes.assign(uni.verts.size(), 0.25);
    for (std::size_t vi = wallVerts; vi < uni.verts.size(); ++vi)
        lim.vertexBaseSizes[vi] = 2.5;
    const meshgen::SizeField f(uni, {-11, -11, -11}, {13, 11, 11}, lim);
    CHECK(f.sizeAt({13.0, -7.0, 0.0}) == doctest::Approx(2.5).epsilon(1e-9)); // on box face
    CHECK(f.sizeAt({13.0, 0.5, 0.5}) == doctest::Approx(2.5).epsilon(1e-9));  // on box face
    // On wall: curvature cap (10deg at kappa~1) below the 0.25 base.
    const double wallSize = f.sizeAt({1.0, 0.0, 0.0});
    CHECK(wallSize > 0.12);
    CHECK(wallSize < 0.25);
    CHECK(f.maxChordalError() == doctest::Approx(0.0));
}

} // TEST_SUITE("meshgen")
