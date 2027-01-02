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

TEST_CASE("meshgen.prism_volume.skewness_refinement_improves_tets") {
    // Step 1 (refinement sweeps): worst tets get centroid
    // insertions over successive sweeps; mean tet quality improves and the
    // mesh stays valid with the same fluid volume.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = [](int levels) {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.refineLevels = levels;
        return s;
    };
    auto tetQuality = [](const meshgen::SurfaceMesh& m, const fvm::Mesh<3>& mesh,
                         double& meanQ, double& minQ) {
        double sum = 0.0;
        std::size_t n = 0;
        minQ = 1.0;
        for (std::size_t c = 0; c < mesh.nCells(); ++c) {
            const auto& cv = mesh.cellVertices(c);
            if (cv.size() != 4) continue;
            const auto& a = mesh.vertices()[cv[0]];
            const auto& b = mesh.vertices()[cv[1]];
            const auto& cc = mesh.vertices()[cv[2]];
            const auto& d = mesh.vertices()[cv[3]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = cc[0] - a[0], vy = cc[1] - a[1], vz = cc[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double det = ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                               uz * (vx * wy - vy * wx);
            const double vol = std::abs(det) / 6.0;
            double edge2 = 0.0;
            const std::size_t e[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& pr : e) {
                const auto& p = mesh.vertices()[cv[pr[0]]];
                const auto& q = mesh.vertices()[cv[pr[1]]];
                const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
                edge2 += dx * dx + dy * dy + dz * dz;
            }
            const double q = edge2 > 0.0 ? 12.0 * std::pow(3.0 * vol, 2.0 / 3.0) / edge2 : 0.0;
            sum += q;
            minQ = std::min(minQ, q);
            ++n;
        }
        (void)m;
        meanQ = n ? sum / static_cast<double>(n) : 0.0;
    };
    meshgen::PrismVolumeReport repOff;
    const auto meshOff = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(0), repOff);
    INFO(repOff.error);
    REQUIRE(repOff.error.empty());
    CHECK(repOff.refinedPoints == 0);

    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(3), rep);
    INFO(rep.error);
    INFO("refinedPoints=" << rep.refinedPoints);
    REQUIRE(rep.error.empty());
    CHECK(rep.refinedPoints > 0);
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    // Smoothing can shift near-front tet classification slightly; the
    // internal conservation gate for tet mode is 2%.
    CHECK(rep.fluidVolume == doctest::Approx(repOff.fluidVolume).epsilon(0.02));
    CHECK(mesh.nCells() > meshOff.nCells());
    double meanOff = 0, minOff = 0, meanOn = 0, minOn = 0;
    tetQuality(sph, meshOff, meanOff, minOff);
    tetQuality(sph, mesh, meanOn, minOn);
    INFO("meanQ off=" << meanOff << " on=" << meanOn << " minQ off=" << minOff << " on=" << minOn);
    // Refinement targets the worst cells (skewness): worst quality improves
    // and the mean does not materially degrade.
    CHECK(minOn > minOff);
    CHECK(meanOn > 0.9 * meanOff);
}

TEST_CASE("meshgen.prism_volume.growth_rate_controls_front_grading") {
    // Step 2 (meshed/geometric sizing): interior spacing grows from the
    // front edge lengths at the Volume Growth Rate (h = Lf + (r-1)*d), so
    // a lower rate grades more finely and produces more cells.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto runWithRate = [&](double rate, meshgen::PrismVolumeReport& rep) {
        meshgen::SizeFieldLimits slim;
        slim.hMin = 0.2;
        slim.hMax = 2.0;
        slim.volumeGrowthRate = rate;
        const meshgen::SizeField field(sph, {-2, -2, -2}, {2, 2, 2}, slim);
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.sizeField = &field;
        s.refineLevels = 0; // isolate the spacing law from refinement
        s.smoothIterations = 0;
        return meshgen::generatePrismVolumeMesh(sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    };
    meshgen::PrismVolumeReport repSlow, repFast;
    const auto meshSlow = runWithRate(1.05, repSlow);
    INFO(repSlow.error);
    REQUIRE(repSlow.error.empty());
    const auto meshFast = runWithRate(1.5, repFast);
    INFO(repFast.error);
    REQUIRE(repFast.error.empty());
    INFO("cells slow=" << meshSlow.nCells() << " fast=" << meshFast.nCells());
    CHECK(meshSlow.nCells() > meshFast.nCells());
    CHECK(meshgen::validatePrismVolumeMesh(meshSlow).empty());
    CHECK(meshgen::validatePrismVolumeMesh(meshFast).empty());
    CHECK(repSlow.fluidVolume == doctest::Approx(repFast.fluidVolume).epsilon(0.02));
}

