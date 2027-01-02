// Flat occurrence-CSR Mesh construction (load-path item #3-direct).
//
// Readers that walk polyhedral sections (CGNS NFACE/NGON, ANSYS, Gmsh) append
// per-cell oriented face loops directly into FlatCellFaces instead of building
// a triple-nested vector and having the Mesh constructor flatten it. These
// tests pin:
//   - the incremental CSR builder layout (cellOcc/loopOff/verts),
//   - Mesh::fromFlat producing the exact same topology and geometry as the
//     nested constructor for 3D tets/polyhedra and 2D quads,
//   - releaseFaceLoopStorage() keeping the reader lifecycle.
//
// The occurrence loops are ORIENTED (per-occurrence winding); the flat store
// must preserve vertex order and loop lengths exactly.
#include "doctest/doctest.h"

#include "io/GmshReader.h"
#include "mesh/Mesh.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <type_traits>
#include <utility>
#include <vector>

// The shared topology block is published read-only: consumers (including
// RenderMesh co-owners and the derived-volume signature cache) rely on it
// never changing after publication. Only Mesh construction and the load-time
// MeshBuildPolicy enrichment (friend, pre-publication) may mutate it.
static_assert(
    std::is_const_v<std::decay_t<decltype(
        std::declval<const fvm::Mesh<3>&>().topology())>::element_type>,
    "Mesh::topology() must expose the shared block as const");

namespace {

using fvm::FlatCellFaces;

// Build the same flat buffers a direct reader would: cell-node CSR plus the
// occurrence loop CSR filled incrementally.
template <std::size_t Dim>
fvm::Mesh<Dim> buildFlatMesh(
    const std::vector<std::array<double, Dim>>& vertices,
    const std::vector<std::vector<std::size_t>>& cells,
    const std::vector<std::vector<std::vector<std::size_t>>>& cellFaces) {
    std::vector<std::uint32_t> cellOff(cells.size() + 1, 0);
    std::vector<std::uint32_t> cellVerts;
    for (std::size_t c = 0; c < cells.size(); ++c) {
        cellOff[c] = static_cast<std::uint32_t>(cellVerts.size());
        for (std::size_t v : cells[c])
            cellVerts.push_back(static_cast<std::uint32_t>(v));
    }
    cellOff[cells.size()] = static_cast<std::uint32_t>(cellVerts.size());

    FlatCellFaces faces;
    faces.start(cellFaces.size());
    for (const auto& loops : cellFaces) {
        for (const auto& loop : loops)
            faces.appendLoop(loop);
        faces.finishCell();
    }
    return fvm::Mesh<Dim>::fromFlat(vertices, std::move(cellOff),
                                   std::move(cellVerts), std::move(faces));
}

template <std::size_t Dim>
void checkEquivalent(const fvm::Mesh<Dim>& nested,
                     const fvm::Mesh<Dim>& flat) {
    REQUIRE(flat.nCells() == nested.nCells());
    REQUIRE(flat.nFaces() == nested.nFaces());

    const auto* tn = nested.topology().get();
    const auto* tf = flat.topology().get();
    REQUIRE(tf->cellOffsets.size() == tn->cellOffsets.size());
    for (std::size_t i = 0; i < tn->cellOffsets.size(); ++i)
        CHECK(tf->cellOffsets[i] == tn->cellOffsets[i]);
    REQUIRE(tf->cellConnectivity.size() == tn->cellConnectivity.size());
    for (std::size_t i = 0; i < tn->cellConnectivity.size(); ++i)
        CHECK(tf->cellConnectivity[i] == tn->cellConnectivity[i]);

    for (std::size_t c = 0; c < nested.nCells(); ++c) {
        const auto ln = nested.cellFaceLoops(c);
        const auto lf = flat.cellFaceLoops(c);
        REQUIRE(lf.size() == ln.size());
        for (std::size_t fi = 0; fi < ln.size(); ++fi)
            CHECK(lf[fi] == ln[fi]);

        CHECK(flat.cellVolume(c) ==
              doctest::Approx(nested.cellVolume(c)).epsilon(1e-12));
        for (std::size_t d = 0; d < Dim; ++d)
            CHECK(flat.cellCenter(c)[d] ==
                  doctest::Approx(nested.cellCenter(c)[d]).epsilon(1e-12));
    }

    for (std::size_t f = 0; f < nested.nFaces(); ++f) {
        CHECK(flat.owner(f) == nested.owner(f));
        CHECK(flat.neighbor(f) == nested.neighbor(f));
        CHECK(flat.faceArea(f) ==
              doctest::Approx(nested.faceArea(f)).epsilon(1e-12));
        const auto vn = nested.faceVertices(f);
        const auto vf = flat.faceVertices(f);
        REQUIRE(vf.size() == vn.size());
        for (std::size_t k = 0; k < vn.size(); ++k)
            CHECK(vf[k] == vn[k]);
    }
}

// U-shaped prism (16 vertices, one 16-node cell with an 8-vertex concave base);
// mixes loop lengths 8 and 4 and deliberately mixed winding.
fvm::Mesh<3> buildUPrism(bool flat) {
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
    std::vector<std::size_t> bottom;
    for (int i = 7; i >= 0; --i) bottom.push_back(b(i));
    faces.push_back(bottom);
    std::vector<std::size_t> top;
    for (int i = 0; i < 8; ++i) top.push_back(t(i));
    std::reverse(top.begin(), top.end());
    faces.push_back(top);
    for (int i = 0; i < 8; ++i) {
        const int j = (i + 1) % 8;
        faces.push_back({b(i), b(j), t(j), t(i)});
    }
    std::reverse(faces[4].begin(), faces[4].end());

    std::vector<std::size_t> cell(16);
    for (int i = 0; i < 16; ++i)
        cell[static_cast<std::size_t>(i)] = static_cast<std::size_t>(i);
    std::vector<std::vector<std::size_t>> cells{cell};
    std::vector<std::vector<std::vector<std::size_t>>> allFaces{faces};

    if (flat)
        return buildFlatMesh<3>(verts, cells, allFaces);
    return fvm::Mesh<3>(verts, cells, allFaces);
}

} // namespace

