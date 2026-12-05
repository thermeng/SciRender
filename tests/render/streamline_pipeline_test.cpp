// Regression tests for the reimplemented streamline pipeline (plan §10):
// domain validation, parameter budgets, determinism, integrator semantics.
#include "render/streamlines/domain/FieldDomain.h"
#include "render/streamlines/domain/Sampling.h"
#include "render/streamlines/integrate/Integration.h"
#include "render/streamlines/geometry/GeometryBuilder.h"
#include "render/streamlines/StreamlineSet.h"
#include "core/mesh_loader.h"
#include "doctest/doctest.h"
#include "support/test_support.h"
#include <cstdio>
#include <atomic>
#include <cmath>
#include <limits>

#include <glm/geometric.hpp>

using namespace streamline;

namespace {
std::vector<glm::vec3> gridPositions(int nx, int ny, int nz, float step = 1.0f) {
    std::vector<glm::vec3> p;
    for (int k = 0; k < nz; ++k)
        for (int j = 0; j < ny; ++j)
            for (int i = 0; i < nx; ++i) p.emplace_back(i*step, j*step, k*step);
    return p;
}
std::vector<glm::vec3> uniformField(size_t n, glm::vec3 v) { return std::vector<glm::vec3>(n, v); }

const RenderMesh& referenceMeshForV2() {
    static RenderMesh mesh = [] {
        test_support::requireSample("STRUCTURED_GRID_block_four_fields_vectors_ascii.vtk");
        return loadMeshFile(test_support::samplePath("STRUCTURED_GRID_block_four_fields_vectors_ascii.vtk").string());
    }();
    return mesh;
}
}

TEST_SUITE("render") {

TEST_CASE("render.streamline_v2.domain_rejects_nan") {
    auto pos = gridPositions(2,2,2);
    auto val = uniformField(pos.size(), {1,0,0});
    pos[3].x = std::numeric_limits<float>::quiet_NaN();
    CHECK(FieldDomain::build(pos, val, StructuredDims{2,2,2}) == std::nullopt);
}

TEST_CASE("render.streamline_v2.domain_rejects_incoherent_grid") {
    auto pos = gridPositions(2,2,2);
    auto val = uniformField(pos.size(), {1,0,0});
    std::swap(pos[1], pos[6]); // break index->position coherence
    CHECK(FieldDomain::build(pos, val, StructuredDims{2,2,2}) == std::nullopt);
}

TEST_CASE("render.streamline_v2.domain_accepts_coherent_grid") {
    auto pos = gridPositions(3,3,3);
    auto val = uniformField(pos.size(), {0,1,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{3,3,3});
    REQUIRE(d.has_value());
    CHECK(d->axisX().size() == 3);
    CHECK(std::abs(d->bounds().extent - 2.0f) < 1e-5f);
}

TEST_CASE("render.streamline_v2.effective_steps_honours_both_caps") {
    IntegrationParameters p;
    p.stepSize = 0.1f; p.maxSteps = 10; p.maxPathLength = 100.0f;
    CHECK(p.effectiveMaxSteps(1.0f) == 10);          // maxSteps binds
    p.maxSteps = 5000; p.maxPathLength = 0.5f;
    CHECK(p.effectiveMaxSteps(1.0f) == 5);           // maxPathLength binds
}

TEST_CASE("render.streamline_v2.full_domain_tracing") {
    // No user caps: step comes from mesh spacing, length is unbounded, and a
    // uniform field carries a seed across the whole domain.
    auto pos = gridPositions(8, 8, 8);
    auto val = uniformField(pos.size(), {1, 0, 0});
    auto d = FieldDomain::build(pos, val, StructuredDims{8, 8, 8});
    REQUIRE(d.has_value());
    auto p = fullDomainParameters(*d);
    CHECK(p.stepSize > 0.0f);
    CHECK(p.stepSize <= d->bounds().extent);
    CHECK(p.maxPathLength == 0.0f);
    CHECK(p.maxSteps > 8);
    REQUIRE(validateParameters(p, *d).has_value());

    p.seed.count = 1;
    p.direction = Direction::Both;
    std::atomic<bool> cancel{false};
    auto data = integrateAll(*d, p, cancel);
    REQUIRE(!data.paths.empty());
    CHECK(data.paths.front().totalLength > 0.8f * d->bounds().extent);
}

TEST_CASE("render.streamline_v2.validate_rejects_bad_params") {
    auto pos = gridPositions(2,2,2);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{2,2,2});
    REQUIRE(d.has_value());
    IntegrationParameters p; p.stepSize = -1.0f;
    CHECK(validateParameters(p, *d) == std::nullopt);
    p.stepSize = std::numeric_limits<float>::quiet_NaN();
    CHECK(validateParameters(p, *d) == std::nullopt);
    p.stepSize = 0.1f; p.seed.count = 999999;
    CHECK(validateParameters(p, *d) == std::nullopt);
}

TEST_CASE("render.streamline_v2.deterministic_seeds") {
    auto pos = gridPositions(2,2,2);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{2,2,2});
    REQUIRE(d.has_value());
    IntegrationParameters p; p.seed.count = 27; p.seed.jitter = 1.0; p.seed.rngSeed = 42;
    auto a = generateSeeds(*d, p);
    auto b = generateSeeds(*d, p);
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) CHECK(a[i] == b[i]);
}

