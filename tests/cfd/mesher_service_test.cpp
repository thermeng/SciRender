// Mesher service: STL -> volume mesh wiring and the prism-front default path.
#include "doctest/doctest.h"

#include "cfd/mesher_service.h"
#include "mesh/Mesh.h"
#include "meshgen/surface.h"
#include "support/test_support.h"

#include "../meshgen/surface_fixtures.h"

#include <algorithm>
#include <array>
#include <map>
#include <string>

namespace {
bool sameVec3(const std::array<double, 3>& a,
             const std::array<double, 3>& b) {
    return a[0] == b[0] && a[1] == b[1] && a[2] == b[2];
}
} // namespace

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
    // Coarse far field: these mechanics tests are not about sizing, and
    // the 200% Max Size default would refine this whole domain finely.
    req.remesh.maxSizePct = 1000.0;

    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    const auto& groups = out.result.mesh3->boundaryGroups();
    CHECK(groups.count("wall") == 1);
    for (int i = 1; i <= 6; ++i)
        CHECK(groups.count("surface_" + std::to_string(i)) == 1);
    // Wall patch triangles must stay 1:1 with the input (remeshed) wall.
    CHECK(out.result.mesh3->boundaryGroups().at("wall").size() ==
          out.previewSurface.tris.size());
    // No stray boundary faces anywhere (a dropped fill tet next to the
    // prism front would expose its prism top and a tet side as strays).
    CHECK(groups.count("stray") == 0);
    // The report names the cell types, so one glance shows the prism count.
    CHECK(out.report.find("cellTypes=") != std::string::npos);
    CHECK(out.report.find("tets=") != std::string::npos);
    CHECK(out.report.find("prisms=") != std::string::npos);
    // Human-readable summary mirrors the backend + prism outcome in prose.
    CHECK(out.summary.find("box pts") != std::string::npos);
    CHECK(out.summary.find("Prism-front volume") != std::string::npos);
    CHECK(out.summary.find("Prisms ") != std::string::npos);
    CHECK(out.summary.find("Quality:") != std::string::npos);
}

TEST_CASE("cfd.mesher_service.preview_surface_matches_volume_wall") {
    // The remeshed surface shown by Remesh Preview must be exactly the
    // wall patch of the generated volume mesh (workflow: preview
    // surface becomes the boundary). Regression: preview used the
    // wall-only remesh while volume used the union-remesh wall part,
    // whose per-vertex Base Size cap sized flat regions differently -
    // same settings gave 2668 preview triangles vs a 2424-triangle
    // wall patch on Cylinder.stl at Base Size 1.
    test_support::requireSample("Cylinder.stl");
    std::string err;
    const auto surf =
        cfd::surfaceFromStl(test_support::samplePath("Cylinder.stl").string(), err);
    REQUIRE(surf.tris.size() > 0);

    cfd::MesherRequest previewReq;
    previewReq.remeshPreview = true;
    previewReq.hMin = 1.0;
    previewReq.remesh.maxSizePct = 1000.0; // keep the volume run light
    previewReq.preloadedSurface = surf;
    const cfd::MesherOutcome previewOut = cfd::generateMeshFromStl(previewReq);
    INFO("preview error: " << previewOut.result.error);
    REQUIRE(previewOut.result.error.empty());
    REQUIRE(!previewOut.previewSurface.tris.empty());

    cfd::MesherRequest volumeReq;
    volumeReq.volumeMesh = true;
    volumeReq.hMin = 1.0;
    volumeReq.remesh.maxSizePct = 1000.0;
    volumeReq.preloadedSurface = surf;
    const cfd::MesherOutcome volumeOut = cfd::generateMeshFromStl(volumeReq);
    INFO("volume error: " << volumeOut.result.error);
    REQUIRE(volumeOut.result.error.empty());
    REQUIRE(volumeOut.result.mesh3 != nullptr);
    const auto& groups = volumeOut.result.mesh3->boundaryGroups();
    REQUIRE(groups.count("wall") == 1);
    INFO("preview tris=" << previewOut.previewSurface.tris.size()
                         << " wall patch=" << groups.at("wall").size());
    CHECK(groups.at("wall").size() == previewOut.previewSurface.tris.size());
}

