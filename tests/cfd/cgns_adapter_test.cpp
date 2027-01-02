// cfd::loadMesh on a CGNS file: the full CFD ingestion contract — solver mesh,
// boundary patches, and the RenderMesh the volume/slice/isosurface paths use.
// No-op when CGNS is not built.

#include "doctest/doctest.h"

#ifdef SCIRENDER_HAVE_CGNS

#include "cfd/cfd_mesh_adapter.h"
#include "cfd/cfd_session.h"
#include "cfd/cgns_writer.h"
#include "core/isosurface.h"
#include "core/unstructured_volume.h"
#include "io/VTKXMLWriter.h"
#include "core/cell_topology.h"
#include "support/test_support.h"
#include "core/unstructured_volume.h"
#include "mesh/Mesh.h"
#include "support/cgns_fixtures.h"

#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>

TEST_CASE("cfd.cgns.writer_sections_use_the_global_element_numbering") {
    // CGNS SIDS: elements are numbered globally per zone, so the NFACE
    // (cell) section must continue after the NGON (face) section, not
    // restart at 1 - overlapping ranges make face and cell ids ambiguous
    // for external readers.
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_writer_sections.cgns";
    const fvm::Mesh<3> mesh({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                             {0.2, 0.2, -1.0}},
                            {{0, 2, 1, 3}, {0, 1, 2, 4}});
    std::string error;
    REQUIRE_MESSAGE(cfd::writeCgnsMeshFile(path, mesh, error), error);

    int fn = 0;
    REQUIRE(cg_open(path.c_str(), CG_MODE_READ, &fn) == CG_OK);
    int nsections = 0;
    REQUIRE(cg_nsections(fn, 1, 1, &nsections) == CG_OK);
    REQUIRE(nsections == 2);
    cgsize_t ngonStart = 0, ngonEnd = 0, nfaceStart = 0, nfaceEnd = 0;
    for (int s = 1; s <= nsections; ++s) {
        char name[33] = {0};
        ElementType_t type = CGNS_ENUMV(ElementTypeNull);
        cgsize_t start = 0, end = 0;
        int nbndry = 0, parentFlag = 0;
        REQUIRE(cg_section_read(fn, 1, 1, s, name, &type, &start, &end, &nbndry, &parentFlag) == CG_OK);
        if (type == CGNS_ENUMV(NGON_n)) { ngonStart = start; ngonEnd = end; }
        if (type == CGNS_ENUMV(NFACE_n)) { nfaceStart = start; nfaceEnd = end; }
    }
    cg_close(fn);
    CHECK(ngonStart == 1);
    CHECK(ngonEnd == static_cast<cgsize_t>(mesh.nFaces()));
    CHECK(nfaceStart == static_cast<cgsize_t>(mesh.nFaces()) + 1);
    CHECK(nfaceEnd == static_cast<cgsize_t>(mesh.nFaces() + mesh.nCells()));

    // And the file still loads back through the CFD adapter.
    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    REQUIRE(res.mesh3);
    CHECK(res.mesh3->nCells() == 2);
}

TEST_CASE("cfd.cgns.loadmesh_produces_solver_and_render_mesh") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_adapter_cube.cgns";
    cgns_fixtures::writeHexCube(path);

    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    CHECK(res.dim == 3);
    REQUIRE(res.mesh3);
    REQUIRE(res.renderMesh);
    CHECK(res.mesh3->nCells() == 8);
    // 8 hexes: 24 boundary faces + 12 internal shared faces.
    CHECK(res.mesh3->nFaces() == 36);

    REQUIRE(res.patches.size() == 6);
    for (const auto& p : res.patches) CHECK(p.faceCount == 4);

    const auto& rm = *res.renderMesh;
    CHECK(rm.fileFormat == "CGNS");
    CHECK(rm.hasUnstructuredVolumeCells());
    CHECK(rm.unstructuredVolumeCellCount == 8);
    REQUIRE(rm.topology);
    CHECK(rm.topology->cellConnectivity.size() == 8 * 8);
    for (std::uint8_t t : rm.topology->cellTypes)
        CHECK(t == cell_topology::kHexahedron);
    // The render mesh shares the solver mesh's topology block.
    CHECK(rm.topology.get() == res.mesh3->topology().get());
    CHECK(volume::eligible(rm));
}

TEST_CASE("cfd.cgns.polyhedral_3d_cube") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_poly_cube.cgns";
    cgns_fixtures::writePolyCube(path);

    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    CHECK(res.dim == 3);
    REQUIRE(res.mesh3);
    CHECK(res.mesh3->nCells() == 1);
    CHECK(res.mesh3->nFaces() == 6);
    CHECK(res.mesh3->cellVolume(0) == doctest::Approx(1.0));
    REQUIRE(res.patches.size() == 1);
    CHECK(res.patches[0].faceCount == 6);
    REQUIRE(res.renderMesh);
    CHECK_FALSE(res.renderMesh->cellCenters.empty());
}

// Real-world 2D polygonal mesh (NGON cells, count-prefixed
// connectivity without ElementStartOffset, BAR_2 boundary sections).
TEST_CASE("cfd.cgns.polyhedral_2d_loads") {
    test_support::requireSample("cfd/PolyCavity.cgns");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/PolyCavity.cgns").string());
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    CHECK(res.dim == 2);
    REQUIRE(res.mesh2);
    CHECK(res.mesh2->nCells() == 2917);
    double area = 0.0;
    int badVolumes = 0;
    for (std::size_t i = 0; i < res.mesh2->nCells(); ++i) {
        const double v = res.mesh2->cellVolume(i);
        if (!(v > 0.0) || !std::isfinite(v)) ++badVolumes;
        area += v;
    }
    CHECK(badVolumes == 0);
    CHECK(area > 0.0);

    bool sawWall = false, sawMoving = false;
    for (const auto& p : res.patches) {
        if (p.name == "Body 1.Wall") { sawWall = true; CHECK(p.faceCount == 252); }
        if (p.name == "Body 1.MovingWall") { sawMoving = true; CHECK(p.faceCount == 84); }
    }
    CHECK(sawWall);
    CHECK(sawMoving);
    REQUIRE(res.renderMesh);
    CHECK_FALSE(res.renderMesh->cellCenters.empty());
}

