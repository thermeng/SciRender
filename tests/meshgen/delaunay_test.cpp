// 3D Delaunay tetrahedralization: volume, closure and degeneracy.
#include "doctest/doctest.h"

#include "meshgen/delaunay.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <map>
#include <random>
#include <vector>

namespace {

using Pt3 = std::array<double, 3>;

double tetVolume(const Pt3& a, const Pt3& b, const Pt3& c, const Pt3& d) {
    const Pt3 ad{a[0] - d[0], a[1] - d[1], a[2] - d[2]};
    const Pt3 bd{b[0] - d[0], b[1] - d[1], b[2] - d[2]};
    const Pt3 cd{c[0] - d[0], c[1] - d[1], c[2] - d[2]};
    const double det = ad[0] * (bd[1] * cd[2] - bd[2] * cd[1]) -
                       ad[1] * (bd[0] * cd[2] - bd[2] * cd[0]) +
                       ad[2] * (bd[0] * cd[1] - bd[1] * cd[0]);
    return std::abs(det) / 6.0;
}

double totalVolume(const std::vector<Pt3>& pts, const std::vector<meshgen::DelaunayTet>& tets) {
    double v = 0.0;
    for (const auto& t : tets)
        v += tetVolume(pts[t.v[0]], pts[t.v[1]], pts[t.v[2]], pts[t.v[3]]);
    return v;
}

struct FaceStats {
    std::size_t boundary = 0;
    std::size_t interior = 0;
    std::size_t overused = 0;
    double boundaryArea = 0.0;
};

FaceStats faceStats(const std::vector<Pt3>& pts, const std::vector<meshgen::DelaunayTet>& tets) {
    std::map<std::array<std::uint32_t, 3>, int> use;
    for (const auto& t : tets)
        for (int f = 0; f < 4; ++f) {
            std::array<std::uint32_t, 3> key{};
            int k = 0;
            for (int j = 0; j < 4; ++j)
                if (j != f) key[static_cast<std::size_t>(k++)] = t.v[static_cast<std::size_t>(j)];
            std::sort(key.begin(), key.end());
            ++use[key];
        }
    FaceStats s;
    for (const auto& [key, count] : use) {
        if (count == 1) {
            ++s.boundary;
            const Pt3& a = pts[key[0]];
            const Pt3& b = pts[key[1]];
            const Pt3& c = pts[key[2]];
            const Pt3 u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
            const Pt3 w{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
            const Pt3 cr{u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                         u[0] * w[1] - u[1] * w[0]};
            s.boundaryArea += 0.5 * std::sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
        } else if (count == 2) {
            ++s.interior;
        } else {
            ++s.overused;
        }
    }
    return s;
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.delaunay.cube_tetrahedralizes_the_box") {
    std::vector<Pt3> pts;
    for (int i = 0; i < 8; ++i)
        pts.push_back({(i & 1) ? 1.0 : 0.0, (i & 2) ? 1.0 : 0.0, (i & 4) ? 1.0 : 0.0});
    const auto r = meshgen::delaunay3d(pts);
    REQUIRE(r.ok);
    CHECK(r.tets.size() >= 5);
    CHECK(totalVolume(pts, r.tets) == doctest::Approx(1.0).epsilon(1e-12));
    const FaceStats fs = faceStats(pts, r.tets);
    CHECK(fs.overused == 0);   // every face shared by at most two tets
    CHECK(fs.boundary == 12);  // the cube's surface triangulation
    CHECK(fs.boundaryArea == doctest::Approx(6.0).epsilon(1e-12));
}

TEST_CASE("meshgen.delaunay.sphere_points_hull_is_closed") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    const auto r = meshgen::delaunay3d(sphere.verts);
    REQUIRE(r.ok);
    const FaceStats fs = faceStats(sphere.verts, r.tets);
    CHECK(fs.overused == 0);
    // Convex hull of points on a sphere: a closed surface.
    CHECK(fs.boundary > 0);
    const double v = totalVolume(sphere.verts, r.tets);
    CHECK(v == doctest::Approx(4.0 / 3.0 * 3.14159265358979323846).epsilon(0.1));
    // Euler characteristic of a ball: V - E + F - T == 1.
    std::map<std::array<std::uint32_t, 3>, int> faces;
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edges;
    std::vector<char> used(sphere.verts.size(), 0);
    std::size_t tets = r.tets.size();
    for (const auto& t : r.tets)
        for (int f = 0; f < 4; ++f) {
            std::array<std::uint32_t, 3> key{};
            int k = 0;
            for (int j = 0; j < 4; ++j)
                if (j != f) key[static_cast<std::size_t>(k++)] = t.v[static_cast<std::size_t>(j)];
            for (const auto id : key) used[id] = 1;
            std::sort(key.begin(), key.end());
            ++faces[key];
            for (int e = 0; e < 3; ++e) {
                auto a = key[static_cast<std::size_t>(e)];
                auto b = key[static_cast<std::size_t>((e + 1) % 3)];
                if (a > b) std::swap(a, b);
                ++edges[{a, b}];
            }
        }
    const std::size_t V = static_cast<std::size_t>(std::count(used.begin(), used.end(), 1));
    const std::size_t E = edges.size();
    const std::size_t F = faces.size();
    CHECK(static_cast<long>(V) - static_cast<long>(E) + static_cast<long>(F) -
              static_cast<long>(tets) ==
          1);
}

TEST_CASE("meshgen.delaunay.random_interior_points_keep_the_box_hull") {
    std::vector<Pt3> pts;
    for (int i = 0; i < 8; ++i)
        pts.push_back({(i & 1) ? 2.0 : 0.0, (i & 2) ? 2.0 : 0.0, (i & 4) ? 2.0 : 0.0});
    std::mt19937 rng(7);
    std::uniform_real_distribution<double> u(0.05, 1.95);
    for (int i = 0; i < 300; ++i) pts.push_back({u(rng), u(rng), u(rng)});
    const auto r = meshgen::delaunay3d(pts);
    REQUIRE(r.ok);
    CHECK(totalVolume(pts, r.tets) == doctest::Approx(8.0).epsilon(1e-9));
    const FaceStats fs = faceStats(pts, r.tets);
    CHECK(fs.overused == 0);
    CHECK(fs.boundaryArea == doctest::Approx(24.0).epsilon(1e-9)); // box surface
}

TEST_CASE("meshgen.delaunay.coplanar_points_are_refused") {
    const std::vector<Pt3> pts{{0, 0, 0}, {1, 0, 0}, {0, 1, 0}, {1, 1, 0}, {0.5, 0.5, 0}};
    const auto r = meshgen::delaunay3d(pts);
    CHECK_FALSE(r.ok);
    CHECK_FALSE(r.error.empty());
}

} // namespace meshgen