TEST_CASE("render.streamline_v2.uniform_field_straight_line") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p;
    p.stepSize = 0.25f; p.maxSteps = 200; p.seed.count = 8; p.seed.mode = SeedMode::Volume;
    std::atomic<bool> cancel{false};
    auto data = integrateAll(*d, p, cancel);
    REQUIRE(!data.paths.empty());
    for (auto& path : data.paths) {
        REQUIRE(path.valid());
        for (auto& pt : path.points) CHECK(std::abs(pt.y - path.points[0].y) < 1e-4f);
        CHECK(path.totalLength > 0.5f);
    }
}

TEST_CASE("render.streamline_v2.zero_field_no_paths") {
    auto pos = gridPositions(3,3,3);
    auto val = uniformField(pos.size(), {0,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{3,3,3});
    REQUIRE(d.has_value());
    IntegrationParameters p; p.seed.count = 27;
    std::atomic<bool> cancel{false};
    auto data = integrateAll(*d, p, cancel);
    CHECK(data.paths.empty());
}

TEST_CASE("render.streamline_v2.geometry_vertex_count") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p; p.stepSize = 0.25f; p.maxSteps = 50; p.seed.count = 4;
    std::atomic<bool> cancel{false};
    auto data = integrateAll(*d, p, cancel);
    REQUIRE(!data.paths.empty());
    GeometryConfig cfg; cfg.style = 0; cfg.baseWidth = 0.01f; cfg.extent = 4.0f;
    auto geom = buildGeometry(data, cfg);
    // Line style: exactly 2 vertices per segment.
    size_t segments = 0;
    for (auto& path : data.paths) {
        segments += path.points.size() - 1;
        // Splice regression: backward tip must be kept, seed not duplicated.
        CHECK(path.points.front().x < path.points.back().x);
        for (size_t i = 1; i < path.points.size(); ++i)
            CHECK(glm::length(path.points[i] - path.points[i-1]) > 1e-9f);
    }
    CHECK(geom.lineCount == (int)(segments * 2));
    CHECK(geom.verts.size() == (size_t)geom.lineCount * 10);
}

TEST_CASE("render.streamline_v2.particles_survive_paths_cleared") {
    // Reset-while-animating regression: particles must never dereference a
    // path that no longer exists, even if paths are replaced/cleared
    // before particles are re-initialised (the quiesce window).
    const RenderMesh& mesh = referenceMeshForV2();
    StreamlineSet set;
    SeedParameters seed;
    seed.count = 27;
    auto res = set.compute(mesh, seed, 0.05f, 200, "Wind_Flow", "Both",
                           false, 0.15f, 0.02f, 0.01f, 0.3f);
    REQUIRE(!res.paths.empty());
    set.paths = std::move(res.paths);
    set.initParticles(20);
    REQUIRE(!set.particles.empty());
    // Simulate the reset window: paths gone, particles not yet cleared.
    set.paths.clear();
    set.updateParticles(0.016f, 1.0f); // must be a safe no-op
    std::vector<float> verts;
    set.buildParticleVertices(verts);
    CHECK(verts.empty());
    // And the normal quiesce path stays safe too.
    set.clearParticles();
    set.updateParticles(0.016f, 1.0f);
    set.buildParticleVertices(verts);
    CHECK(verts.empty());
}