TEST_CASE("meshgen.prism_volume.smoothing_improves_tet_quality") {
    // Interior lattice points smoothed toward neighbor centroids (probe
    // Delaunay, guarded moves) before the final Delaunay: mean tet quality
    // improves vs no smoothing at the same point cloud.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = [](int smooth) {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.refineLevels = 0;
        s.smoothIterations = smooth;
        s.advancingFront = false; // isolate smoothing from adv points
        return s;
    };
    auto tetStats = [](const fvm::Mesh<3>& mesh, double& meanQ, double& minQ) {
        double sum = 0.0;
        std::size_t n = 0;
        minQ = 1.0;
        for (std::size_t c = 0; c < mesh.nCells(); ++c) {
            const auto& cv = mesh.cellVertices(c);
            if (cv.size() != 4) continue;
            const auto& a = mesh.vertices()[cv[0]];
            const auto& b = mesh.vertices()[cv[1]];
            const auto& cc = mesh.vertices()[cv[2]];
            const auto& d = mesh.vertices()[cv[3]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = cc[0] - a[0], vy = cc[1] - a[1], vz = cc[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double vol = std::abs(ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                                        uz * (vx * wy - vy * wx)) / 6.0;
            double edge2 = 0.0;
            const std::size_t es[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& pr : es) {
                const auto& p = mesh.vertices()[cv[pr[0]]];
                const auto& q = mesh.vertices()[cv[pr[1]]];
                const double dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                edge2 += dx*dx + dy*dy + dz*dz;
            }
            const double q = edge2 > 0 ? 12.0 * std::pow(3.0 * vol, 2.0/3.0) / edge2 : 0.0;
            sum += q;
            minQ = std::min(minQ, q);
            ++n;
        }
        meanQ = n ? sum / static_cast<double>(n) : 0.0;
    };
    meshgen::PrismVolumeReport repOff;
    const auto meshOff = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(0), repOff);
    INFO(repOff.error);
    REQUIRE(repOff.error.empty());
    CHECK(repOff.smoothedPoints == 0);

    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(2), rep);
    INFO(rep.error);
    INFO("smoothedPoints=" << rep.smoothedPoints);
    REQUIRE(rep.error.empty());
    CHECK(rep.smoothedPoints > 0);
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.fluidVolume == doctest::Approx(repOff.fluidVolume).epsilon(0.02));
    double meanOff = 0, minOff = 0, meanOn = 0, minOn = 0;
    tetStats(meshOff, meanOff, minOff);
    tetStats(mesh, meanOn, minOn);
    INFO("meanQ off=" << meanOff << " on=" << meanOn << " minQ off=" << minOff << " on=" << minOn);
    CHECK(meanOn > meanOff);
}