TEST_CASE("cfd.mesher_service.no_prism_fill_has_no_stray_faces") {
    // Regression (user report: 36 stray faces on the basic cylinder
    // case, prisms off): fill tets beside the lateral wall near the cap
    // rims were dropped by the closest-front-triangle side test - their
    // closest front triangle is a cap face, whose half-space excludes
    // them - exposing stray boundary faces. The side test is now
    // edge-aware (ambiguous at rim edges, where solid/prism containment
    // decides). Measured pre-fix: patch stray=32 at this configuration.
    test_support::requireSample("Cylinder.stl");
    std::string err;
    const auto surf =
        cfd::surfaceFromStl(test_support::samplePath("Cylinder.stl").string(), err);
    REQUIRE(surf.tris.size() > 0);
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 1.0;
    req.remesh.maxSizePct = 200.0;
    req.remesh.maxChordalErrorPct = 0.0;
    req.remesh.prismLayers = false;
    req.preloadedSurface = surf;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    const auto& groups = out.result.mesh3->boundaryGroups();
    CHECK(groups.count("stray") == 0);
    REQUIRE(groups.count("wall") == 1);
    CHECK(groups.at("wall").size() == out.previewSurface.tris.size());
}

TEST_CASE("cfd.mesher_service.prisms_can_be_turned_off") {
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.remesh.maxSizePct = 1000.0; // coarse far field (see above)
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

TEST_CASE("cfd.mesher_service.octree_volume_mesher_reachable") {
    // The Octree backend must be selectable through the service request the
    // UI builds (VolumeMesher::Octree), producing a conforming volume mesh
    // with the octree report detail instead of the prism-front detail.
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.volumeMesher = cfd::VolumeMesher::Octree;

    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    INFO("summary:\n" << out.summary);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    CHECK(out.result.mesh3->nCells() > 0);
    CHECK(out.report.find("cutCells=") != std::string::npos);
    CHECK(out.report.find("prismCells=") == std::string::npos);
    // Human-readable summary for the status line (token report stays intact).
    CHECK(out.summary.find("Octree volume") != std::string::npos);
    CHECK(out.summary.find("Cut cells") != std::string::npos);
    CHECK(out.summary.find("Patches:") != std::string::npos);
    const auto& groups = out.result.mesh3->boundaryGroups();
    CHECK(groups.count("wall") == 1);
    CHECK(groups.count("stray") == 0);
}

TEST_CASE("cfd.mesher_service.prism_first_layer_height_reaches_mesher") {
    // First Height (% of Base Size) overrides the total-derived first
    // layer thickness: base 0.25 x 10% = 0.025 first layer.
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.remesh.maxSizePct = 1000.0; // coarse far field (see above)
    req.remesh.prismFirstLayerPct = 10.0;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    const auto pos = out.report.find("firstLayer=");
    REQUIRE(pos != std::string::npos);
    CHECK(std::stod(out.report.substr(pos + 11)) == doctest::Approx(0.025).epsilon(0.02));
}

TEST_CASE("cfd.mesher_service.prism_front_polyhedra_fill") {
    // Fill Mode = Polyhedra on the prism-front backend: core tets
    // agglomerate, so the report/summary name polyhedra cells.
    cfd::MesherRequest req;
    req.volumeMesh = true;
    req.hMin = 0.25;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.remesh.maxSizePct = 1000.0; // coarse far field (see above)
    req.volumeMesher = cfd::VolumeMesher::PrismFront;
    req.coreFill = meshgen::CoreFillMode::Polyhedra;

    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    INFO("summary:\n" << out.summary);
    REQUIRE(out.result.error.empty());
    REQUIRE(out.result.mesh3 != nullptr);
    CHECK(out.report.find("polyhedra=") != std::string::npos);
    CHECK(out.summary.find("polyhedra") != std::string::npos);
    CHECK(out.result.mesh3->boundaryGroups().count("stray") == 0);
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
        req.remesh.maxSizePct = 1000.0; // coarse far field (see above)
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
    // The user's repro geometry: no stray boundary faces, wall stays 1:1
    // with the remeshed input wall.
    const auto& groups = out.result.mesh3->boundaryGroups();
    CHECK(groups.count("stray") == 0);
    REQUIRE(groups.count("wall") == 1);
    CHECK(groups.at("wall").size() == out.previewSurface.tris.size());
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


TEST_CASE("cfd.mesher_service.gradation_single_source_fans_out") {
    // One setting must drive both the size-field gradation and the remesh
    // grading pass; there is no second field/min-merge to drift from.
    cfd::RemeshSettings s;
    s.gradationRate = 1.4;
    const auto lim = cfd::remeshLimitsFrom(s);
    meshgen::SizeFieldLimits slim{};
    cfd::applyRemeshSizeField(s, slim, 1.0, 1.0);
    CHECK(lim.gradationRate == 1.4);
    CHECK(slim.gradationRate == 1.4);

    // 1.0 is off in both mechanisms.
    s.gradationRate = 1.0;
    const auto limOff = cfd::remeshLimitsFrom(s);
    meshgen::SizeFieldLimits slimOff{};
    cfd::applyRemeshSizeField(s, slimOff, 1.0, 1.0);
    CHECK(limOff.gradationRate == 1.0);
    CHECK(slimOff.gradationRate == 1.0);
}

TEST_CASE("cfd.mesher_service.domain_default_matches_auto_and_report") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    const auto [mn, mx] = cfd::surfaceBounds(s);
    const auto old = cfd::autoDomain(s, meshgen::FlowDir::PosX);
    cfd::DomainSettings ds; // Auto, +X, Standard (3/6/3)
    const auto r = cfd::resolveDomain(mn, mx, ds);
    REQUIRE(r.valid);
    // The default resolution equals the previous hidden auto box exactly.
    const bool defaultMin = sameVec3(r.min, old.first);
    CHECK(defaultMin);
    const bool defaultMax = sameVec3(r.max, old.second);
    CHECK(defaultMax);
    CHECK(r.upstream == 3.0);
    CHECK(r.downstream == 6.0);
    CHECK(r.sides == 3.0);
    // The request carries the domain and the report includes the recipe.
    cfd::MesherRequest req;
    req.preloadedSurface = s;
    req.hMin = 0.5;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    REQUIRE(out.result.error.empty());
    const bool hasDomainRecipe = out.report.find("[Domain]") != std::string::npos;
    CHECK(hasDomainRecipe);
    CHECK(out.report.find("mode=auto") != std::string::npos);
    CHECK(out.domain.valid);
    const bool outMin = sameVec3(out.domain.min, old.first);
    CHECK(outMin);
    const bool outMax = sameVec3(out.domain.max, old.second);
    CHECK(outMax);
}

TEST_CASE("cfd.mesher_service.domain_presets_and_direction") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    const auto [mn, mx] = cfd::surfaceBounds(s);
    cfd::DomainSettings std;
    std.preset = cfd::DomainPreset::Standard;
    const auto rs = cfd::resolveDomain(mn, mx, std);
    cfd::DomainSettings compact;
    compact.preset = cfd::DomainPreset::Compact;
    const auto rc = cfd::resolveDomain(mn, mx, compact);
    cfd::DomainSettings large;
    large.preset = cfd::DomainPreset::Large;
    const auto rl = cfd::resolveDomain(mn, mx, large);
    REQUIRE(rs.valid);
    REQUIRE(rc.valid);
    REQUIRE(rl.valid);
    const auto maxSide = [](const cfd::DomainResolution& r) {
        return std::max({r.max[0] - r.min[0], r.max[1] - r.min[1],
                        r.max[2] - r.min[2]});
    };
    CHECK(maxSide(rc) < maxSide(rs));
    CHECK(maxSide(rl) > maxSide(rs));
    // PosZ pads along Z (upstream+downstream on Z vs sides-only on Z for +X).
    cfd::DomainSettings pz;
    pz.flow = meshgen::FlowDir::PosZ;
    const auto rpz = cfd::resolveDomain(mn, mx, pz);
    const double zStd = rs.max[2] - rs.min[2];
    const double zPz = rpz.max[2] - rpz.min[2];
    CHECK(zPz > zStd);
    // NegX puts the 6D downstream on +X and 3D upstream on -X (mirrored).
    cfd::DomainSettings nx;
    nx.flow = meshgen::FlowDir::NegX;
    const auto rnx = cfd::resolveDomain(mn, mx, nx);
    CHECK(rnx.min[0] < rs.min[0]);
    CHECK(rnx.max[0] < rs.max[0]);
}