TEST_CASE("render.streamline_v2.comp_coloring_varies") {
    // Colour-by-component end-to-end (CPU mirror of streamline.vert):
    // per-vertex comp attributes + published ranges must normalise to a
    // varying scalar, not a constant. Wind_Flow Y varies with z.
    const RenderMesh& mesh = referenceMeshForV2();
    StreamlineSet set;
    SeedParameters seed;
    seed.count = 27;
    auto res = set.compute(mesh, seed, 0.05f, 200, "Wind_Flow", "Both",
                           false, 0.15f, 0.02f, 0.01f, 0.3f);
    REQUIRE(!res.verts.empty());
    CHECK(res.compMax[1] > res.compMin[1]); // Y range is non-degenerate
    float mn = 1.0f, mx = 0.0f;
    for (size_t i = 0; i + 9 < res.verts.size(); i += 10) {
        float span = std::max(res.compMax[1] - res.compMin[1], 1e-6f);
        float s = std::clamp((res.verts[i+5] - res.compMin[1]) / span, 0.0f, 1.0f);
        mn = std::min(mn, s); mx = std::max(mx, s);
    }
    CHECK(mx - mn > 0.5f); // Y-component scalar actually varies
}

TEST_CASE("render.streamline_v2.trilinear_sampler_values") {
    // Ported from the legacy trilinear test: same fixture, new sampler.
    const RenderMesh& mesh = referenceMeshForV2();
    size_t wfCount = 0;
    const glm::vec3* wfData = mesh.vectorFieldData("Wind_Flow", wfCount);
    REQUIRE(wfData != nullptr);
    std::vector<glm::vec3> pos;
    for (size_t i = 0; i + 2 < mesh.vertices.size(); i += 3)
        pos.emplace_back(mesh.vertices[i], mesh.vertices[i+1], mesh.vertices[i+2]);
    pos.resize(wfCount);
    std::vector<glm::vec3> val(wfData, wfData + wfCount);
    auto d = FieldDomain::build(pos, val, StructuredDims{mesh.gridDimX, mesh.gridDimY, mesh.gridDimZ});
    REQUIRE(d.has_value());
    TrilinearSampler sampler(*d);
    glm::vec3 v0 = sampler.sample({1.5f, 2.5f, 0.0f});
    CHECK(std::abs(v0.x - 1.0f) < 1e-4f);
    CHECK(std::abs(v0.y) < 1e-4f);
    glm::vec3 v2 = sampler.sample({1.5f, 2.5f, 2.0f});
    CHECK(std::abs(v2.y - 0.8f) < 1e-3f);
    CHECK(sampler.sample({-100.0f, 0, 0}) == glm::vec3(0.0f)); // outside -> zero
}

