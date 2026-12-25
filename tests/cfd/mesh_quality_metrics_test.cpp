// checkMesh-grade quality metrics: skewness, neighbour volume ratio, aspect
// ratio (task 1); concavity and cell determinant quality (task 2); the
// PASS/WARN/FAIL verdict (task 3). Fixtures are hand-built polyhedra with a
// closed-form answer, so each metric is pinned rather than approximated.
#include "doctest/doctest.h"

#include "cfd/mesh_quality.h"
#include "support/fvm_fixtures.h"

#include <array>
#include <cmath>
#include <utility>
#include <vector>

namespace {

using Pt3 = std::array<double, 3>;
using Faces = std::vector<std::vector<std::size_t>>;

// Two hexahedra sharing one quad. `shear` moves the far (x=2) face in y, so
// the right cell's centroid leaves the line through the shared face centre:
// shear 0 is perfectly orthogonal, shear 0.3 gives a skewness of about 0.07.
fvm::Mesh<3> twoCellCube(double shear) {
    std::vector<Pt3> verts = {
        {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1},   // 0-3 shared face x=1
        {0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1},   // 4-7 left x=0
        {2, shear, 0}, {2, 1 + shear, 0}, {2, 1 + shear, 1}, {2, shear, 1},  // 8-11
    };
    std::vector<std::vector<std::size_t>> cells = {
        {0, 1, 2, 3, 4, 5, 6, 7},
        {0, 1, 2, 3, 8, 9, 10, 11},
    };
    std::vector<Faces> cellFaces = {
        {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 2, 6, 7}, {0, 3, 7, 4}, {1, 2, 6, 5}},
        {{0, 1, 2, 3}, {8, 9, 10, 11}, {0, 1, 9, 8}, {3, 2, 10, 11}, {0, 3, 11, 8}, {1, 2, 10, 9}},
    };
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// Two hexes sharing one quad, volumes 1 : `ratio`.
fvm::Mesh<3> cubeWithVolumeJump(double ratio) {
    std::vector<Pt3> verts = {
        {1, 0, 0}, {1, 1, 0}, {1, 1, 1}, {1, 0, 1},          // 0-3 shared face x=1
        {0, 0, 0}, {0, 1, 0}, {0, 1, 1}, {0, 0, 1},          // 4-7 left x=0
        {1 + ratio, 0, 0}, {1 + ratio, 1, 0}, {1 + ratio, 1, 1}, {1 + ratio, 0, 1},
    };
    std::vector<std::vector<std::size_t>> cells = {
        {0, 1, 2, 3, 4, 5, 6, 7},
        {0, 1, 2, 3, 8, 9, 10, 11},
    };
    std::vector<Faces> cellFaces = {
        {{0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 2, 6, 7}, {0, 3, 7, 4}, {1, 2, 6, 5}},
        {{0, 1, 2, 3}, {8, 9, 10, 11}, {0, 1, 9, 8}, {3, 2, 10, 11}, {0, 3, 11, 8}, {1, 2, 10, 9}},
    };
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// One box, side lengths sx, sy, sz.
fvm::Mesh<3> singleBox(double sx, double sy, double sz) {
    std::vector<Pt3> verts = {
        {0, 0, 0}, {sx, 0, 0}, {sx, sy, 0}, {0, sy, 0},
        {0, 0, sz}, {sx, 0, sz}, {sx, sy, sz}, {0, sy, sz},
    };
    std::vector<std::vector<std::size_t>> cells = {{0, 1, 2, 3, 4, 5, 6, 7}};
    std::vector<Faces> cellFaces = {{
        {0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {1, 2, 6, 5},
        {2, 3, 7, 6}, {3, 0, 4, 7},
    }};
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// Two isolated cells: every face is unpaired. This is the shape a mesh loaded
// from a file can have, and the analyser must report it, not trip over it.
fvm::Mesh<3> disconnectedCells() {
    std::vector<Pt3> verts;
    std::vector<std::vector<std::size_t>> cells;
    std::vector<Faces> cellFaces;
    for (int k = 0; k < 2; ++k) {
        const double o = 3.0 * k;
        const auto base = verts.size();
        verts.push_back({o, 0, 0});
        verts.push_back({o + 1, 0, 0});
        verts.push_back({o + 1, 1, 0});
        verts.push_back({o, 1, 0});
        verts.push_back({o, 0, 1});
        verts.push_back({o + 1, 0, 1});
        verts.push_back({o + 1, 1, 1});
        verts.push_back({o, 1, 1});
        cells.push_back({base, base + 1, base + 2, base + 3,
                         base + 4, base + 5, base + 6, base + 7});
        cellFaces.push_back({{base, base + 1, base + 2, base + 3},
                             {base + 4, base + 5, base + 6, base + 7},
                             {base, base + 1, base + 5, base + 4},
                             {base + 1, base + 2, base + 6, base + 5},
                             {base + 2, base + 3, base + 7, base + 6},
                             {base + 3, base, base + 4, base + 7}});
    }
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// One prismatic cell whose x=0 face is the L polygon (2x2 square with a 1x1
// corner removed). The notch at (y,z)=(1,1) turns the loop by -90 degrees,
// which is exactly one concave corner.
fvm::Mesh<3> lShapedCell() {
    std::vector<Pt3> verts = {
        {0, 0, 0}, {0, 2, 0}, {0, 2, 1}, {0, 1, 1}, {0, 1, 2}, {0, 0, 2},
        {1, 0, 0}, {1, 2, 0}, {1, 2, 1}, {1, 1, 1}, {1, 1, 2}, {1, 0, 2},
    };
    std::vector<std::vector<std::size_t>> cells = {{0, 1, 2, 3, 4, 5,  6, 7, 8, 9, 10, 11}};
    std::vector<Faces> cellFaces = {{
        {0, 1, 2, 3, 4, 5},
        {6, 7, 8, 9, 10, 11},
        {0, 1, 7, 6}, {1, 2, 8, 7}, {2, 3, 9, 8},
        {3, 4, 10, 9}, {4, 5, 11, 10}, {5, 0, 6, 11},
    }};
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// Right triangular prism, 1 x 1 in section and 1e-4 thick. Every centre-fan
// tetrahedron is thin in z, so the normalised determinant is ~1e-4
// everywhere.
fvm::Mesh<3> sliverPrism() {
    std::vector<Pt3> verts = {
        {0, 0, 0}, {1, 0, 0}, {0, 1, 0},
        {0, 0, 1e-4}, {1, 0, 1e-4}, {0, 1, 1e-4},
    };
    std::vector<std::vector<std::size_t>> cells = {{0, 1, 2, 3, 4, 5}};
    std::vector<Faces> cellFaces = {{
        {0, 1, 2}, {3, 4, 5},
        {0, 1, 4, 3}, {1, 2, 5, 4}, {2, 0, 3, 5},
    }};
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// A zero-thickness slab: the upper four vertices sit exactly on the lower
// four, so the cell has zero volume and several zero-length edges.
fvm::Mesh<3> degenerateSlab() {
    std::vector<Pt3> verts = {
        {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
        {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
    };
    std::vector<std::vector<std::size_t>> cells = {{0, 1, 2, 3, 4, 5, 6, 7}};
    std::vector<Faces> cellFaces = {{
        {0, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4},
        {1, 2, 6, 5}, {2, 3, 7, 6}, {3, 0, 4, 7},
    }};
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

// A unit cube whose z=0 face carries the midpoint of one edge, exactly what
// an octree 2:1 transition inserts. Fanning the determinant from loop[0]
// makes the collinear triangle (0, midpoint, 1) degenerate and reports 0.
fvm::Mesh<3> cubeWithCollinearFaceVertex() {
    std::vector<Pt3> verts = {
        {0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0},
        {0, 0, 1}, {1, 0, 1}, {1, 1, 1}, {0, 1, 1},
        {0.5, 0, 0}, // collinear midpoint of edge 0-1 on the z=0 face
    };
    std::vector<std::vector<std::size_t>> cells = {{0, 1, 2, 3, 4, 5, 6, 7, 8}};
    std::vector<Faces> cellFaces = {{
        {0, 8, 1, 2, 3}, {4, 5, 6, 7}, {0, 1, 5, 4}, {3, 2, 6, 7},
        {0, 3, 7, 4}, {1, 2, 6, 5},
    }};
    return fvm::Mesh<3>(verts, cells, cellFaces);
}

} // namespace

TEST_SUITE("cfd") {

TEST_CASE("cfd.mesh_quality.skewness_on_uniform_cube_is_zero") {
    const auto r = cfd::analyzeMesh(twoCellCube(/*shear=*/0.0));
    CHECK(r.maxSkewness < 1e-12);
    CHECK(r.facesOverSkew1 == 0);
}

TEST_CASE("cfd.mesh_quality.skewness_on_offset_face_is_measured") {
    const auto r = cfd::analyzeMesh(twoCellCube(/*shear=*/0.3));
    CHECK(r.maxSkewness > 0.05);
    CHECK(r.facesOverSkew4 == 0);
}

TEST_CASE("cfd.mesh_quality.volume_ratio_on_jump") {
    const auto r = cfd::analyzeMesh(cubeWithVolumeJump(/*ratio=*/10.0));
    CHECK(r.maxVolumeRatio == doctest::Approx(10.0).epsilon(0.02));
    CHECK(r.facesOverVolumeRatio5 == 1);
}

TEST_CASE("cfd.mesh_quality.aspect_ratio_on_slab") {
    const auto r = cfd::analyzeMesh(singleBox(/*sx=*/10.0, /*sy=*/1.0, /*sz=*/1.0));
    CHECK(r.maxAspectRatio == doctest::Approx(10.0).epsilon(1e-6));
    CHECK(r.cellsOverAspect100 == 0);
}

TEST_CASE("cfd.mesh_quality.disconnected_cells_are_measured") {
    const auto r = cfd::analyzeMesh(disconnectedCells());
    CHECK(r.cells == 2);
    CHECK(r.faces > 0);
    CHECK(std::isfinite(r.maxSkewness));
    CHECK(std::isfinite(r.maxAspectRatio));
}

TEST_CASE("cfd.mesh_quality.concavity_on_l_face") {
    // Both prism caps are the same L polygon, so two faces carry the 90 deg
    // notch (the plan text said one; a closed prism cannot have only one).
    const auto r = cfd::analyzeMesh(lShapedCell());
    CHECK(r.has3dMetrics);
    CHECK(r.maxConcavity == doctest::Approx(90.0).epsilon(0.01));
    CHECK(r.facesOverConcave80 == 2);
}

TEST_CASE("cfd.mesh_quality.determinant_flags_sliver") {
    const auto r = cfd::analyzeMesh(sliverPrism());
    CHECK(r.minDeterminant < 0.001);
    CHECK(r.cellsUnderDeterminant001 >= 1);
}

TEST_CASE("cfd.mesh_quality.determinant_ignores_collinear_fan") {
    const auto r = cfd::analyzeMesh(cubeWithCollinearFaceVertex());
    // The cube's centre-fan tets are fat; only the degenerate corner fan is 0.
    CHECK(r.minDeterminant > 0.1);
    CHECK(r.cellsUnderDeterminant001 == 0);
}

TEST_CASE("cfd.mesh_quality.dim3_metrics_na_in_2d") {
    const auto r = cfd::analyzeMesh(test_support::uniform2D(4));
    CHECK_FALSE(r.has3dMetrics);
    CHECK(r.maxConcavity == 0.0);
    CHECK(r.minDeterminant == 1.0);
}

TEST_CASE("cfd.mesh_quality.degenerate_cell_no_division_by_zero") {
    const auto r = cfd::analyzeMesh(degenerateSlab());
    CHECK(r.nonPositiveVolumes >= 1);
    CHECK(std::isfinite(r.minDeterminant));
    CHECK(std::isfinite(r.maxAspectRatio));
}

TEST_CASE("cfd.mesh_quality.verdict_passes_a_uniform_mesh") {
    const auto v = cfd::evaluateQuality(cfd::analyzeMesh(test_support::uniform2D(4)));
    CHECK(v.overall == cfd::QualityLevel::Pass);
    CHECK(v.worst == nullptr);
    CHECK_FALSE(v.metrics.empty());
}

TEST_CASE("cfd.mesh_quality.verdict_fails_and_names_the_metric") {
    cfd::MeshQualityReport r;
    r.dim = 3;
    r.cells = 10;
    r.has3dMetrics = true;
    r.maxSkewness = 9.0;
    r.minDeterminant = 1.0;
    r.minFaceWeight = 0.5;
    const auto v = cfd::evaluateQuality(r);
    CHECK(v.overall == cfd::QualityLevel::Fail);
    REQUIRE(v.worst != nullptr);
    CHECK(std::string(v.worst->name) == "skewness");
    CHECK(v.worst->value == 9.0);
    CHECK(v.worst->limit == 4.0);
}

TEST_CASE("cfd.mesh_quality.verdict_warns_on_octree_grading") {
    cfd::MeshQualityReport r;
    r.dim = 3;
    r.cells = 10;
    r.has3dMetrics = true;
    r.maxVolumeRatio = 8.0;          // exactly the 2:1 grading
    r.minDeterminant = 1.0;
    r.minFaceWeight = 0.5;
    const auto v = cfd::evaluateQuality(r);
    CHECK(v.overall == cfd::QualityLevel::Warn);
}

TEST_CASE("cfd.mesh_quality.verdict_skips_3d_metrics_in_2d") {
    cfd::MeshQualityReport r;
    r.dim = 2;
    r.cells = 4;
    r.maxConcavity = 179.0;          // would FAIL if it were consulted
    r.minDeterminant = 0.0;
    r.minFaceWeight = 0.5;
    r.minVolume = 1.0;
    r.meanVolume = 1.0;
    const auto v = cfd::evaluateQuality(r);
    CHECK(v.overall == cfd::QualityLevel::Pass);
}

} // TEST_SUITE("cfd")
