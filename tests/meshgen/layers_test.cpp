// Boundary-layer prism generator: layer schedule, guards and collapse.
#include "doctest/doctest.h"

#include "meshgen/classify3d.h"
#include "meshgen/layers.h"
#include "meshgen/surface.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <set>

namespace {

meshgen::BoundaryLayerSettings layerSettings(double total) {
    meshgen::BoundaryLayerSettings s;
    s.nLayers = 3;
    s.expansionRatio = 1.2;
    s.totalThickness = total;
    return s;
}

double meshVolume(const fvm::Mesh<3>& m) {
    double v = 0.0;
    for (std::size_t c = 0; c < m.nCells(); ++c) v += m.cellVolume(c);
    return v;
}

// Unit square in the z = 0 plane, normal +z.
meshgen::SurfaceMesh plate() {
    meshgen::SurfaceMesh s;
    s.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {1.0, 1.0, 0.0}, {0.0, 1.0, 0.0}};
    s.tris = {{0, 1, 2}, {0, 2, 3}};
    return s;
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.layers.flat_plate_volume_matches_thickness") {
    meshgen::BoundaryLayerReport rep;
    const auto mesh = meshgen::buildBoundaryLayers(plate(), layerSettings(0.4), rep).prisms;
    REQUIRE(rep.error.empty());
    CHECK(rep.layersBuilt == 3);
    CHECK(rep.collapsedLayers == 0);
    CHECK(mesh.nCells() == 6); // 2 wall triangles x 3 layers
    CHECK(rep.firstLayer == doctest::Approx(0.4 / (1.0 + 1.2 + 1.44)));
    // Area 1 extruded 0.4 inward: exact for a flat patch.
    CHECK(meshVolume(mesh) == doctest::Approx(0.4).epsilon(1e-12));
    CHECK(mesh.nonManifoldFaces() == 0);
}

TEST_CASE("meshgen.layers.quad_split_keeps_cell_vertices_complete") {
    meshgen::BoundaryLayerReport rep;
    const auto mesh = meshgen::buildBoundaryLayers(plate(), layerSettings(0.4), rep).prisms;
    REQUIRE(rep.error.empty());
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        std::set<std::size_t> faceVerts;
        for (const auto& f : mesh.cellFaces(c))
            for (const auto v : mesh.faceVertices(f)) faceVerts.insert(v);
        for (const auto v : faceVerts)
            CHECK(std::find(mesh.cellVertices(c).begin(), mesh.cellVertices(c).end(), v) !=
                  mesh.cellVertices(c).end());
    }
}

TEST_CASE("meshgen.layers.closed_wall_builds_closed_shell") {
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    auto ls = layerSettings(0.4);
    // Enable the face-thickness guard: with the default 0 (disabled) the 16-segment
    // rim does not collapse, so the guard would not be exercised.
    ls.maxFaceThicknessRatio = 0.2;
    meshgen::BoundaryLayerReport rep;
    const auto mesh = meshgen::buildBoundaryLayers(cyl, ls, rep).prisms;
    REQUIRE(rep.error.empty());
    // The 16-segment rim edges are short, so the face-thickness guard caps the
    // stack below three full layers - that is the guard doing its job.
    CHECK(rep.layersBuilt >= 1);
    CHECK(rep.collapsedLayers > 0);
    CHECK(mesh.nonManifoldFaces() == 0);
    // Inward offset of a closed surface: positive and below area x thickness
    // (a convex surface loses volume as it offsets).
    CHECK(rep.volume > 0.0);
    CHECK(rep.volume < rep.wallArea * 0.4);
}

TEST_CASE("meshgen.layers.thin_gap_aborts") {
    // Two parallel plates 0.01 apart: the medial guard leaves no room for a
    // full layer at the default minimum thickness.
    meshgen::SurfaceMesh wall = plate();
    auto lower = plate();
    for (auto& p : lower.verts) p[2] = -0.01;
    const auto base = static_cast<std::uint32_t>(wall.verts.size());
    for (const auto& p : lower.verts) wall.verts.push_back(p);
    for (const auto& t : lower.tris) wall.tris.push_back({t[0] + base, t[1] + base, t[2] + base});
    // Flip the lower plate so its normals point away from the gap.
    for (std::size_t i = wall.tris.size() - lower.tris.size(); i < wall.tris.size(); ++i)
        std::swap(wall.tris[i][1], wall.tris[i][2]);

    meshgen::BoundaryLayerReport rep;
    const auto mesh = meshgen::buildBoundaryLayers(wall, layerSettings(0.4), rep).prisms;
    CHECK(mesh.nCells() == 0);
    CHECK(rep.error.find("E_LAYER_COLLAPSE") != std::string::npos);
    CHECK(rep.zeroLayerVertices > 0);
    // The tightest supported offset is reported so a driver can cap the stack.
    CHECK(rep.minSupportedThickness > 0.0);
    CHECK(rep.minSupportedThickness < 0.4 / (1.0 + 1.2 + 1.44));
}