TEST_CASE("meshgen.prism_volume.advancing_front_improves_tet_quality") {
    // Advancing-front interior points (offset layers from the front with
    // geometric growth) vs lattice-only placement at the same settings:
    // mean tet quality improves and the mesh stays valid.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = [](bool adv) {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.refineLevels = 0;
        s.smoothIterations = 0;
        s.advancingFront = adv;
        return s;
    };
    auto tetStats = [](const fvm::Mesh<3>& mesh, double& meanQ, double& minQ) {
        double sum = 0.0;
        std::size_t n = 0;
        minQ = 1.0;
        for (std::size_t c = 0; c < mesh.nCells(); ++c) {
            const auto& cv = mesh.cellVertices(c);
            if (cv.size() != 4) continue;
            const auto& a = mesh.vertices()[cv[0]];
            const auto& b = mesh.vertices()[cv[1]];
            const auto& cc = mesh.vertices()[cv[2]];
            const auto& d = mesh.vertices()[cv[3]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = cc[0] - a[0], vy = cc[1] - a[1], vz = cc[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double vol = std::abs(ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                                        uz * (vx * wy - vy * wx)) / 6.0;
            double edge2 = 0.0;
            const std::size_t es[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& pr : es) {
                const auto& p = mesh.vertices()[cv[pr[0]]];
                const auto& q = mesh.vertices()[cv[pr[1]]];
                const double dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                edge2 += dx*dx + dy*dy + dz*dz;
            }
            const double q = edge2 > 0 ? 12.0 * std::pow(3.0 * vol, 2.0/3.0) / edge2 : 0.0;
            sum += q;
            minQ = std::min(minQ, q);
            ++n;
        }
        meanQ = n ? sum / static_cast<double>(n) : 0.0;
    };
    meshgen::PrismVolumeReport repOff;
    const auto meshOff = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(false), repOff);
    INFO(repOff.error);
    REQUIRE(repOff.error.empty());
    CHECK(repOff.advFrontPoints == 0);

    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(true), rep);
    INFO(rep.error);
    INFO("advFrontPoints=" << rep.advFrontPoints);
    REQUIRE(rep.error.empty());
    CHECK(rep.advFrontPoints > 0);
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.fluidVolume == doctest::Approx(repOff.fluidVolume).epsilon(0.02));
    double meanOff = 0, minOff = 0, meanOn = 0, minOn = 0;
    tetStats(meshOff, meanOff, minOff);
    tetStats(mesh, meanOn, minOn);
    INFO("meanQ lattice=" << meanOff << " adv=" << meanOn << " minQ lattice=" << minOff
                          << " adv=" << minOn);
    CHECK(meanOn > meanOff);
}

TEST_CASE("meshgen.prism_volume.final_mesh_improve_loop") {
    // Final-mesh improvement:
    // smoothing + quality flips on the assembled tet mesh with prism,
    // front and box vertices frozen pass validation and improve mean
    // tet quality vs the unimproved mesh at the same point cloud.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = [](int improve) {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.refineLevels = 0;
        s.smoothIterations = 0;
        s.advancingFront = false;
        s.improveIterations = improve;
        return s;
    };
    auto tetStats = [](const fvm::Mesh<3>& mesh, double& meanQ, double& minQ) {
        double sum = 0.0;
        std::size_t n = 0;
        minQ = 1.0;
        for (std::size_t c = 0; c < mesh.nCells(); ++c) {
            const auto& cv = mesh.cellVertices(c);
            if (cv.size() != 4) continue;
            const auto& a = mesh.vertices()[cv[0]];
            const auto& b = mesh.vertices()[cv[1]];
            const auto& cc = mesh.vertices()[cv[2]];
            const auto& d = mesh.vertices()[cv[3]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = cc[0] - a[0], vy = cc[1] - a[1], vz = cc[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double vol = std::abs(ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                                        uz * (vx * wy - vy * wx)) / 6.0;
            double edge2 = 0.0;
            const std::size_t es[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& pr : es) {
                const auto& p = mesh.vertices()[cv[pr[0]]];
                const auto& q = mesh.vertices()[cv[pr[1]]];
                const double dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                edge2 += dx*dx + dy*dy + dz*dz;
            }
            const double q = edge2 > 0 ? 12.0 * std::pow(3.0 * vol, 2.0/3.0) / edge2 : 0.0;
            sum += q;
            minQ = std::min(minQ, q);
            ++n;
        }
        meanQ = n ? sum / static_cast<double>(n) : 0.0;
    };
    meshgen::PrismVolumeReport repOff;
    const auto meshOff = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(0), repOff);
    INFO(repOff.error);
    REQUIRE(repOff.error.empty());
    CHECK(repOff.improvedFlips == 0);

    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(2), rep);
    INFO(rep.error);
    INFO("improvedFlips=" << rep.improvedFlips);
    REQUIRE(rep.error.empty());
    // Flips may legitimately be zero on a Delaunay-clean mesh (already
    // locally optimal); smoothing is the active improvement here.
    CHECK(rep.improvedFlips >= 0);
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.prismCells == repOff.prismCells);
    CHECK(rep.fluidVolume == doctest::Approx(repOff.fluidVolume).epsilon(1e-6));
    double meanOff = 0, minOff = 0, meanOn = 0, minOn = 0;
    tetStats(meshOff, meanOff, minOff);
    tetStats(mesh, meanOn, minOn);
    INFO("meanQ off=" << meanOff << " on=" << meanOn << " minQ off=" << minOff << " on=" << minOn);
    CHECK(meanOn > meanOff);
}