TEST_CASE("fvm.mesh.flat_occurrence_csr_layout") {
    FlatCellFaces f;
    f.start(2);
    f.appendLoop(std::vector<std::size_t>{0, 1, 2});
    f.appendLoop(std::vector<std::size_t>{2, 3, 4, 5});
    f.finishCell();
    f.appendLoop(std::vector<std::size_t>{5, 4, 3});
    f.finishCell();

    CHECK(f.cellCount() == 2);
    CHECK(f.occurrenceCount() == 3);
    const std::vector<std::uint32_t> expectedCellOcc{0, 2, 3};
    const std::vector<std::uint32_t> expectedLoopOff{0, 3, 7, 10};
    CHECK(f.cellOcc == expectedCellOcc);
    CHECK(f.loopOff == expectedLoopOff);
    CHECK(f.loop(1) == std::vector<std::size_t>{2, 3, 4, 5});
    REQUIRE(f.cellLoops(0).size() == 2);
    CHECK(f.cellLoops(0)[1] == std::vector<std::size_t>{2, 3, 4, 5});
    CHECK(f.cellLoops(1)[0] == std::vector<std::size_t>{5, 4, 3});
}

TEST_CASE("fvm.mesh.from_flat_matches_nested_tet_pair") {
    // Two tets sharing the triangle (0,1,2), one apex above and one below.
    std::vector<std::array<double, 3>> verts{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0},
        {0.0, 0.0, 1.0}, {0.0, 0.0, -1.0}};
    std::vector<std::vector<std::size_t>> cells{
        {0, 1, 2, 3}, {0, 1, 2, 4}};
    std::vector<std::vector<std::vector<std::size_t>>> faces{
        {{0, 1, 2}, {0, 1, 3}, {0, 2, 3}, {1, 2, 3}},
        {{0, 1, 2}, {0, 1, 4}, {0, 2, 4}, {1, 2, 4}}};

    fvm::Mesh<3> nested(verts, cells, faces);
    fvm::Mesh<3> flat = buildFlatMesh<3>(verts, cells, faces);

    checkEquivalent(nested, flat);
    CHECK(nested.nFaces() == 7); // 4 + 4 - 1 shared
    std::size_t internal = 0;
    for (std::size_t f = 0; f < flat.nFaces(); ++f) {
        if (flat.neighbor(f) != std::size_t(-1)) {
            ++internal;
            CHECK(flat.owner(f) == 0);
            CHECK(flat.neighbor(f) == 1);
        }
    }
    CHECK(internal == 1);
}