TEST_CASE("cfd.mesher_service.domain_seed_default_inside_and_outside") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    const auto [mn, mx] = cfd::surfaceBounds(s);
    cfd::DomainSettings ds; // Auto, +X, Standard (3/6/3)
    const auto r = cfd::resolveDomain(mn, mx, ds);
    REQUIRE(r.valid);
    // The derived seed is inside the resolved domain (split per axis: doctest
        // forbids && inside a CHECK expression).
        const bool inX = (r.seed[0] >= r.min[0]) && (r.seed[0] <= r.max[0]);
        const bool inY = (r.seed[1] >= r.min[1]) && (r.seed[1] <= r.max[1]);
        const bool inZ = (r.seed[2] >= r.min[2]) && (r.seed[2] <= r.max[2]);
        CHECK(inX);
        CHECK(inY);
        CHECK(inZ);
    // ...and outside the surface bbox (no "may be inside the solid" warning).
    const bool outsideX = (r.seed[0] < mn[0]) || (r.seed[0] > mx[0]);
    const bool outsideY = (r.seed[1] < mn[1]) || (r.seed[1] > mx[1]);
    const bool outsideZ = (r.seed[2] < mn[2]) || (r.seed[2] > mx[2]);
    CHECK(outsideX);
    CHECK(outsideY);
    CHECK(outsideZ);
}


