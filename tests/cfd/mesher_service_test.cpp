// Mesher service: STL -> volume mesh wiring and the prism-front default path.
#include "doctest/doctest.h"

#include "cfd/mesher_service.h"
#include "mesh/Mesh.h"
#include "meshgen/surface.h"
#include "support/test_support.h"

#include "../meshgen/surface_fixtures.h"

#include <map>
#include <string>

TEST_SUITE("cfd") {

TEST_CASE("cfd.mesher_service.cell_type_summary") {
    using namespace meshgen;
    // One tetrahedron.
    {
        const fvm::Mesh<3> m({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}},
                             {{0, 1, 2, 3}});
        CHECK(cfd::cellTypeSummary(m) == "tets=1");
    }
    // One triangular prism (wedge): 6 vertices, 5 faces.
    {
        const fvm::Mesh<3> m({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0},
                             {0.0, 0.0, 1.0}, {1.0, 0.0, 1.0}, {0.0, 1.0, 1.0}},
                            {{0, 1, 2, 3, 4, 5}},
                            {{{0, 1, 2}, {3, 5, 4}, {0, 1, 4, 3}, {1, 2, 5, 4}, {2, 0, 3, 5}}});
        CHECK(cfd::cellTypeSummary(m) == "prisms=1");
    }
    // Empty.
    CHECK(cfd::cellTypeSummary(fvm::Mesh<3>{}) == "none");
}

TEST_CASE("cfd.mesher_service.volume_mesh_defaults_to_prism_front") {
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);

    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    const auto& groups = out.result.mesh3->boundaryGroups();
    CHECK(groups.count("wall") == 1);
    for (int i = 1; i <= 6; ++i)
        CHECK(groups.count("surface_" + std::to_string(i)) == 1);
    // The report names the cell types, so one glance shows the prism count.
    CHECK(out.report.find("cellTypes=") != std::string::npos);
    CHECK(out.report.find("tets=") != std::string::npos);
    CHECK(out.report.find("prisms=") != std::string::npos);
}

TEST_CASE("cfd.mesher_service.prisms_can_be_turned_off") {
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.remesh.prismLayers = false;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    CHECK(out.report.find("cellTypes=") != std::string::npos);
    CHECK(out.report.find("prisms=") == std::string::npos);
    CHECK(out.report.find("tets=") != std::string::npos);
}

TEST_CASE("cfd.mesher_service.prism_settings_reach_the_mesher") {
    // Each prism control must reach the volume mesher, not just the on/off
    // switch. The thickness is also clamped by the wall's medial/shortest-edge
    // guards through the collapse retry, which is documented here.
    auto run = [](int layers, double expansion, double thicknessPct) {
        cfd::MesherRequest req;
        req.volumeMesh = true;
        req.hMin = 0.25;
        req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
        req.remesh.prismLayers = true;
        req.remesh.prismLayerCount = layers;
        req.remesh.prismExpansion = expansion;
        req.remesh.prismThicknessPct = thicknessPct;
        const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
        INFO("error: " << out.result.error);
        INFO("report: " << out.report);
        REQUIRE(out.result.error.empty());
        REQUIRE(out.result.mesh3 != nullptr);
        return out.report;
    };
    auto firstLayer = [](const std::string& report) {
        const auto pos = report.find("firstLayer=");
        return pos == std::string::npos ? -1.0 : std::stod(report.substr(pos + 11));
    };
    auto prismCells = [](const std::string& report) {
        const auto pos = report.find("cellTypes=");
        const auto p2 = pos == std::string::npos ? pos : report.find("prisms=", pos);
        return p2 == std::string::npos ? 0 : std::stoi(report.substr(p2 + 7));
    };
    const auto base = run(3, 1.2, 40.0);
    const auto moreLayers = run(6, 1.2, 40.0);
    const auto moreExpansion = run(3, 2.0, 40.0);
    const auto moreThickness = run(3, 1.2, 80.0);
    const auto thinThickness = run(3, 1.2, 5.0);
    // Layer count: more layers of the same total means a thinner first layer
    // and more prism cells.
    CHECK(firstLayer(moreLayers) < firstLayer(base));
    CHECK(prismCells(moreLayers) > prismCells(base));
    // Expansion: same layer count and total, a different first layer.
    CHECK(firstLayer(base) != doctest::Approx(firstLayer(moreExpansion)));
    // Thickness: doubling it doubles the first layer - the request is
    // honoured, not clamped to a single wall-limited stack.
    CHECK(firstLayer(moreThickness) == doctest::Approx(2.0 * firstLayer(base)));
    // Below the wall's limits the thickness is honoured exactly
    // (5% of the 0.25 base, split by the 1 + 1.2 + 1.44 series).
    CHECK(firstLayer(thinThickness) == doctest::Approx(0.05 * 0.25 / (1.0 + 1.2 + 1.44)));
    CHECK(thinThickness.find("layers=3/3") != std::string::npos);
}

TEST_CASE("cfd.mesher_service.thick_prism_request_still_builds_prisms") {
    // 200% of Base Size on the sample cylinder exceeds what the wall supports.
    // The block used to be skipped entirely; it must instead clamp the first
    // layer to the room and report both the achieved and the requested value.
    test_support::requireSample("Cylinder.stl");
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 1.0;
    std::string err;
    req.preloadedSurface =
        cfd::surfaceFromStl(test_support::samplePath("Cylinder.stl").string(), err);
    REQUIRE(req.preloadedSurface.has_value());
    REQUIRE(req.preloadedSurface->tris.size() > 0);
    req.remesh.prismThicknessPct = 200.0;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    CHECK(out.report.find("prismCells=0;") == std::string::npos);
    CHECK(out.report.find("prismsSkipped=1") == std::string::npos);
    const auto firstLayer = [](const std::string& report) {
        const auto pos = report.find("firstLayer=");
        return pos == std::string::npos ? -1.0 : std::stod(report.substr(pos + 11));
    };
    const auto requested = [](const std::string& report) {
        const auto pos = report.find("firstLayerRequested=");
        return pos == std::string::npos ? -1.0 : std::stod(report.substr(pos + 20));
    };
    CHECK(requested(out.report) == doctest::Approx(2.0 / (1.0 + 1.2 + 1.44)));
    // With the edge cap off, the requested first layer is what gets built.
    CHECK(firstLayer(out.report) == doctest::Approx(requested(out.report)));
}


} // namespace cfd