TEST_CASE("cfd.cgns.polyhedral_2d_solves") {
    test_support::requireSample("cfd/PolyCavity.cgns");
    auto res = cfd::loadMesh(test_support::samplePath("cfd/PolyCavity.cgns").string());
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    auto session = cfd::makeSession(res);
    REQUIRE(session != nullptr);

    std::vector<cfd::PatchBC> bcs;
    for (const auto& p : res.patches) {
        cfd::PatchBC bc;
        bc.patchName = p.name;
        if (p.name.find("MovingWall") != std::string::npos) {
            bc.type = cfd::BCType::MovingWall;
            bc.u = 1.0;
        }
        bcs.push_back(bc);
    }

    cfd::CaseSettings settings;
    settings.stopping.steady.fixedIterations = 3;
    const cfd::InitConditions ic;
    const auto init = session->initialize(ic, settings);
    REQUIRE(init.hasFields());

    std::vector<double> conts;
    cfd::RunHooks hooks;
    hooks.iteration = [&conts](int, double cont, double mom) {
        conts.push_back(cont);
        CHECK(std::isfinite(cont));
        CHECK(std::isfinite(mom));
    };
    std::string error;
    REQUIRE(session->startRun(settings, bcs, init, hooks, error));
    session->solve();
    CHECK(conts.size() == 3);
    CHECK(session->status() != cfd::SessionStatus::Aborted);
}

TEST_CASE("cfd.cgns.polyhedral_vtu_export") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_poly_prism.cgns";
    cgns_fixtures::writePolyPrism(path);
    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    REQUIRE(res.mesh3);
    CHECK(res.mesh3->nCells() == 1);
    CHECK(res.mesh3->nFaces() == 7);
    CHECK(res.mesh3->cellVolume(0) == doctest::Approx(2.3776419).epsilon(0.01));

    const std::string vtu = dir + "/poly_prism.vtu";
    const fvm::Field<3> field(*res.mesh3, 1.0);
    fvm::VTKXMLWriter<3>::write(vtu, *res.mesh3, field);
    std::ifstream in(vtu);
    REQUIRE(in.good());
    std::stringstream ss;
    ss << in.rdbuf();
    const std::string text = ss.str();
    CHECK(text.find("Name=\"faces\"") != std::string::npos);
    CHECK(text.find("Name=\"faceoffsets\"") != std::string::npos);
    const auto typesPos = text.find("Name=\"types\"");
    REQUIRE(typesPos != std::string::npos);
    CHECK(text.substr(typesPos, 200).find("42") != std::string::npos); // polyhedron type
}

TEST_CASE("cfd.cgns.polyhedral_3d_volume_and_iso") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_poly_prism.cgns";
    cgns_fixtures::writePolyPrism(path);
    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    REQUIRE(res.renderMesh);

    // Volume eligibility + rasterization over the polyhedron.
    CHECK(volume::eligible(*res.renderMesh));
    volume::DerivedGrid grid;
    REQUIRE(volume::build(*res.renderMesh, {}, grid));
    int occupied = 0;
    for (std::uint32_t id : grid.cellId)
        if (id != volume::DerivedGrid::kEmpty) ++occupied;
    CHECK(occupied > 0);

    // Isosurface of the x-coordinate field through the prism centre.
    RenderMesh rm = *res.renderMesh;
    const std::size_t nVerts = rm.vertices.size() / 3;
    rm.scalars.assign(nVerts, 0.0f);
    for (std::size_t i = 0; i < nVerts; ++i) rm.scalars[i] = rm.vertices[i * 3];
    CHECK(isosurface::canExtract(rm));
    auto iso = isosurface::extractIsosurface(rm, {0.0f});
    CHECK_FALSE(iso.vertices.empty());
}

// The lazy volume-faces builder must outlive the caller's solver-mesh handle:
// releasing MeshLoadResult's mesh (only the RenderMesh survives) must not
// silently drop crinkle/volume display geometry.
TEST_CASE("cfd.cgns.volume_faces_survive_solver_mesh_release") {
    const std::string dir = SCIRENDER_TEST_TMP_DIR;
    std::filesystem::create_directories(dir);
    const std::string path = dir + "/cgns_volume_faces_cube.cgns";
    cgns_fixtures::writeHexCube(path);

    auto res = cfd::loadMesh(path);
    REQUIRE_MESSAGE(res.error.empty(), res.error);
    REQUIRE(res.mesh3);
    REQUIRE(res.renderMesh);
    CHECK(res.mesh3->nCells() == 8);

    auto rm = res.renderMesh;
    res = cfd::MeshLoadResult{}; // release solver mesh + result; keep only rm

    auto vf = rm->getOrBuildVolumeFaces();
    REQUIRE(vf);
    CHECK(vf->cellBounds.size() == 8 * 6);
    CHECK_FALSE(vf->vertices.empty());
}

#else

TEST_CASE("cfd.cgns.not_built_is_noop") {
    MESSAGE("CGNS not built (SCIRENDER_HAVE_CGNS undefined); adapter test skipped");
    CHECK(true);
}

#endif // SCIRENDER_HAVE_CGNS