TEST_CASE("cfd.mesher_service.domain_custom_and_invalid") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    const auto [mn, mx] = cfd::surfaceBounds(s);
    cfd::DomainSettings c;
    c.mode = cfd::DomainMode::Custom;
    c.hasCustomBounds = true;
    c.customMin = {-2.0, -2.0, -2.0};
    c.customMax = {2.0, 2.0, 2.0};
    const auto rc = cfd::resolveDomain(mn, mx, c);
    REQUIRE(rc.valid);
    const bool customMin = sameVec3(rc.min, c.customMin);
    CHECK(customMin);
    const bool customMax = sameVec3(rc.max, c.customMax);
    CHECK(customMax);
    // Invalid custom (min == max) is refused by the mesher with a domain error.
    cfd::DomainSettings bad;
    bad.mode = cfd::DomainMode::Custom;
    bad.hasCustomBounds = true;
    bad.customMin = {0.0, 0.0, 0.0};
    bad.customMax = {0.0, 0.0, 0.0};
    const auto rb = cfd::resolveDomain(mn, mx, bad);
    CHECK(!rb.valid);
    const bool hasErrors = !rb.errors.empty();
    CHECK(hasErrors);
    cfd::MesherRequest req;
    req.preloadedSurface = s;
    req.hMin = 0.5;
    req.domain = bad;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    const bool hasError = !out.result.error.empty();
    CHECK(hasError);
    CHECK(out.domain.valid == false);
    const bool hasDomainRecipe = out.report.find("[Domain]") != std::string::npos;
    CHECK(hasDomainRecipe);
}