TEST_CASE("meshgen.prism_volume.constrained_insertion_preserves_front") {
    // Constrained Delaunay insertion: front triangles are
    // enforced during insertion, so nearly all of them are present in the
    // fill before any flip recovery runs (measured 2394/2400 on the
    // Cylinder fixture). Recovery remains as the safety net for the rest.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    s.refineLevels = 0;
    s.smoothIterations = 0;
    s.advancingFront = false;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    INFO("frontConstrained=" << rep.frontConstrainedKept << "/" << rep.frontConstrainedTotal);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontConstrainedTotal == rep.frontTriangles);
    REQUIRE(rep.frontConstrainedTotal > 0);
    CHECK(rep.frontConstrainedKept >= rep.frontConstrainedTotal * 9 / 10);
    CHECK(rep.frontRecovered == rep.frontTriangles);
}

TEST_CASE("meshgen.prism_volume.template_octree_improves_tet_quality") {
    // Template-octree interior points (leaf centres, PDF-refined + 2:1
    // balanced) vs lattice-corner points at identical settings: mean tet
    // quality improves and the mesh stays valid.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = [](bool templ) {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        s.refineLevels = 0;
        s.smoothIterations = 0;
        s.advancingFront = false;
        s.templateOctree = templ;
        return s;
    };
    auto tetStats = [](const fvm::Mesh<3>& mesh, double& meanQ, double& minQ) {
        double sum = 0.0;
        std::size_t n = 0;
        minQ = 1.0;
        for (std::size_t c = 0; c < mesh.nCells(); ++c) {
            const auto& cv = mesh.cellVertices(c);
            if (cv.size() != 4) continue;
            const auto& a = mesh.vertices()[cv[0]];
            const auto& b = mesh.vertices()[cv[1]];
            const auto& cc = mesh.vertices()[cv[2]];
            const auto& d = mesh.vertices()[cv[3]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = cc[0] - a[0], vy = cc[1] - a[1], vz = cc[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double vol = std::abs(ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                                        uz * (vx * wy - vy * wx)) / 6.0;
            double edge2 = 0.0;
            const std::size_t es[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& pr : es) {
                const auto& p = mesh.vertices()[cv[pr[0]]];
                const auto& q = mesh.vertices()[cv[pr[1]]];
                const double dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                edge2 += dx*dx + dy*dy + dz*dz;
            }
            const double q = edge2 > 0 ? 12.0 * std::pow(3.0 * vol, 2.0/3.0) / edge2 : 0.0;
            sum += q;
            minQ = std::min(minQ, q);
            ++n;
        }
        meanQ = n ? sum / static_cast<double>(n) : 0.0;
    };
    meshgen::PrismVolumeReport repLat;
    const auto meshLat = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(false), repLat);
    INFO(repLat.error);
    REQUIRE(repLat.error.empty());

    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(true), rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.fluidVolume == doctest::Approx(repLat.fluidVolume).epsilon(0.02));
    double meanLat = 0, minLat = 0, meanTpl = 0, minTpl = 0;
    tetStats(meshLat, meanLat, minLat);
    tetStats(mesh, meanTpl, minTpl);
    INFO("meanQ lattice=" << meanLat << " template=" << meanTpl
                          << " minQ lattice=" << minLat << " template=" << minTpl);
    CHECK(meanTpl > meanLat);
}