TEST_CASE("meshgen.layers.closed_sphere_block_is_finite") {
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto s = layerSettings(0.2);
    s.extrudeInward = false; // into the fluid, as the volume driver uses it
    meshgen::BoundaryLayerReport rep;
    const auto block = meshgen::buildBoundaryLayers(sph, s, rep);
    REQUIRE(rep.error.empty());
    std::size_t bad = 0;
    for (std::size_t c = 0; c < block.prisms.nCells(); ++c) {
        const double v = block.prisms.cellVolume(c);
        if (!(std::isfinite(v) && v > 0.0)) ++bad;
    }
    INFO("bad=" << bad << " cells=" << block.prisms.nCells());
    CHECK(bad == 0);
    CHECK(block.front.tris.size() == sph.tris.size());
}

TEST_CASE("meshgen.layers.invalid_input_is_refused") {
    SUBCASE("nLayers above the node-key limit") {
        // The (vertex, level) node key packs the level into 8 bits.
        meshgen::BoundaryLayerReport rep;
        const auto mesh =
            meshgen::buildBoundaryLayers(plate(), layerSettings(0.4), rep).prisms;
        REQUIRE(rep.error.empty());
        meshgen::BoundaryLayerSettings s = layerSettings(0.4);
        s.nLayers = 256;
        meshgen::BoundaryLayerReport rep2;
        const auto block = meshgen::buildBoundaryLayers(plate(), s, rep2);
        CHECK(block.prisms.nCells() == 0);
        CHECK(rep2.error.find("nLayers") != std::string::npos);
        (void)mesh;
    }
    SUBCASE("degenerate wall triangle yields no zero-volume cell") {
        meshgen::SurfaceMesh collinear;
        collinear.verts = {{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {2.0, 0.0, 0.0}};
        collinear.tris = {{0, 1, 2}};
        meshgen::BoundaryLayerReport rep;
        const auto block = meshgen::buildBoundaryLayers(collinear, layerSettings(0.01), rep);
        CHECK(block.prisms.nCells() == 0);
        CHECK(rep.error.find("non-positive volume") != std::string::npos);
    }
}

TEST_CASE("meshgen.layers.min_thickness_retracts_tight_vertices") {
    // A vertex whose room only fits one thin layer is retracted to zero when
    // the floor says a stack that thin is not worth building.
    auto sph = meshgen::fixtures::icosphere(1.0, 1);
    sph.verts[0] = sph.verts[1];
    sph.verts[0][0] += 0.004; // a near-coincident pair with a tiny medial room
    meshgen::BoundaryLayerSettings s;
    s.nLayers = 3;
    s.expansionRatio = 1.2;
    s.firstLayerThickness = 0.001;
    s.extrudeInward = false;
    s.minThicknessPct = 0.0; // floor off
    meshgen::BoundaryLayerReport rep;
    meshgen::buildBoundaryLayers(sph, s, rep);
    REQUIRE(rep.error.empty());
    CHECK(rep.zeroLayerVertices == 0);
    CHECK(rep.minLayersBuilt >= 1);

    s.minThicknessPct = 50.0; // a stack below 50% of 0.00364 is dropped
    meshgen::BoundaryLayerReport rep2;
    meshgen::buildBoundaryLayers(sph, s, rep2);
    REQUIRE(rep2.error.empty());
    CHECK(rep2.zeroLayerVertices > 0);
    CHECK(rep2.minLayersBuilt >= 1); // the rest still builds
    CHECK(rep2.collapsedLayers > rep.collapsedLayers);
}

TEST_CASE("meshgen.layers.gap_fill_caps_the_stack") {
    // The gap fill percentage is live: a very small share of the 2.0 gap
    // leaves room for a much thinner stack than the default share.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    meshgen::BoundaryLayerSettings s;
    s.nLayers = 3;
    s.expansionRatio = 1.2;
    s.totalThickness = 0.4;
    s.minThicknessPct = 0.0;
    s.gapFillPct = 30.0;
    meshgen::BoundaryLayerReport rep;
    const auto block = meshgen::buildBoundaryLayers(cyl, s, rep);
    REQUIRE(rep.error.empty());
    CHECK(block.prisms.nCells() > 0);

    s.gapFillPct = 1.0; // 0.02 of room across the 2.0 diameter
    meshgen::BoundaryLayerReport rep2;
    const auto block2 = meshgen::buildBoundaryLayers(cyl, s, rep2);
    REQUIRE(rep2.error.empty());
    CHECK(rep2.volume < rep.volume);

    // A floor that rejects the compressed stack aborts the patch.
    s.minThicknessPct = 50.0;
    meshgen::BoundaryLayerReport rep3;
    const auto block3 = meshgen::buildBoundaryLayers(cyl, s, rep3);
    CHECK(block3.prisms.nCells() == 0);
    CHECK(rep3.error.find("E_LAYER_COLLAPSE") != std::string::npos);
}

TEST_CASE("meshgen.layers.terraced_volume_matches_the_roof") {
    // A flat plate whose vertex 0 sits next to vertex 1 leaves a short edge:
    // the stack heights differ per vertex and the cells above the minimum are
    // mixed wedges/tents, not prisms. The block is exactly the region under
    // the front "roof" (each front triangle is planar), so its volume must
    // equal sum(area_wall * (h0 + h1 + h2) / 3) with h = front height.
    auto wall = plate();
    wall.verts[0] = {0.996, 0.0, 0.0}; // short edge 0-1 (0.004)
    meshgen::BoundaryLayerSettings s;
    s.nLayers = 3;
    s.expansionRatio = 1.2;
    s.firstLayerThickness = 0.001;
    s.extrudeInward = false; // +z
    s.maxFaceThicknessRatio = 0.5; // the short edge is what terraces here
    meshgen::BoundaryLayerReport rep;
    const auto block = meshgen::buildBoundaryLayers(wall, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());

    // Mixed cells really occur (a prism has 6 vertices).
    std::size_t nonPrisms = 0;
    for (std::size_t c = 0; c < block.prisms.nCells(); ++c)
        nonPrisms += block.prisms.cellVertices(c).size() == 6 ? 0 : 1;
    INFO("cells=" << block.prisms.nCells() << " nonPrisms=" << nonPrisms);
    CHECK(nonPrisms > 0);

    double reference = 0.0;
    for (std::size_t t = 0; t < wall.tris.size(); ++t) {
        const auto& w = wall.tris[t];
        const auto& f = block.front.tris[t];
        const auto& a = wall.verts[w[0]];
        const auto& b = wall.verts[w[1]];
        const auto& c = wall.verts[w[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
        const double area = 0.5 * std::sqrt(nx * nx + ny * ny + nz * nz);
        const double h0 = block.front.verts[f[0]][2];
        const double h1 = block.front.verts[f[1]][2];
        const double h2 = block.front.verts[f[2]][2];
        reference += area * (h0 + h1 + h2) / 3.0;
    }
    INFO("volume=" << rep.volume << " reference=" << reference);
    CHECK(rep.volume == doctest::Approx(reference).epsilon(1e-12));
}

TEST_CASE("meshgen.layers.terraced_stack_keeps_high_vertices") {
    // One short edge (a vertex moved next to its neighbour) leaves two wall
    // vertices with room for only one layer while the rest support three.
    // The stack terraces: the high vertices keep all their layers instead of
    // the whole patch collapsing to the minimum.
    auto sph = meshgen::fixtures::icosphere(1.0, 1);
    sph.verts[0] = sph.verts[1];
    sph.verts[0][0] += 0.004; // shortest edge ~0.004 at vertices 0 and 1
    meshgen::BoundaryLayerSettings s;
    s.nLayers = 3;
    s.expansionRatio = 1.2;
    s.firstLayerThickness = 0.001; // cumulative 0.001, 0.0022, 0.00364
    s.extrudeInward = false;
    meshgen::BoundaryLayerReport rep;
    const auto block = meshgen::buildBoundaryLayers(sph, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.layersBuilt == 3); // the maximum, not the minimum
    CHECK(rep.zeroLayerVertices == 0);
    CHECK(block.prisms.nCells() > sph.tris.size()); // more than one layer somewhere
    std::size_t bad = 0;
    for (std::size_t c = 0; c < block.prisms.nCells(); ++c) {
        const double v = block.prisms.cellVolume(c);
        if (!(std::isfinite(v) && v > 0.0)) ++bad;
    }
    INFO("bad=" << bad << " cells=" << block.prisms.nCells());
    CHECK(bad == 0);
    CHECK(block.prisms.nonManifoldFaces() == 0);
    // The front stays one triangle per wall triangle and stays closed.
    CHECK(block.front.tris.size() == sph.tris.size());
    CHECK(meshgen::watertightReport(block.front).watertight);
    // Terracing: some front vertices sit at one layer, others at three.
    double minOffset = 1e300, maxOffset = 0.0;
    for (const auto& p : block.front.verts) {
        double r = 0.0;
        for (double x : p) r += x * x;
        r = std::sqrt(r) - 1.0;
        minOffset = std::min(minOffset, r);
        maxOffset = std::max(maxOffset, r);
    }
    INFO("front offset " << minOffset << " .. " << maxOffset);
    CHECK(minOffset < 0.002);
    CHECK(maxOffset > 0.003);
}

} // namespace meshgen