TEST_CASE("cfd.mesher_service.chordal_default_scales_with_base_size") {
    // MW-P1-1: the chordal default is a percentage of Base Size, resolved to
    // an absolute sagitta at meshing time; 0 disables; an explicitly set
    // absolute value is preserved verbatim (never silently reinterpreted).
    cfd::RemeshSettings s;
    CHECK(s.maxChordalErrorPct == doctest::Approx(1.0));
    CHECK(s.maxChordalError == doctest::Approx(0.0)); // unset: pct path
    CHECK(cfd::resolvedMaxChordalError(s, 1000.0) == doctest::Approx(10.0));
    CHECK(cfd::resolvedMaxChordalError(s, 1.0) == doctest::Approx(0.01));
    CHECK(cfd::resolvedMaxChordalError(s, 10.0) == doctest::Approx(0.1));

    cfd::RemeshSettings legacy;
    legacy.maxChordalErrorPct = 5.0;
    legacy.maxChordalError = 0.01; // explicit absolute override wins as-is
    CHECK(cfd::resolvedMaxChordalError(legacy, 1000.0) == doctest::Approx(0.01));

    cfd::RemeshSettings off;
    off.maxChordalErrorPct = 0.0;
    CHECK(cfd::resolvedMaxChordalError(off, 1000.0) == doctest::Approx(0.0));

    // Invalid pct is refused up front with a named error.
    {
        cfd::RemeshSettings bad;
        bad.maxChordalErrorPct = -1.0;
        cfd::MesherRequest req;
        req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 1);
        req.hMin = 0.5;
        req.remesh = bad;
        const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
        CHECK(out.result.error.find("maxChordalErrorPct") != std::string::npos);
    }

    // On a 1000-unit sphere the scaled default must not drive the surface
    // target far below Base Size the way the old absolute 0.01 did.
    const auto surf = meshgen::fixtures::icosphere(500.0, 2);
    const auto [mn, mx] = cfd::surfaceBounds(surf);
    const double diag = std::sqrt((mx[0] - mn[0]) * (mx[0] - mn[0]) +
                                  (mx[1] - mn[1]) * (mx[1] - mn[1]) +
                                  (mx[2] - mn[2]) * (mx[2] - mn[2]));
    const double base = diag / 100.0; // auto Base Size
    auto makeField = [&](const cfd::RemeshSettings& rs) {
        meshgen::SizeFieldLimits slim{};
        slim.hMin = base;
        cfd::applyRemeshSizeField(rs, slim, 0.0, base);
        return meshgen::SizeField(surf, mn, mx, slim);
    };
    meshgen::SizeFieldLimits slim{};
    slim.hMin = base;
    cfd::applyRemeshSizeField(s, slim, 0.0, base);
    CHECK(slim.maxChordalError == doctest::Approx(base * 0.01));
    const auto fNew = makeField(s);
    const auto fOld = makeField(legacy);
    const double hNew = fNew.sizeAt(surf.verts[0]);
    const double hOld = fOld.sizeAt(surf.verts[0]);
    CHECK(hNew == doctest::Approx(base).epsilon(1e-9));
    CHECK(hOld < hNew * 0.5);
}

TEST_CASE("cfd.mesher_service.report_logs_resolved_chordal_and_expected") {
    // MW-P1-1 observability: the remesh report carries the resolved chordal
    // limit and the expected-vs-actual triangle diagnostic.
    cfd::MesherRequest req;
    req.preloadedSurface = meshgen::fixtures::icosphere(1.0, 2);
    req.hMin = 0.25;
    const cfd::MesherOutcome out = cfd::generateMeshFromStl(req);
    INFO("error: " << out.result.error);
    INFO("report: " << out.report);
    REQUIRE(out.result.error.empty());
    CHECK(out.report.find("chordalResolved=") != std::string::npos);
    CHECK(out.report.find("chordalPctOfBase=") != std::string::npos);
    CHECK(out.report.find("expected~") != std::string::npos);
    CHECK(out.report.find("actualTris=") != std::string::npos);
    CHECK(out.report.find("ratio=") != std::string::npos);
    const auto pos = out.report.find("expected~");
    REQUIRE(pos != std::string::npos);
    CHECK(std::stod(out.report.substr(pos + 9)) > 0.0);
}

} // namespace cfd