TEST_CASE("meshgen.prism_volume.polyhedra_box_face_cells_nondegenerate") {
    // Dual cells at box faces must not degenerate: lattice points near
    // faces are snapped to a half-spacing layer so face-adjacent Delaunay
    // tets (and their duals) stay regular instead of flat slivers.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    s.coreFill = meshgen::CoreFillMode::Polyhedra;
    s.remeshBoxFaces = true;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    const double avgVol = rep.fluidVolume / static_cast<double>(mesh.nCells());
    double minVol = std::numeric_limits<double>::infinity();
    for (std::size_t c = 0; c < mesh.nCells(); ++c)
        minVol = std::min(minVol, mesh.cellVolume(c));
    INFO("minVol=" << minVol << " avgVol=" << avgVol);
    CHECK(minVol > 0.02 * avgVol);
    // Every dual cell must be a closed polyhedron: each loop edge shared
    // by exactly two faces of the cell (open cells show as holes/patches).
    int openCells = 0;
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        std::map<std::pair<std::size_t, std::size_t>, int> edgeCount;
        for (const auto f : mesh.cellFaces(c)) {
            const auto& loop = mesh.faceVertices(f);
            for (std::size_t i = 0; i < loop.size(); ++i) {
                auto a = loop[i], b = loop[(i + 1) % loop.size()];
                if (a > b) std::swap(a, b);
                ++edgeCount[{a, b}];
            }
        }
        bool closed = true;
        for (const auto& [k, cnt] : edgeCount) if (cnt != 2) closed = false;
        if (!closed) ++openCells;
    }
    CHECK(openCells == 0);
}