TEST_CASE("render.streamline_v2.volume_seeds_stay_inside_surface") {
    // The bbox is larger than the actual surface: Volume seeds in the empty
    // part must be dropped, not just those outside the bbox.
    RenderMesh mesh;
    const glm::vec3 corners[8] = {
        {0,0,0}, {0.5f,0,0}, {0.5f,0.5f,0}, {0,0.5f,0},
        {0,0,0.5f}, {0.5f,0,0.5f}, {0.5f,0.5f,0.5f}, {0,0.5f,0.5f}
    };
    for (auto& c : corners) {
        mesh.vertices.push_back(c.x); mesh.vertices.push_back(c.y); mesh.vertices.push_back(c.z);
    }
    mesh.vertices.push_back(1.0f); mesh.vertices.push_back(1.0f); mesh.vertices.push_back(1.0f);
    mesh.indices = {0,2,1, 0,3,2, 4,5,6, 4,6,7, 0,1,5, 0,5,4,
                    3,7,6, 3,6,2, 0,4,7, 0,7,3, 1,2,6, 1,6,5};
    mesh.bounds.minX = 0; mesh.bounds.minY = 0; mesh.bounds.minZ = 0;
    mesh.bounds.maxX = 1; mesh.bounds.maxY = 1; mesh.bounds.maxZ = 1;
    mesh.bounds.extent = 1;
    mesh.pointVectorsData.assign(9, {1.0f, 0.0f, 0.0f});
    mesh.pointVectorOffset["Flow"] = 0;
    mesh.pointVectorCount = 9;
    mesh.availableVectorNames.push_back("Flow");

    StreamlineSet set;
    SeedParameters seed;
    seed.count = 125;
    auto res = set.computeStatic(mesh, seed, 0.0f, 0, "Flow", "Both",
                                 false, 0.15f, 0.02f, 0.01f, 0.0f, 0, 0.0f);
    REQUIRE(res.seedCount > 0);
    for (size_t i = 0; i + 2 < res.seedVerts.size(); i += 3) {
        CHECK(res.seedVerts[i]     <= 0.5f + 1e-4f);
        CHECK(res.seedVerts[i + 1] <= 0.5f + 1e-4f);
        CHECK(res.seedVerts[i + 2] <= 0.5f + 1e-4f);
    }
    for (const auto& path : res.paths)
        for (const auto& pt : path.points) {
            CHECK(pt.x <= 0.5f + 1e-3f);
            CHECK(pt.y <= 0.5f + 1e-3f);
            CHECK(pt.z <= 0.5f + 1e-3f);
        }
}

TEST_CASE("render.streamline_v2.seeds_reject_points_outside_point_cloud") {
    // Unstructured domains get a nearest-node containment test: a seed in
    // the bounding box but in empty space must not produce a streamline.
    std::vector<glm::vec3> pos, val;
    for (int xLayer = 0; xLayer < 2; ++xLayer)
        for (int i = 0; i < 4; ++i)
            for (int j = 0; j < 4; ++j)
                for (int k = 0; k < 4; ++k) {
                    pos.emplace_back(xLayer * 10.0f + i * 0.01f, j * 0.01f, k * 0.01f);
                    val.emplace_back(1.0f, 0.0f, 0.0f);
                }
    auto d = FieldDomain::build(pos, val, std::nullopt);
    REQUIRE(d.has_value());
    NearestSampler sampler(*d);
    CHECK(sampler.inside({0.005f, 0.015f, 0.015f})); // on a node slab
    CHECK_FALSE(sampler.inside({5.0f, 0.015f, 0.015f})); // in the box, but in air
}

TEST_CASE("render.streamline_v2.nearest_sampler_values") {
    const RenderMesh& mesh = referenceMeshForV2();
    size_t wfCount = 0;
    const glm::vec3* wfData = mesh.vectorFieldData("Wind_Flow", wfCount);
    REQUIRE(wfData != nullptr);
    std::vector<glm::vec3> pos;
    for (size_t i = 0; i + 2 < mesh.vertices.size(); i += 3)
        pos.emplace_back(mesh.vertices[i], mesh.vertices[i+1], mesh.vertices[i+2]);
    pos.resize(wfCount);
    std::vector<glm::vec3> val(wfData, wfData + wfCount);
    auto d = FieldDomain::build(pos, val, std::nullopt); // unstructured -> nearest
    REQUIRE(d.has_value());
    NearestSampler sampler(*d);
    glm::vec3 v = sampler.sample({0.5f, 0.5f, 0.5f});
    CHECK(std::abs(v.x - 1.0f) < 1e-4f);
    CHECK(std::abs(v.y) < 1e-4f);
}

