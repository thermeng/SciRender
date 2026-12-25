// Surface repair: welding, degenerate removal, orientation, hole filling and
// self-intersection reporting. Every fixture has a known defect, so each
// counter is pinned rather than approximated.
#include "doctest/doctest.h"

#include "meshgen/classify3d.h"
#include "meshgen/surface_repair.h"
#include "surface_fixtures.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace {

using meshgen::SurfaceMesh;

// Unit box, optionally with every triangle owning its own copy of its three
// corners (the shape an STL parser produces before welding).
SurfaceMesh cubeSurface(bool splitEveryVertex) {
    auto s = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    if (!splitEveryVertex) return s;
    const auto weldedVerts = s.verts;
    const auto tris = s.tris;
    s.verts.clear();
    s.tris.clear();
    for (const auto& t : tris) {
        std::array<std::uint32_t, 3> nt{};
        for (int k = 0; k < 3; ++k) {
            nt[static_cast<std::size_t>(k)] = static_cast<std::uint32_t>(s.verts.size());
            s.verts.push_back(weldedVerts[t[static_cast<std::size_t>(k)]]);
        }
        s.tris.push_back(nt);
    }
    return s;
}

// One horizontal triangle and one vertical triangle that pierce each other.
SurfaceMesh crossedTriangles() {
    SurfaceMesh s;
    s.verts = {
        {-1, 0, 0}, {2, 1, 0}, {2, -1, 0},       // T0 in the z=0 plane
        {1, -2, -2}, {1, 2, -2}, {1, 0, 2},      // T1 crossing z=0 at x=1
    };
    s.tris = {{0, 1, 2}, {3, 4, 5}};
    return s;
}

std::uint32_t addVertex(SurfaceMesh& s, double x, double y, double z) {
    s.verts.push_back({x, y, z});
    return static_cast<std::uint32_t>(s.verts.size() - 1);
}

// Append a tetrahedron with outward winding, then omit one face (the hole).
// Face f is the one opposite vertex f, so removeFace == 3 drops (0,1,2).
void addOutwardTet(SurfaceMesh& s, const std::array<std::uint32_t, 4>& v, int removeFace) {
    const std::array<std::array<double, 3>, 4> p = {s.verts[v[0]], s.verts[v[1]], s.verts[v[2]], s.verts[v[3]]};
    std::array<double, 3> cent{0.0, 0.0, 0.0};
    for (const auto& p0 : p)
        for (int d = 0; d < 3; ++d) cent[static_cast<std::size_t>(d)] += p0[d];
    for (double& x : cent) x /= 4.0;
    for (int f = 0; f < 4; ++f) {
        if (f == removeFace) continue;
        int a = (f + 1) % 4, b = (f + 2) % 4, c = (f + 3) % 4;
        const auto& n0 = p[static_cast<std::size_t>(a)];
        const auto& n1 = p[static_cast<std::size_t>(b)];
        const auto& n2 = p[static_cast<std::size_t>(c)];
        const double ux = n1[0] - n0[0], uy = n1[1] - n0[1], uz = n1[2] - n0[2];
        const double vx = n2[0] - n0[0], vy = n2[1] - n0[1], vz = n2[2] - n0[2];
        double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const double toward = (cent[0] - n0[0]) * nx + (cent[1] - n0[1]) * ny + (cent[2] - n0[2]) * nz;
        if (toward < 0.0) std::swap(b, c); // face points inward; flip
        s.tris.push_back({v[static_cast<std::size_t>(a)], v[static_cast<std::size_t>(b)],
                          v[static_cast<std::size_t>(c)]});
    }
}

// Three tetrahedra in a chain: holes A-E-F, A-B-C, B-H-I. The middle hole
// bridges the pinch vertices A and B, so the boundary graph is a chain of
// three loops touching at two vertices.
SurfaceMesh threeHoleChain() {
    SurfaceMesh s;
    const auto A = addVertex(s, 0, 0, 0);
    const auto E = addVertex(s, 2, 0, 0);
    const auto F = addVertex(s, 0, 2, 0);
    const auto G = addVertex(s, 0, 0, 2);
    addOutwardTet(s, {A, E, F, G}, 3); // hole A-E-F
    const auto B = addVertex(s, 3, 0, 0);
    const auto C = addVertex(s, 3, 3, 0);
    const auto D = addVertex(s, 3, 0, 3);
    addOutwardTet(s, {A, B, C, D}, 3); // hole A-B-C (bridges A and B)
    const auto H = addVertex(s, 6, 0, 0);
    const auto I = addVertex(s, 6, 3, 0);
    const auto J = addVertex(s, 6, 0, 3);
    addOutwardTet(s, {B, H, I, J}, 3); // hole B-H-I
    return s;
}

// Three tetrahedra sharing a single vertex A, each missing the face that
// contains A: three loops fan out from one pinched vertex.
SurfaceMesh threeHolesAtOnePinch() {
    SurfaceMesh s;
    const auto A = addVertex(s, 0, 0, 0);
    const auto E = addVertex(s, 2, 0, 0);
    const auto F = addVertex(s, 0, 2, 0);
    const auto G = addVertex(s, 0, 0, 2);
    addOutwardTet(s, {A, E, F, G}, 3);
    const auto H = addVertex(s, -2, 0, 0);
    const auto I = addVertex(s, 0, -2, 0);
    const auto J = addVertex(s, 0, 0, -2);
    addOutwardTet(s, {A, H, I, J}, 3);
    const auto K = addVertex(s, 0, 2, 2);
    const auto L = addVertex(s, 2, 2, 0);
    const auto M = addVertex(s, 2, 0, 2);
    addOutwardTet(s, {A, K, L, M}, 3);
    return s;
}

} // namespace