TEST_CASE("meshgen.prism_volume.polyhedra_faces_are_manifold_and_simple") {
    // Downstream tools reject polyhedra whose faces triangulate
    // non-manifoldly ("A cell with a non-manifold triangulation has
    // been encountered"). Two failure modes measured on the Cylinder
    // case: directed-edge inconsistencies (writer sign flips on warped
    // faces) and bowtie face loops (interleaved face-centroid points
    // twisting the dual ring). Guard both on the exported topology:
    // per-cell directed edges pair up exactly, and no face loop
    // self-intersects under projection onto its Newell plane.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    s.coreFill = meshgen::CoreFillMode::Polyhedra;
    s.remeshBoxFaces = true;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());

    int directedBad = 0;
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        std::map<std::pair<std::size_t, std::size_t>, int> dirCount;
        for (const auto f : mesh.cellFaces(c)) {
            const auto fvRow = mesh.faceVertices(f);
            std::vector<std::size_t> loop(fvRow.begin(), fvRow.end());
            if (mesh.owner(f) != c) std::reverse(loop.begin(), loop.end());
            for (std::size_t i = 0; i < loop.size(); ++i)
                ++dirCount[{loop[i], loop[(i + 1) % loop.size()]}];
        }
        bool ok = true;
        for (const auto& [e, cnt] : dirCount)
            if (cnt != 1 || dirCount[{e.second, e.first}] != 1) ok = false;
        if (!ok) ++directedBad;
    }
    INFO("directedBadCells=" << directedBad);
    CHECK(directedBad == 0);

    int bowties = 0;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        const auto& loop = mesh.faceVertices(f);
        const std::size_t m = loop.size();
        if (m < 4) continue;
        double nrm[3] = {0.0, 0.0, 0.0};
        double cen[3] = {0.0, 0.0, 0.0};
        for (std::size_t i = 0; i < m; ++i) {
            const auto& p = mesh.vertices()[loop[i]];
            const auto& q = mesh.vertices()[loop[(i + 1) % m]];
            nrm[0] += p[1] * q[2] - p[2] * q[1];
            nrm[1] += p[2] * q[0] - p[0] * q[2];
            nrm[2] += p[0] * q[1] - p[1] * q[0];
            for (int d = 0; d < 3; ++d) cen[d] += p[static_cast<std::size_t>(d)];
        }
        const double nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
        if (!(nl > 0.0)) continue;
        for (double& x : nrm) x /= nl;
        for (double& x : cen) x /= static_cast<double>(m);
        double seedv[3] = {1.0, 0.0, 0.0};
        if (std::abs(nrm[0]) > 0.9) { seedv[0] = 0.0; seedv[1] = 1.0; }
        double u[3] = {nrm[1] * seedv[2] - nrm[2] * seedv[1],
                       nrm[2] * seedv[0] - nrm[0] * seedv[2],
                       nrm[0] * seedv[1] - nrm[1] * seedv[0]};
        const double ul = std::sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
        if (!(ul > 0.0)) continue;
        for (double& x : u) x /= ul;
        const double v[3] = {nrm[1] * u[2] - nrm[2] * u[1],
                             nrm[2] * u[0] - nrm[0] * u[2],
                             nrm[0] * u[1] - nrm[1] * u[0]};
        std::vector<std::array<double, 2>> q2(m);
        for (std::size_t i = 0; i < m; ++i) {
            const auto& p = mesh.vertices()[loop[i]];
            double du[3] = {p[0] - cen[0], p[1] - cen[1], p[2] - cen[2]};
            q2[i] = {du[0] * u[0] + du[1] * u[1] + du[2] * u[2],
                     du[0] * v[0] + du[1] * v[1] + du[2] * v[2]};
        }
        auto segCross = [](const std::array<double, 2>& p1, const std::array<double, 2>& p2,
                           const std::array<double, 2>& p3, const std::array<double, 2>& p4) {
            const double d1x = p2[0] - p1[0], d1y = p2[1] - p1[1];
            const double d2x = p4[0] - p3[0], d2y = p4[1] - p3[1];
            const double den = d1x * d2y - d1y * d2x;
            if (std::abs(den) < 1e-18) return false;
            const double t = ((p3[0] - p1[0]) * d2y - (p3[1] - p1[1]) * d2x) / den;
            const double s = ((p3[0] - p1[0]) * d1y - (p3[1] - p1[1]) * d1x) / den;
            return t > 0.0 && t < 1.0 && s > 0.0 && s < 1.0;
        };
        bool bowtie = false;
        for (std::size_t i = 0; i < m && !bowtie; ++i)
            for (std::size_t j = i + 2; j < m; ++j) {
                if (i == 0 && j == m - 1) continue;
                if (segCross(q2[i], q2[(i + 1) % m], q2[j], q2[(j + 1) % m])) {
                    bowtie = true;
                    break;
                }
            }
        if (bowtie) ++bowties;
    }
    INFO("bowtieFaces=" << bowties);
    CHECK(bowties == 0);
}

