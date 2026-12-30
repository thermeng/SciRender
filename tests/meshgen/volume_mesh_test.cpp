// Octree volume mesher: conforming assembly, classification and refusals.
#include "doctest/doctest.h"

#include "meshgen/classify3d.h"
#include "meshgen/layers.h"
#include "meshgen/delaunay.h"
#include "meshgen/prism_volume.h"
#include "meshgen/size_field.h"
#include "meshgen/volume_mesh.h"
#include "meshgen/octree.h"
#include "meshgen/surface.h"

#include "surface_fixtures.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <map>
#include <cstdio>

namespace {

constexpr std::array<double, 3> kBoxMn{-2.0, -2.0, -2.0};
constexpr std::array<double, 3> kBoxMx{2.0, 2.0, 2.0};

meshgen::VolumeMeshSettings settings(double hMin, double hMax,
                                     std::array<double, 3> seed = {1.9, 1.9, 1.9}) {
    meshgen::VolumeMeshSettings s;
    s.hMin = hMin;
    s.hMax = hMax;
    s.seed = seed;
    return s;
}

double meshVolume(const fvm::Mesh<3>& m) {
    double v = 0.0;
    for (std::size_t c = 0; c < m.nCells(); ++c) v += m.cellVolume(c);
    return v;
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.volume_mesh.box_only_is_conforming") {
    const meshgen::SurfaceMesh empty;
    meshgen::VolumeMeshReport rep;
    const auto mesh = meshgen::generateVolumeMesh(empty, kBoxMn, kBoxMx, settings(1.0, 1.0), rep);
    REQUIRE(rep.error.empty());
    CHECK(mesh.nCells() == 64);
    CHECK(mesh.nonManifoldFaces() == 0);
    CHECK(meshVolume(mesh) == doctest::Approx(64.0).epsilon(1e-12));
    // 6 box faces, each tiled 4x4 at level 2.
    std::size_t boxFaces = 0;
    for (const auto& [name, n] : rep.patches)
        if (name.rfind("surface_", 0) == 0) boxFaces += n;
    CHECK(boxFaces == 96);
}

TEST_CASE("meshgen.volume_mesh.box_minus_sphere_volume_and_conformity") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::VolumeMeshReport rep;
    // Fine surface band next to much coarser cells: exercises the hanging-node
    // splitting on many faces.
    const auto mesh =
        meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, settings(0.25, 2.0), rep);
    REQUIRE(rep.error.empty());
    CHECK(mesh.nCells() > 0);
    CHECK(mesh.nonManifoldFaces() == 0);
    // Every cell is inside the box and no cell has non-positive volume.
    for (std::size_t c = 0; c < mesh.nCells(); ++c) CHECK(mesh.cellVolume(c) > 0.0);
    // Staircase error is bounded by roughly surface area x cell size.
    const double sphereVol = 4.0 / 3.0 * 3.14159265358979323846;
    CHECK(std::abs(rep.fluidVolume + sphereVol - 64.0) < 2.0);
    INFO("cut=" << rep.cutLeaves << " clipped=" << rep.cutCellsClipped << " approx=" << rep.cutCellsApproximated << " dropped=" << rep.cutCellsDropped);
    CHECK(rep.cutLeaves > 0);
    CHECK(rep.cutCellsClipped > 0);
}

TEST_CASE("meshgen.volume_mesh.surface_outside_box_is_refused") {
    // The box is the meshing domain: a solid poking out of it would have its
    // cut points silently snapped onto the box faces by the vertex table.
    auto shifted = meshgen::fixtures::icosphere(1.0, 1);
    for (auto& p : shifted.verts) p[0] += 1.8;
    meshgen::VolumeMeshReport rep;
    const auto mesh =
        meshgen::generateVolumeMesh(shifted, kBoxMn, kBoxMx, settings(0.5, 1.0, {-1.9, -1.9, -1.9}), rep);
    CHECK(mesh.nCells() == 0);
    CHECK(rep.error.find("outside the background box") != std::string::npos);
}