TEST_SUITE("meshgen") {
TEST_CASE("meshgen.surface_repair.welds_duplicate_vertices") {
    auto s = cubeSurface(/*splitEveryVertex=*/true);
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.weldedVertices > 0);
    CHECK(rep.watertight);
    CHECK(meshgen::watertightReport(s).watertight);
}

TEST_CASE("meshgen.surface_repair.removes_degenerate_triangles") {
    auto s = cubeSurface(false);
    s.tris.push_back(s.tris[0]);                                   // duplicate face
    s.tris.push_back({s.tris[0][0], s.tris[0][0], s.tris[0][1]});   // zero area
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.removedDegenerate >= 1);
    CHECK(meshgen::watertightReport(s).watertight);
}

TEST_CASE("meshgen.surface_repair.orients_inward_component") {
    auto s = meshgen::fixtures::icosphere(1.0, 1);
    for (auto& t : s.tris) std::swap(t[1], t[2]); // all inward
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.flippedComponents == 1);
    CHECK(meshgen::watertightReport(s).watertight);
    CHECK(meshgen::signedVolume(s) > 0.0);
}

TEST_CASE("meshgen.surface_repair.open_component_far_from_origin_keeps_winding") {
    // The signed volume of an OPEN surface depends on where the origin is,
    // so it must not decide the winding of a component that still has a
    // hole. A correctly wound open box far from the origin used to be
    // flipped (and its hole then patched inside-out).
    auto s = cubeSurface(false);
    s.tris.erase(s.tris.begin(), s.tris.begin() + 2); // remove the -Z face -> one open loop
    for (auto& v : s.verts) v[2] -= 1.0e6;
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.flippedComponents == 0);
    const std::array<double, 3> centre{0.5, 0.5, 0.5 - 1.0e6};
    for (const auto& t : s.tris) {
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const std::array<double, 3> n{
            (b[1] - a[1]) * (c[2] - a[2]) - (b[2] - a[2]) * (c[1] - a[1]),
            (b[2] - a[2]) * (c[0] - a[0]) - (b[0] - a[0]) * (c[2] - a[2]),
            (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0])};
        const std::array<double, 3> cen{
            (a[0] + b[0] + c[0]) / 3.0 - centre[0],
            (a[1] + b[1] + c[1]) / 3.0 - centre[1],
            (a[2] + b[2] + c[2]) / 3.0 - centre[2]};
        CHECK(n[0] * cen[0] + n[1] * cen[1] + n[2] * cen[2] > 0.0);
    }
}

TEST_CASE("meshgen.surface_repair.fills_small_hole") {
    // Subdivision 5 keeps the removed triangle's bbox diagonal (~0.033) under
    // the 2%-of-model-diagonal hole limit (0.04); coarser spheres are refused.
    auto s = meshgen::fixtures::icosphere(1.0, 5);
    s.tris.pop_back(); // 3-edge hole
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.holesFilled == 1);
    CHECK(rep.watertight);
    CHECK(rep.summary.find("hole") != std::string::npos);
}

TEST_CASE("meshgen.surface_repair.refuses_large_hole") {
    // Cube missing one box face: the loop is far larger than 2% of the diagonal.
    auto s = cubeSurface(false);
    s.tris.resize(s.tris.size() - 2); // one quad face = 2 triangles
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.holesFilled == 0);
    CHECK(rep.holesRefused == 1);
    CHECK_FALSE(rep.watertight);
}

TEST_CASE("meshgen.surface_repair.detects_self_intersection") {
    auto s = crossedTriangles();
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.selfIntersectingPairs > 0);
    CHECK(rep.summary.find("self-intersection") != std::string::npos);
}

TEST_CASE("meshgen.surface_repair.empties_to_error") {
    meshgen::SurfaceMesh s;
    s.verts = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}};
    s.tris = {{0, 1, 2}}; // one collinear triangle
    const auto rep = meshgen::repairSurface(s);
    CHECK(rep.removedDegenerate == 1);
    CHECK(s.tris.empty());
    CHECK_FALSE(rep.watertight);
    CHECK_FALSE(rep.summary.empty());
}



TEST_CASE("meshgen.surface_repair.fills_three_holes_at_one_pinch") {
    auto s = threeHolesAtOnePinch();
    meshgen::RepairLimits lim;
    lim.maxHoleDiagFactor = 1.0;
    const auto rep = meshgen::repairSurface(s, lim);
    CHECK(rep.holesFilled == 3);
    CHECK(rep.holesRefused == 0);
    CHECK(s.tris.size() == 12);
    CHECK(meshgen::watertightReport(s).openEdges == 0);
    CHECK(meshgen::watertightReport(s).nonManifoldEdges == 0);
}

} // TEST_SUITE("meshgen")