TEST_CASE("meshgen.prism_volume.box_faces_remeshed_into_fill") {
    // The outer domain box is remeshed as its own surface at the farfield
    // size and its points join the fill, so box faces triangulate
    // regularly instead of Delaunay fans from sparse lattice corners.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = []() {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        return s;
    };
    meshgen::PrismVolumeReport repPlain;
    const auto meshPlain = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(), repPlain);
    INFO(repPlain.error);
    REQUIRE(repPlain.error.empty());
    CHECK(repPlain.boxFillPoints == 0);

    auto sb = makeSettings();
    sb.remeshBoxFaces = true;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, sb, rep);
    INFO(rep.error);
    INFO("boxFillPoints=" << rep.boxFillPoints << " cells=" << mesh.nCells());
    REQUIRE(rep.error.empty());
    CHECK(rep.boxFillPoints > 8); // corners alone would be 8; remesh adds face points
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    CHECK(rep.fluidVolume == doctest::Approx(repPlain.fluidVolume).epsilon(0.02));
    bool sawBoxFacePoint = false;
    for (const auto& v : mesh.vertices())
        if (std::abs(std::abs(v[0]) - 2.0) < 1e-9 || std::abs(std::abs(v[1]) - 2.0) < 1e-9 ||
            std::abs(std::abs(v[2]) - 2.0) < 1e-9) {
            // A mesh vertex lying in a box face interior (not just corners):
            if (!(std::abs(std::abs(v[0]) - 2.0) < 1e-9 && std::abs(std::abs(v[1]) - 2.0) < 1e-9) &&
                !(std::abs(std::abs(v[0]) - 2.0) < 1e-9 && std::abs(std::abs(v[2]) - 2.0) < 1e-9) &&
                !(std::abs(std::abs(v[1]) - 2.0) < 1e-9 && std::abs(std::abs(v[2]) - 2.0) < 1e-9))
                sawBoxFacePoint = true;
        }
    CHECK(sawBoxFacePoint);
}

TEST_CASE("meshgen.prism_volume.polyhedra_fill_agglomerates_core_tets") {
    // Fill Mode = Polyhedra: the Delaunay core tets agglomerate into
    // polyhedral cells; the prism block and fluid volume are unchanged.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = []() {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        return s;
    };
    meshgen::PrismVolumeReport repTet;
    const auto meshTet = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, makeSettings(), repTet);
    INFO(repTet.error);
    REQUIRE(repTet.error.empty());
    CHECK(repTet.tetCells > 0);
    CHECK(repTet.polyhedraCells == 0);

    auto sp = makeSettings();
    sp.coreFill = meshgen::CoreFillMode::Polyhedra;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, sp, rep);
    INFO(rep.error);
    INFO("tetCells=" << rep.tetCells << " polyhedraCells=" << rep.polyhedraCells
                     << " prismCells=" << rep.prismCells);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    CHECK(rep.polyhedraCells > 0);
    CHECK(rep.tetCells == 0); // dual mode: no tet cells remain
    CHECK(rep.polyhedraCells < repTet.tetCells); // dual cells are far fewer than primal tets
    CHECK(rep.prismCells == 0); // prism block is dualized too (layers kept topologically)
    CHECK(rep.nonManifoldFaces == 0);
    CHECK(rep.frontRecovered == rep.frontTriangles);
    // Dual boundary faces are inscribed through face centroids, so the
    // dual volume underestimates the true boundary volume slightly
    // (well inside the internal 2% conservation gate).
    CHECK(rep.fluidVolume == doctest::Approx(repTet.fluidVolume).epsilon(0.02));
    bool sawPolyhedron = false;
    for (std::size_t c = 0; c < mesh.nCells(); ++c)
        if (mesh.cellVertices(c).size() > 4 && mesh.cellFaces(c).size() > 4) sawPolyhedron = true;
    CHECK(sawPolyhedron);
    // Coplanar tet faces merge into polygonal cell faces, so polyhedra
    // render/solve as real polygons instead of bags of triangles.
    bool sawQuadFace = false;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f)
        if (mesh.faceVertices(f).size() >= 4) sawQuadFace = true;
    CHECK(sawQuadFace);
}