TEST_CASE("meshgen.volume_mesh.seed_inside_surface_is_refused") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 1);
    meshgen::VolumeMeshReport rep;
    const auto mesh =
        meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, settings(0.5, 1.0, {0.0, 0.0, 0.0}), rep);
    CHECK(mesh.nCells() == 0);
    CHECK(rep.error.find("locationInMesh") != std::string::npos);
}

TEST_CASE("meshgen.volume_mesh.seed_outside_box_is_refused") {
    const meshgen::SurfaceMesh empty;
    meshgen::VolumeMeshReport rep;
    const auto mesh =
        meshgen::generateVolumeMesh(empty, kBoxMn, kBoxMx, settings(1.0, 1.0, {5.0, 0.0, 0.0}), rep);
    CHECK(mesh.nCells() == 0);
    CHECK_FALSE(rep.error.empty());
}

TEST_CASE("meshgen.volume_mesh.deterministic") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::VolumeMeshReport a, b;
    const auto ma = meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, settings(0.5, 1.0), a);
    const auto mb = meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, settings(0.5, 1.0), b);
    REQUIRE(a.error.empty());
    REQUIRE(b.error.empty());
    CHECK(ma.nCells() == mb.nCells());
    CHECK(a.fluidVolume == doctest::Approx(b.fluidVolume).epsilon(1e-15));
}

TEST_CASE("meshgen.volume_mesh.refinement_regions_and_transition_buffer") {
    const meshgen::SurfaceMesh empty;
    const auto base = settings(0.25, 2.0); // maxLevel 4, background level 1
    meshgen::VolumeMeshReport r0;
    const auto m0 = meshgen::generateVolumeMesh(empty, kBoxMn, kBoxMx, base, r0);
    REQUIRE(r0.error.empty());
    CHECK(r0.leavesByLevel[3] == 0);
    CHECK(r0.leavesByLevel[1] == 8);

    auto refined = base;
    meshgen::RefinementRegion region;
    region.shape = meshgen::RefinementRegion::Shape::Sphere;
    region.a = {0.0, 0.0, 0.0};
    region.radius = 0.6;
    region.level = 3;
    refined.regions.push_back(region);
    meshgen::VolumeMeshReport r1;
    const auto m1 = meshgen::generateVolumeMesh(empty, kBoxMn, kBoxMx, refined, r1);
    REQUIRE(r1.error.empty());
    CHECK(r1.leavesByLevel[3] > 0);
    CHECK(m1.nCells() > m0.nCells());

    // One transition buffer ring widens the intermediate band.
    refined.transitionCells = 1;
    meshgen::VolumeMeshReport r2;
    const auto m2 = meshgen::generateVolumeMesh(empty, kBoxMn, kBoxMx, refined, r2);
    REQUIRE(r2.error.empty());
    CHECK(r2.leavesByLevel[3] > r1.leavesByLevel[3]);
    CHECK(m2.nCells() > m1.nCells());
}

TEST_CASE("meshgen.volume_mesh.feature_and_distance_bands") {
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    auto s = settings(0.5, 2.0);
    s.levelSurfaceMin = 1; // coarse surface band
    s.levelSurfaceMax = 1; // no feature band
    meshgen::VolumeMeshReport coarse;
    const auto mc = meshgen::generateVolumeMesh(cyl, kBoxMn, kBoxMx, s, coarse);
    REQUIRE(coarse.error.empty());
    CHECK(coarse.leavesByLevel[3] == 0);

    s.levelSurfaceMax = 3; // feature band finer than the surface band
    meshgen::VolumeMeshReport feat;
    const auto mf = meshgen::generateVolumeMesh(cyl, kBoxMn, kBoxMx, s, feat);
    REQUIRE(feat.error.empty());
    CHECK(feat.leavesByLevel[3] > 0); // rim edges captured
    CHECK(mf.nCells() > mc.nCells());

    auto band = settings(0.5, 2.0);
    band.levelSurfaceMin = 1;
    band.distanceBand = 0.5;
    band.distanceBandLevel = 3;
    meshgen::VolumeMeshReport rb;
    const auto mb = meshgen::generateVolumeMesh(cyl, kBoxMn, kBoxMx, band, rb);
    REQUIRE(rb.error.empty());
    CHECK(rb.leavesByLevel[3] > 0);
}