TEST_CASE("render.streamline_v2.geometry_arrows_present") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p; p.stepSize = 0.25f; p.maxSteps = 50; p.seed.count = 4;
    std::atomic<bool> cancel{false};
    auto data = integrateAll(*d, p, cancel);
    REQUIRE(!data.paths.empty());
    GeometryConfig cfg; cfg.style = 1; cfg.baseWidth = 0.01f; cfg.extent = 4.0f;
    cfg.showArrows = true; cfg.arrowSize = 0.05f; cfg.arrowSpacingFrac = 0.15f;
    auto geom = buildGeometry(data, cfg);
    CHECK(geom.arrowCount > 0);
    CHECK(geom.arrowVerts.size() == (size_t)geom.arrowCount * 10);
}

TEST_CASE("render.streamline_v2.parallel_transport_continuity") {
    Frame f = initialFrame({0,1,0});
    Frame g = transportFrame(f, {0.01f, 1.0f, 0.0f});
    CHECK(std::abs(glm::dot(g.normal, g.tangent)) < 1e-4f);
    CHECK(std::abs(glm::length(g.normal) - 1.0f) < 1e-4f);
    CHECK(std::abs(glm::length(g.binormal) - 1.0f) < 1e-4f);
}

TEST_CASE("render.streamline_v2.plane_seeds_lie_on_plane") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p;
    p.seed.mode = SeedMode::Plane;
    p.seed.planeOrigin = {2.0f, 2.0f, 2.0f};
    p.seed.planeNormal = glm::normalize(glm::vec3(1.0f, 1.0f, 0.5f));
    p.seed.planeCountU = 5;
    p.seed.planeCountV = 4;
    const auto seeds = generateSeeds(*d, p);
    REQUIRE(seeds.size() == 20);
    for (const auto& s : seeds)
        CHECK(std::abs(glm::dot(s - p.seed.planeOrigin, p.seed.planeNormal)) < 1e-3f);
}

TEST_CASE("render.streamline_v2.plane_seeds_inside_bbox") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p;
    p.seed.mode = SeedMode::Plane;
    p.seed.planeOrigin = {2.0f, 2.0f, 2.0f};
    p.seed.planeNormal = {0.0f, 0.0f, 1.0f};
    p.seed.planeCountU = 6;
    p.seed.planeCountV = 6;
    const auto seeds = generateSeeds(*d, p);
    REQUIRE(seeds.size() == 36);
    for (const auto& s : seeds) {
        CHECK(s.x >= -1e-3f); CHECK(s.x <= 4.0f + 1e-3f);
        CHECK(s.y >= -1e-3f); CHECK(s.y <= 4.0f + 1e-3f);
        CHECK(std::abs(s.z - 2.0f) < 1e-4f);
    }
}

TEST_CASE("render.streamline_v2.plane_seed_normal_rejected") {
    auto pos = gridPositions(3,3,3);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{3,3,3});
    REQUIRE(d.has_value());
    IntegrationParameters p;
    p.seed.mode = SeedMode::Plane;
    p.seed.planeNormal = {0.0f, 0.0f, 0.0f};
    CHECK_FALSE(validateParameters(p, *d).has_value());

    p.seed.planeNormal = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f};
    CHECK_FALSE(validateParameters(p, *d).has_value());

    p.seed.planeNormal = {0.0f, 0.0f, 1.0f};
    CHECK(validateParameters(p, *d).has_value());
}

TEST_CASE("render.streamline_v2.plane_seed_deterministic") {
    auto pos = gridPositions(5,5,5);
    auto val = uniformField(pos.size(), {1,0,0});
    auto d = FieldDomain::build(pos, val, StructuredDims{5,5,5});
    REQUIRE(d.has_value());
    IntegrationParameters p;
    p.seed.mode = SeedMode::Plane;
    p.seed.planeOrigin = {2.0f, 1.5f, 2.5f};
    p.seed.planeNormal = glm::normalize(glm::vec3(0.3f, 1.0f, 0.2f));
    p.seed.planeCountU = 4;
    p.seed.planeCountV = 3;
    p.seed.jitter = 0.5f;
    p.seed.rngSeed = 7;
    const auto a = generateSeeds(*d, p);
    const auto b = generateSeeds(*d, p);
    REQUIRE(a.size() == b.size());
    for (size_t i = 0; i < a.size(); ++i) CHECK(a[i] == b[i]);
}

} // TEST_SUITE
