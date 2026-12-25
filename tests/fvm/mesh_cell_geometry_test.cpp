// Cell/face geometry for general polyhedra.
//
// A cut-cell mesher emits non-convex cells (box minus a sphere cap) and
// face loops whose winding is inherited from different producers (octree
// caps, clipped STL facets). Two invariants must hold regardless of the
// input winding:
//   - the cell volume is the true polyhedron volume and the cell centroid
//     lies inside the cell,
//   - a non-convex planar face has its true area centroid.
// Before this test the U-prism below got a volume 2x off and a centroid in
// the notch (outside the cell), because per-face orientation was guessed
// from the vertex average, which sits outside a non-convex cell.
#include "doctest/doctest.h"

#include "mesh/Mesh.h"

#include <algorithm>
#include <array>
#include <vector>

namespace {

// U-shaped prism: unit-thick extrusion of
//   (0,0) (3,0) (3,2) (2,2) (2,1) (1,1) (1,2) (0,2)
// Area 5, centroid (1.5, 0.9), so volume 5 and centroid (1.5, 0.9, 0.5).
// The vertex average is (1.5, 1.25, 0.5), which lies in the notch: it is
// outside the cell and makes a "flip away from the average" heuristic
// reverse the slot-bottom face.
fvm::Mesh<3> uPrism() {
    const std::array<std::array<double, 2>, 8> base{{
        {0.0, 0.0}, {3.0, 0.0}, {3.0, 2.0}, {2.0, 2.0},
        {2.0, 1.0}, {1.0, 1.0}, {1.0, 2.0}, {0.0, 2.0},
    }};
    std::vector<std::array<double, 3>> verts;
    for (double z : {0.0, 1.0})
        for (const auto& p : base) verts.push_back({p[0], p[1], z});

    auto b = [](int i) { return static_cast<std::size_t>(i); };
    auto t = [](int i) { return static_cast<std::size_t>(8 + i); };

    std::vector<std::vector<std::size_t>> faces;
    // Bottom (normal -z) and top (normal +z). Deliberately wind the top
    // face "wrong" so the cell mixes winding conventions.
    std::vector<std::size_t> bottom;
    for (int i = 7; i >= 0; --i) bottom.push_back(b(i));
    faces.push_back(bottom);
    std::vector<std::size_t> top;
    for (int i = 0; i < 8; ++i) top.push_back(t(i));
    std::reverse(top.begin(), top.end());
    faces.push_back(top);
    // One side quad per base edge, outward.
    for (int i = 0; i < 8; ++i) {
        const int j = (i + 1) % 8;
        faces.push_back({b(i), b(j), t(j), t(i)});
    }
    // Reverse one more side to mix conventions thoroughly.
    std::reverse(faces[4].begin(), faces[4].end());

    std::vector<std::size_t> cell(16);
    for (int i = 0; i < 16; ++i) cell[static_cast<std::size_t>(i)] = static_cast<std::size_t>(i);
    std::vector<std::vector<std::size_t>> cells{cell};
    return fvm::Mesh<3>(verts, cells, {faces});
}

std::array<double, 3> cellBBoxOutside(const fvm::Mesh<3>& mesh, std::size_t ci) {
    std::array<double, 3> mn{1e300, 1e300, 1e300}, mx{-1e300, -1e300, -1e300};
    for (std::size_t v : mesh.cellVertices(ci))
        for (int d = 0; d < 3; ++d) {
            mn[static_cast<std::size_t>(d)] =
                std::min(mn[static_cast<std::size_t>(d)], mesh.vertices()[v][static_cast<std::size_t>(d)]);
            mx[static_cast<std::size_t>(d)] =
                std::max(mx[static_cast<std::size_t>(d)], mesh.vertices()[v][static_cast<std::size_t>(d)]);
        }
    const auto c = mesh.cellCenter(ci);
    std::array<double, 3> out{};
    for (int d = 0; d < 3; ++d)
        out[static_cast<std::size_t>(d)] = std::max(
            {mn[static_cast<std::size_t>(d)] - c[static_cast<std::size_t>(d)],
             c[static_cast<std::size_t>(d)] - mx[static_cast<std::size_t>(d)], 0.0});
    return out;
}

} // namespace

TEST_SUITE("fvm") {

TEST_CASE("fvm.mesh.uprism_volume_and_centroid") {
    const auto mesh = uPrism();
    REQUIRE(mesh.nCells() == 1);
    CHECK(mesh.cellVolume(0) == doctest::Approx(5.0).epsilon(1e-12));
    const auto c = mesh.cellCenter(0);
    CHECK(c[0] == doctest::Approx(1.5).epsilon(1e-12));
    CHECK(c[1] == doctest::Approx(0.9).epsilon(1e-12));
    CHECK(c[2] == doctest::Approx(0.5).epsilon(1e-12));
    const auto outside = cellBBoxOutside(mesh, 0);
    CHECK(outside[0] < 1e-12);
    CHECK(outside[1] < 1e-12);
    CHECK(outside[2] < 1e-12);
}

TEST_CASE("fvm.mesh.nonconvex_face_centroid") {
    const auto mesh = uPrism();
    // The U caps are non-convex: area 5, centroid (1.5, 0.9, 0/1).
    bool sawBottom = false, sawTop = false;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.faceVertices(f).size() != 8) continue;
        const double area = mesh.faceArea(f);
        const auto fc = mesh.faceCenter(f);
        CHECK(area == doctest::Approx(5.0).epsilon(1e-12));
        CHECK(std::abs(fc[0] - 1.5) < 1e-12);
        CHECK(std::abs(fc[1] - 0.9) < 1e-12);
        if (std::abs(fc[2]) < 1e-12) sawBottom = true;
        if (std::abs(fc[2] - 1.0) < 1e-12) sawTop = true;
    }
    CHECK(sawBottom);
    CHECK(sawTop);
}

} // TEST_SUITE("fvm")