TEST_CASE("meshgen.volume_mesh.shared_size_field_drives_levels") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::SizeFieldLimits sl;
    sl.hMin = 0.5;
    sl.hMax = 2.0;
    sl.growth = 0.5;
    const meshgen::SizeField sizes(sphere, kBoxMn, kBoxMx, sl);
    auto s = settings(0.1, 0.0); // fallback hMin deliberately much finer
    s.sizeField = &sizes;
    meshgen::VolumeMeshReport rep;
    const auto mesh = meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, s, rep);
    REQUIRE(rep.error.empty());
    CHECK(mesh.nonManifoldFaces() == 0);
    // Near the surface the field is at hMin: level log2(4 / 0.5) = 3.
    CHECK(rep.leavesByLevel[3] > 0);
    // Far away the field grows, so coarser levels exist too (the box corner
    // reaches ~1.75, i.e. level 2).
    CHECK(rep.leavesByLevel[2] > 0);
    // The fallback hMin (0.1) would have allowed level 5+: the field wins.
    CHECK(rep.leavesByLevel[4] == 0);
    CHECK(rep.leavesByLevel[5] == 0);
}

TEST_CASE("meshgen.volume_mesh.layer_slabs_partition_cut_cells") {
    const auto sphere = meshgen::fixtures::icosphere(1.0, 2);
    const double sphereVol = 4.0 / 3.0 * 3.14159265358979323846;
    meshgen::VolumeMeshReport plain;
    const auto m0 = meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, settings(0.5, 1.0), plain);
    REQUIRE(plain.error.empty());

    auto layered = settings(0.5, 1.0);
    layered.layerCount = 3;
    layered.layerExpansion = 1.2;
    layered.layerTotalThickness = 0.4;
    meshgen::VolumeMeshReport rep;
    const auto mesh = meshgen::generateVolumeMesh(sphere, kBoxMn, kBoxMx, layered, rep);
    REQUIRE(rep.error.empty());
    CHECK(mesh.nonManifoldFaces() == 0);
    for (std::size_t c = 0; c < mesh.nCells(); ++c) CHECK(mesh.cellVolume(c) > 0.0);
    // Slicing partitions the cut cells: same fluid volume, more cells.
    CHECK(mesh.nCells() > m0.nCells());
    CHECK(rep.fluidVolume == doctest::Approx(plain.fluidVolume).epsilon(1e-9));
    CHECK(std::abs(rep.fluidVolume + sphereVol - 64.0) < 2.0);
}

TEST_CASE("meshgen.prism_front.delaunay_recovery") {
    using namespace meshgen;
    const auto sphere = fixtures::icosphere(1.0, 2);
    BoundaryLayerSettings bs;
    bs.nLayers = 2;
    bs.totalThickness = 0.2;
    BoundaryLayerReport brep;
    const auto block = buildBoundaryLayers(sphere, bs, brep);
    REQUIRE(brep.error.empty());
    REQUIRE(!block.front.tris.empty());

    // Points: the front vertices first (so its ids are the point ids), then
    // the box boundary sampled coarsely.
    std::vector<std::array<double, 3>> pts = block.front.verts;
    for (int axis = 0; axis < 3; ++axis)
        for (int side = 0; side < 2; ++side)
            for (int i = 0; i <= 4; ++i)
                for (int j = 0; j <= 4; ++j) {
                    std::array<double, 3> p{};
                    p[static_cast<std::size_t>(axis)] = side ? 2.0 : -2.0;
                    p[static_cast<std::size_t>((axis + 1) % 3)] = -2.0 + i;
                    p[static_cast<std::size_t>((axis + 2) % 3)] = -2.0 + j;
                    pts.push_back(p);
                }
    const auto dela = delaunay3d(pts);
    REQUIRE(dela.ok);

    const SurfaceClassifier solid(sphere);
    const SurfaceClassifier shell(block.front);
    std::map<std::array<std::uint32_t, 3>, int> keptFaces;
    std::size_t kept = 0;
    for (const auto& t : dela.tets) {
        std::array<double, 3> c{0.0, 0.0, 0.0};
        for (const auto v : t.v)
            for (int d = 0; d < 3; ++d) c[static_cast<std::size_t>(d)] += pts[v][static_cast<std::size_t>(d)] / 4.0;
        if (solid.inside(c)) continue;
        if (shell.inside(c)) continue; // prism shell
        ++kept;
        for (int f = 0; f < 4; ++f) {
            std::array<std::uint32_t, 3> key{};
            int k = 0;
            for (int j = 0; j < 4; ++j)
                if (j != f) key[static_cast<std::size_t>(k++)] = t.v[static_cast<std::size_t>(j)];
            std::sort(key.begin(), key.end());
            ++keptFaces[key];
        }
    }
    std::size_t recovered = 0;
    for (const auto& t : block.front.tris) {
        std::array<std::uint32_t, 3> key = t;
        std::sort(key.begin(), key.end());
        if (keptFaces.count(key)) ++recovered;
    }
    std::printf("[FRONT] tris=%zu recovered=%zu keptTets=%zu\n", block.front.tris.size(),
                recovered, kept);
    CHECK(kept > 0);
    CHECK(recovered == block.front.tris.size());
}