TEST_CASE("fvm.mesh.from_flat_matches_nested_2d_quads") {
    // Two quads sharing the vertical edge (1,4): 7 edges total, 1 internal.
    std::vector<std::array<double, 2>> verts{
        {0.0, 0.0}, {1.0, 0.0}, {2.0, 0.0},
        {0.0, 1.0}, {1.0, 1.0}, {2.0, 1.0}};
    std::vector<std::vector<std::size_t>> cells{
        {0, 1, 4, 3}, {1, 2, 5, 4}};
    std::vector<std::vector<std::vector<std::size_t>>> faces{
        {{0, 1}, {1, 4}, {4, 3}, {3, 0}},
        {{1, 2}, {2, 5}, {5, 4}, {4, 1}}};

    fvm::Mesh<2> nested(verts, cells, faces);
    fvm::Mesh<2> flat = buildFlatMesh<2>(verts, cells, faces);

    checkEquivalent(nested, flat);
    CHECK(nested.nFaces() == 7);
    std::size_t internal = 0;
    for (std::size_t f = 0; f < flat.nFaces(); ++f)
        if (flat.neighbor(f) != std::size_t(-1)) ++internal;
    CHECK(internal == 1);
}

TEST_CASE("fvm.mesh.from_flat_preserves_polyhedral_loops_and_release") {
    fvm::Mesh<3> nested = buildUPrism(false);
    fvm::Mesh<3> flat = buildUPrism(true);

    checkEquivalent(nested, flat);
    // Concave base (8 vertices) survives as one occurrence loop.
    bool foundOctagon = false;
    for (const auto& loop : flat.cellFaceLoops(0))
        if (loop.size() == 8) foundOctagon = true;
    CHECK(foundOctagon);

    // Reader lifecycle: after release the occurrence store is gone while the
    // canonical face table remains usable.
    flat.releaseFaceLoopStorage();
    CHECK(flat.cellFaceLoops(0).empty());
    CHECK(flat.nFaces() == nested.nFaces());
    CHECK(flat.faceVertices(0).size() >= 3);
}