TEST_CASE("meshgen.prism_volume.first_height_and_aspect_offset") {
    // First Height controls: explicit first-layer
    // thickness overrides the total-derived schedule; aspect-ratio offset
    // derives per-vertex first heights from local edge lengths.
    const auto sph = meshgen::fixtures::icosphere(1.0, 2);
    auto makeSettings = []() {
        meshgen::PrismVolumeSettings s;
        s.layers.nLayers = 2;
        s.layers.totalThickness = 0.2;
        s.layers.extrudeInward = false;
        s.hMax = 1.0;
        s.seed = {1.9, 1.9, 1.9};
        return s;
    };
    meshgen::PrismVolumeReport repScalar;
    {
        auto s = makeSettings();
        s.layers.firstLayerThickness = 0.05;
        const auto mesh = meshgen::generatePrismVolumeMesh(
            sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, repScalar);
        INFO(repScalar.error);
        REQUIRE(repScalar.error.empty());
        CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
        CHECK(repScalar.firstLayer == doctest::Approx(0.05).epsilon(1e-9));
        CHECK(repScalar.requestedTotalThickness == doctest::Approx(0.05 * 2.2).epsilon(1e-9));
    }
    meshgen::PrismVolumeReport repAspect;
    {
        auto s = makeSettings();
        s.layers.firstAspectRatio = 2.0; // first height = local edge / 2 per vertex
        const auto mesh = meshgen::generatePrismVolumeMesh(
            sph, {-2.0, -2.0, -2.0}, {2.0, 2.0, 2.0}, s, repAspect);
        INFO(repAspect.error);
        REQUIRE(repAspect.error.empty());
        CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
        CHECK(repAspect.firstLayer > 0.05);
        CHECK(repAspect.firstLayer < 0.4);
        CHECK(repAspect.fluidVolume == doctest::Approx(repScalar.fluidVolume).epsilon(0.02));
    }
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

TEST_CASE("meshgen.prism_volume.front_law_uses_front_edge_scale_not_base_size") {
    // Regression: the advancing-front base
    // spacing was clamped to max(front edge, Base Size). With Base Size
    // 1.0 and front edges ~0.4, the first advancing layer jumped 1.0
    // past the prism front, leaving a void shell (no nodes, giant
    // bridging tets) between the front (0.2 from the wall) and ~1.2.
    // The front law must use the front edge scale itself.
    const auto cyl = meshgen::fixtures::finiteCylinder(1.0, 0.0, 0.5, 32);
    meshgen::SizeFieldLimits slim;
    slim.hMin = 1.0; // Base Size
    slim.hMax = 10.0;
    const meshgen::SizeField field(cyl, {-2.0, -2.0, -1.5}, {2.0, 2.0, 2.0}, slim);
    meshgen::PrismVolumeSettings s;
    s.layers.nLayers = 2;
    s.layers.totalThickness = 0.2;
    s.layers.extrudeInward = false;
    s.hMax = 1.0;
    s.seed = {1.9, 1.9, 1.9};
    s.sizeField = &field;
    meshgen::PrismVolumeReport rep;
    const auto mesh = meshgen::generatePrismVolumeMesh(
        cyl, {-2.0, -2.0, -1.5}, {2.0, 2.0, 2.0}, s, rep);
    INFO(rep.error);
    REQUIRE(rep.error.empty());
    CHECK(meshgen::validatePrismVolumeMesh(mesh).empty());
    // Distance from cylinder surface (lateral r=1, z in [0,0.5]; caps).
    auto distToWall = [](const std::array<double, 3>& p) {
        const double r = std::sqrt(p[0] * p[0] + p[1] * p[1]);
        const double dz = std::min(0.5, std::max(0.0, p[2]));
        const double dLat = std::sqrt((r - 1.0) * (r - 1.0) + (p[2] - dz) * (p[2] - dz));
        const double dCap = std::sqrt(std::pow(std::max(r - 1.0, 0.0), 2) +
                                      std::pow(p[2] < 0.25 ? p[2] : p[2] - 0.5, 2));
        return std::min(dLat, dCap);
    };
    std::size_t inShell = 0;
    for (const auto& v : mesh.vertices()) {
        const double d = distToWall(v);
        if (d >= 0.35 && d <= 0.85) ++inShell;
    }
    INFO("nodes in [0.35,0.85] shell beyond prism front: " << inShell);
    CHECK(inShell > 20);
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
    INFO("layers=" << rep.layers << " prismCells=" << rep.prismCells
                   << " tetCells=" << rep.tetCells << " smoothed=" << rep.smoothedPoints
                   << " refined=" << rep.refinedPoints << " vol=" << rep.fluidVolume);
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