TEST_CASE("meshgen.prism_volume.sphere_prisms_plus_fill") {
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false; // into the fluid
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    const double sphereVol = 4.0 / 3.0 * 3.14159265358979323846;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - sphereVol).epsilon(0.05));
}

TEST_CASE("meshgen.prism_volume.sliver_wall_recovers_with_steiner") {
    auto sph = meshgen::fixtures::icosphere(1.0, 2);
    // Nudge verts[0] to within ~0.05 of its nearest neighbour: one short
    // edge -> sliver wall triangles around it. (verts[1] is NOT a neighbour
    // in this fixture -- the two are original icosahedron corners a whole
    // subdivided edge apart -- so find the actual nearest vertex instead
    // of teleporting verts[0] across the sphere.)
    std::size_t nb = 1;
    double bestD2 = 1e300;
    for (std::size_t i = 1; i < sph.verts.size(); ++i) {
        double d2 = 0.0;
        for (int d = 0; d < 3; ++d) { const double e = sph.verts[0][d] - sph.verts[i][d]; d2 += e * e; }
        if (d2 < bestD2) { bestD2 = d2; nb = i; }
    }
    sph.verts[0] = sph.verts[nb];
    sph.verts[0][0] += 0.05;
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 3; s.layers.expansionRatio = 1.2;
    s.layers.firstLayerThickness = 0.01;
    s.hMax = 1.0; s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(sph, {-2,-2,-2}, {2,2,2}, s, rep);
    INFO(rep.error); REQUIRE(rep.error.empty());
    CHECK(rep.layers == 3);
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    for (std::size_t c = 0; c < mesh.nCells(); ++c) CHECK(mesh.cellVolume(c) > 0.0);
    const double sphereVol = 4.0/3.0*3.14159265358979323846;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - sphereVol).epsilon(0.05));
}



TEST_CASE("meshgen.prism_volume.cylinder_prisms_plus_fill") {
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false; // into the fluid
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.prismCells > 0);
    CHECK(rep.tetCells > 0);
    CHECK(rep.nonManifoldFaces == 0);
    // Every prism-top triangle is recovered as a fill face: the two parts
    // share exact faces.
    CHECK(rep.frontRecovered == rep.frontTriangles);
    // Box minus solid: the prisms and the fill together cover the fluid.
    const double cylVol = 3.14159265358979323846 * 2.0;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - cylVol).epsilon(0.03));
}

TEST_CASE("meshgen.prism_volume.torus_prisms_plus_fill") {
    const auto tor = meshgen::fixtures::torus(1.0, 0.3, 16, 8);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false; // into the fluid
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(tor, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.prismCells > 0);
    CHECK(rep.tetCells > 0);
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    const double pi = 3.14159265358979323846;
    const double torVol = 2.0 * pi * pi * 1.0 * 0.3 * 0.3;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - torVol).epsilon(0.03));
}