// GmshReader ingestion: no Gmsh-format fixture exists in samples/ (every .msh
// of the MSH format, so this writes a minimal MSH 2.2 tet pair and pins
// the topology the flat-CSR producer must reproduce (same assertions pass on
// the pre-CSR nested producer).
TEST_CASE("fvm.mesh.gmsh_reader_builds_tet_pair") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/gmsh_tet_pair.msh";
    {
        std::ofstream out(path);
        REQUIRE(out.good());
        out << "$MeshFormat\n2.2 0 8\n$EndMeshFormat\n"
               "$PhysicalNames\n1\n3 1 \"wall\"\n$EndPhysicalNames\n"
               "$Nodes\n5\n"
               "1 0.0 0.0 0.0\n"
               "2 1.0 0.0 0.0\n"
               "3 0.0 1.0 0.0\n"
               "4 0.0 0.0 1.0\n"
               "5 0.0 0.0 -1.0\n"
               "$EndNodes\n"
               "$Elements\n8\n"
               "1 4 2 1 1 1 2 3 4\n"
               "2 4 2 1 1 1 2 3 5\n"
               "3 2 2 1 1 1 2 4\n"
               "4 2 2 1 1 1 3 4\n"
               "5 2 2 1 1 2 3 4\n"
               "6 2 2 1 1 1 2 5\n"
               "7 2 2 1 1 1 3 5\n"
               "8 2 2 1 1 2 3 5\n"
               "$EndElements\n";
    }

    auto result = fvm::GmshReader<3>::read(path);
    const auto& mesh = result.mesh;
    CHECK(mesh.vertices().size() == 5);
    REQUIRE(mesh.nCells() == 2);
    CHECK(mesh.nFaces() == 7); // 4 + 4 - 1 shared
    CHECK(mesh.cellVolume(0) == doctest::Approx(1.0 / 6.0).epsilon(1e-12));
    CHECK(mesh.cellVolume(1) == doctest::Approx(1.0 / 6.0).epsilon(1e-12));

    std::size_t internal = 0;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) == std::size_t(-1)) continue;
        ++internal;
        CHECK(mesh.owner(f) == 0);
        CHECK(mesh.neighbor(f) == 1);
    }
    CHECK(internal == 1);

    const auto it = result.boundaryGroups.find("wall");
    REQUIRE(it != result.boundaryGroups.end());
    CHECK(it->second.size() == 6);
}

// Mesh::fromFlat must reject an internally inconsistent FlatCellFaces CSR
// instead of silently building wrong topology. Internal consistency only:
// fronts are 0, cellOcc.back() == occurrence count, loopOff.back() ==
// verts.size(), both offset tables monotonic. An EMPTY FlatCellFaces stays
// legal (tet/hex inference), and cellOcc may cover FEWER cells than nCells
// (partial explicit lists fall back to inference for trailing cells).
TEST_CASE("fvm.mesh.from_flat_rejects_inconsistent_face_csr") {
    const std::vector<std::array<double, 3>> verts{
        {0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    const std::vector<std::uint32_t> cellOff{0, 4};
    const std::vector<std::uint32_t> cellVerts{0, 1, 2, 3};

    auto validFaces = [] {
        FlatCellFaces f;
        f.cellOcc = {0, 4};
        f.loopOff = {0, 3, 6, 9, 12};
        f.verts = {0, 1, 2, 0, 1, 3, 0, 2, 3, 1, 2, 3};
        return f;
    };
    auto build = [&](FlatCellFaces f) {
        return fvm::Mesh<3>::fromFlat(
            verts, cellOff, cellVerts, std::move(f));
    };

    // Positive controls: consistent CSR, and empty (inference-selected) CSR.
    CHECK_NOTHROW(build(validFaces()));
    {
        auto m = build(FlatCellFaces{});
        CHECK(m.nFaces() == 4); // single tet, inferred faces
    }

    // loopOff.back() != verts.size() (trailing unreferenced vertex).
    {
        auto f = validFaces();
        f.verts.push_back(0);
        CHECK_THROWS_AS(build(std::move(f)), std::runtime_error);
    }
    // cellOcc.back() != occurrence count (orphaned occurrence).
    {
        auto f = validFaces();
        f.cellOcc = {0, 3};
        CHECK_THROWS_AS(build(std::move(f)), std::runtime_error);
    }
    // loopOff.front() != 0.
    {
        auto f = validFaces();
        f.verts.insert(f.verts.begin(), 0u);
        for (auto& o : f.loopOff) ++o;
        CHECK_THROWS_AS(build(std::move(f)), std::runtime_error);
    }
    // Non-monotonic cellOcc.
    {
        auto f = validFaces();
        f.cellOcc = {0, 4, 2};
        CHECK_THROWS_AS(build(std::move(f)), std::runtime_error);
    }
}