TEST_CASE("meshgen.prism_volume.size_field_drives_the_fill") {
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false; // into the fluid
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};

    // Build the prism block once to know the boundary point count.
    meshgen::BoundaryLayerReport brep;
    const auto block = meshgen::buildBoundaryLayers(cyl, s.layers, brep);
    REQUIRE(brep.error.empty());
    const std::size_t frontVerts = block.front.verts.size();
    const std::size_t boxBoundary = 5 * 5 * 5 - 3 * 3 * 3; // hMax=1 over the 4^3 box

    meshgen::SizeFieldLimits fine;
    fine.hMin = 0.4;
    const meshgen::SizeField fineField(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, fine);
    s.sizeField = &fineField;
    meshgen::PrismVolumeReport rFine;
    const auto mFine = meshgen::generatePrismVolumeMesh(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rFine);
    INFO(rFine.error);
    REQUIRE(rFine.error.empty());
    CHECK(rFine.frontRecovered == rFine.frontTriangles);
    CHECK(rFine.points > frontVerts + boxBoundary);

    // Coarser field -> fewer cells.
    meshgen::SizeFieldLimits coarse;
    coarse.hMin = 1.0;
    const meshgen::SizeField coarseField(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, coarse);
    s.sizeField = &coarseField;
    meshgen::PrismVolumeReport rCoarse;
    const auto mCoarse = meshgen::generatePrismVolumeMesh(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rCoarse);
    INFO(rCoarse.error);
    REQUIRE(rCoarse.error.empty());
    CHECK(rFine.tetCells > rCoarse.tetCells);
}

TEST_CASE("meshgen.prism_volume.layers_extrude_into_the_fluid_by_default") {
    // The driver's prisms sit between the wall and the fill, so they always
    // extrude into the fluid whatever BoundaryLayerSettings::extrudeInward
    // says (its own default is into the solid).
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2; // extrudeInward left at its default
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    const double sphereVol = 4.0 / 3.0 * 3.14159265358979323846;
    // Tight enough to catch prisms extruded into the solid instead of the
    // fluid (measured 61.95 with the default extrudeInward=true, 59.95 fixed).
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - sphereVol).epsilon(0.01));
}

TEST_CASE("meshgen.prism_volume.solid_outside_the_box_is_refused") {
    // The box is the fluid domain: a solid poking out of it would leave
    // prisms beyond the box with no fill to pair with (an overlapping,
    // open mesh), so it must be refused, not meshed.
    auto shifted = meshgen::fixtures::icosphere(1.0, 2);
    for (auto& p : shifted.verts) p[0] += 1.8;
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(shifted, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    CHECK(mesh.nCells() == 0);
    CHECK(rep.error.find("outside the background box") != std::string::npos);
}

TEST_CASE("meshgen.prism_volume.coarse_far_field_still_recovers") {
    // A very coarse far-field spacing used to leave the symmetric torus front
    // unrecoverable (only the box corners around it). The fill now grades
    // smoothly away from the front, so the front recovers exactly.
    const auto tor = meshgen::fixtures::torus(1.0, 0.3, 16, 8);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 4.0; // only the box corners around the front
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(tor, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.nonManifoldFaces == 0);
    const double pi = 3.14159265358979323846;
    const double torVol = 2.0 * pi * pi * 1.0 * 0.3 * 0.3;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - torVol).epsilon(0.05));
}

TEST_CASE("meshgen.prism_volume.assembled_mesh_validation") {
    using namespace meshgen;
    // Two tets sharing one face: manifold, positive volumes.
    {
        const fvm::Mesh<3> m({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                              {0.2, 0.2, -1.0}},
                             {{0, 2, 1, 3}, {0, 1, 2, 4}});
        CHECK(validatePrismVolumeMesh(m).empty());
    }
    // Three tets sharing one face: non-manifold.
    {
        const fvm::Mesh<3> m({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0},
                              {0.2, 0.2, -1.0}, {0.3, 0.1, 1.2}},
                             {{0, 2, 1, 3}, {0, 1, 2, 4}, {0, 2, 1, 5}});
        const std::string err = validatePrismVolumeMesh(m);
        CHECK(!err.empty());
        CHECK(err.find("non-manifold") != std::string::npos);
    }
    // A flat tet: zero volume.
    {
        const fvm::Mesh<3> m({{0.0, 0.0, 0.0}, {1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {1.0, 1.0, 0.0}},
                             {{0, 1, 2, 3}});
        const std::string err = validatePrismVolumeMesh(m);
        CHECK(!err.empty());
        CHECK(err.find("volume") != std::string::npos);
    }
}

TEST_CASE("meshgen.prism_volume.too_thin_wall_clamps_the_first_layer") {
    // A body too small for the requested stack: the requested first layer is
    // clamped to the room that exists (and reported), prisms are still built -
    // the block is not dropped and the stack is not silently rescaled.
    const auto sph = meshgen::fixtures::icosphere(0.05, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 3;
    s.layers.expansionRatio = 1.2;
    s.layers.totalThickness = 0.4;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    // The request is reported, and the first layer is what fits, not a
    // rescaled fraction of the request.
    CHECK(rep.firstLayerRequested == doctest::Approx(0.4 / (1.0 + 1.2 + 1.44)));
    CHECK(rep.firstLayer > 0.0);
    CHECK(rep.firstLayer < rep.firstLayerRequested);
    CHECK(rep.layersRequested == 3);
    CHECK(rep.prismCells > 0);
    CHECK(rep.tetCells > 0);
    CHECK(rep.nonManifoldFaces == 0);
    const double sphVol = 4.0 / 3.0 * 3.14159265358979323846 * 0.05 * 0.05 * 0.05;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - sphVol).epsilon(0.05));
}

TEST_CASE("meshgen.prism_volume.far_field_stays_graded") {
    // Service-like sizing: a small body in a large auto domain, a size field
    // whose far spacing dwarfs the front edges. The fill must grade smoothly
    // away from the front instead of fanning needle tets to the box corners.
    const auto sph = meshgen::fixtures::icosphere(1.73, 2);
    meshgen::SizeFieldLimits lim;
    lim.hMin = 1.0;
    lim.hMax = 100.0;
    const std::array<double, 3> mn{-12.11, -12.11, -12.11};
    const std::array<double, 3> mx{22.51, 12.11, 12.11};
    const meshgen::SizeField field(sph, mn, mx, lim);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 3;
    s.layers.expansionRatio = 1.2;
    s.layers.totalThickness = 0.4;
    s.hMax = 0.25 * (mx[0] - mn[0]);
    s.sizeField = &field;
    s.seed = {mn[0] + 0.1, mn[1] + 0.1, mn[2] + 0.1};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(sph, mn, mx, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.nonManifoldFaces == 0);
    double worstAspect = 0.0;
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        const auto& vs = mesh.cellVertices(c);
        if (vs.size() != 4) continue;
        double lo = 1e300, hi = 0.0;
        for (std::size_t i = 0; i < 4; ++i)
            for (std::size_t j = i + 1; j < 4; ++j) {
                double d2 = 0.0;
                for (int k = 0; k < 3; ++k) {
                    const double d = mesh.vertices()[vs[i]][k] - mesh.vertices()[vs[j]][k];
                    d2 += d * d;
                }
                lo = std::min(lo, std::sqrt(d2));
                hi = std::max(hi, std::sqrt(d2));
            }
        worstAspect = std::max(worstAspect, hi / std::max(lo, 1e-300));
    }
    INFO("worst tet aspect = " << worstAspect);
    CHECK(worstAspect < 100.0);
}

TEST_CASE("meshgen.prism_volume.invalid_wall_is_refused") {
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};

    SUBCASE("inverted closed wall") {
        // Normals pointing into the solid would extrude the prisms inward.
        auto inv = meshgen::fixtures::icosphere(1.0, 1);
        for (auto& t : inv.tris) std::swap(t[1], t[2]);
        meshgen::PrismVolumeReport rep;
        const auto mesh = meshgen::generatePrismVolumeMesh(inv, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
        CHECK(mesh.nCells() == 0);
        CHECK(rep.error.find("orientation") != std::string::npos);
    }
    SUBCASE("non-finite coordinate") {
        auto nan = meshgen::fixtures::icosphere(1.0, 1);
        nan.verts[3][1] = std::nan("");
        meshgen::PrismVolumeReport rep;
        const auto mesh = meshgen::generatePrismVolumeMesh(nan, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
        CHECK(mesh.nCells() == 0);
        CHECK(rep.error.find("finite") != std::string::npos);
    }
    SUBCASE("open wall") {
        meshgen::SurfaceMesh one;
        one.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        one.tris = {{0, 1, 2}};
        meshgen::PrismVolumeReport rep;
        const auto mesh = meshgen::generatePrismVolumeMesh(one, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
        CHECK(mesh.nCells() == 0);
        CHECK(rep.error.find("watertight") != std::string::npos);
    }
    SUBCASE("refused mesh leaves no volume in the report") {
        meshgen::SurfaceMesh one;
        one.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
        one.tris = {{0, 1, 2}};
        meshgen::PrismVolumeReport rep;
        auto inv = meshgen::fixtures::icosphere(1.0, 1);
        for (auto& t : inv.tris) std::swap(t[1], t[2]);
        const auto mesh = meshgen::generatePrismVolumeMesh(inv, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
        CHECK(mesh.nCells() == 0);
        REQUIRE_FALSE(rep.error.empty());
        CHECK(rep.fluidVolume == 0.0);
        CHECK(rep.tetCells == 0);
        CHECK(rep.prismCells == 0);
    }
}

TEST_CASE("meshgen.prism_volume.no_layers_fills_the_whole_domain") {
    // Prisms off: the wall itself is the constrained surface and the fill
    // covers the whole fluid domain.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 2.0, 16);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 0;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(cyl, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.prismCells == 0);
    CHECK(rep.tetCells > 0);
    CHECK(rep.frontTriangles == cyl.tris.size());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.nonManifoldFaces == 0);
    // Without prisms the wall faces weld at their jittered Delaunay
    // positions; they must still be labelled "wall", never "stray".
    // (No wall-size equality here: the fixture's top cap is coplanar with
    // the box top, so those faces label as a box surface instead.)
    const auto& groups = mesh.boundaryGroups();
    CHECK(groups.count("stray") == 0);
    CHECK(groups.count("wall") == 1);
    const double cylVol = 3.14159265358979323846 * 2.0;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - cylVol).epsilon(0.03));
}

TEST_CASE("meshgen.prism_volume.no_prism_errors_do_not_say_prism_volume") {
    // With prisms off the fill is a plain volume fill over the wall, so its
    // failures must not be reported as "prism volume:" errors.
    meshgen::SurfaceMesh one;
    one.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    one.tris = {{0, 1, 2}};
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(one, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    CHECK(mesh.nCells() == 0);
    CHECK(rep.error.find("watertight") != std::string::npos);
    CHECK(rep.error.find("prism volume:") == std::string::npos);
    CHECK(rep.error.find("volume fill (no prisms):") == 0);
}

TEST_CASE("meshgen.prism_volume.cavity_is_not_meshed_as_fluid") {
    // Two nested spheres as a closed solid shell with a sealed cavity: the
    // inner wall normal points into the cavity (away from the solid shell).
    const auto outer = meshgen::fixtures::icosphere(1.5, 2);
    auto inner = meshgen::fixtures::icosphere(1.2, 2);
    for (auto& t : inner.tris) std::swap(t[1], t[2]);
    meshgen::SurfaceMesh surf = outer;
    const auto off = static_cast<std::uint32_t>(surf.verts.size());
    surf.verts.insert(surf.verts.end(), inner.verts.begin(), inner.verts.end());
    for (auto t : inner.tris) surf.tris.push_back({t[0] + off, t[1] + off, t[2] + off});

    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 1;
    s.layers.totalThickness = 0.05;
    s.layers.extrudeInward = false; // into the fluid
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(surf, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    // The cavity wall's prism layer is disconnected from the seeded fluid
    // region, so only the outer wall's prisms belong to the fluid mesh.
    CHECK(rep.prismCells == outer.tris.size());
    const double pi = 3.14159265358979323846;
    const double outerVol = 4.0 / 3.0 * pi * 1.5 * 1.5 * 1.5;
    CHECK(rep.fluidVolume == doctest::Approx(64.0 - outerVol).epsilon(0.05));
}

} // namespace meshgen














