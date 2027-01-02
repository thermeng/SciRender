// Exact axis-aligned and arbitrary plane sections through unstructured volume meshes.
#include "core/plane_section.h"

#include "core/cell_topology.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <cmath>
#include <limits>

namespace {
// Build the shared CSR topology from legacy-style cumulative end offsets
// (ends[c] is the exclusive end of cell c); the block stores n+1 starts.
void setTopology(RenderMesh& m,
                 std::vector<std::uint32_t> conn,
                 const std::vector<std::uint32_t>& ends,
                 std::vector<std::uint8_t> types) {
    auto t = std::make_shared<UnstructuredTopology>();
    t->cellConnectivity = std::move(conn);
    t->cellTypes = std::move(types);
    t->cellOffsets.reserve(ends.size() + 1);
    t->cellOffsets.push_back(0);
    for (std::uint32_t e : ends) t->cellOffsets.push_back(e);
    m.topology = std::move(t);
}

// Unit hex [0,1]^3 in canonical VTK corner order.
RenderMesh unitHex(double x0 = 0.0, double x1 = 1.0) {
    RenderMesh m;
    const float a = static_cast<float>(x0), b = static_cast<float>(x1);
    m.vertices = {a,0,0, b,0,0, b,1,0, a,1,0,
                  a,0,1, b,0,1, b,1,1, a,1,1};
    setTopology(m, {0,1,2,3,4,5,6,7}, {8},
                {cell_topology::kHexahedron});
    m.unstructuredVolumeCellCount = 1;
    m.sourcePointCount = 8;
    m.bounds.minX = x0; m.bounds.maxX = x1;
    m.bounds.minY = 0.0; m.bounds.maxY = 1.0;
    m.bounds.minZ = 0.0; m.bounds.maxZ = 1.0;
    m.bounds.extent = (x1 - x0) > 1.0 ? (x1 - x0) : 1.0;
    m.hasBounds = true;
    return m;
}

// Two hexes sharing the x = 1 face, each with its own 8 vertices.
RenderMesh twoHexesX() {
    RenderMesh m = unitHex(0.0, 1.0);
    const float v[24] = {1,0,0, 2,0,0, 2,1,0, 1,1,0, 1,0,1, 2,0,1, 2,1,1, 1,1,1};
    m.vertices.insert(m.vertices.end(), v, v + 24);
    setTopology(m, {0,1,2,3,4,5,6,7, 8,9,10,11,12,13,14,15}, {8, 16},
                {cell_topology::kHexahedron, cell_topology::kHexahedron});
    m.unstructuredVolumeCellCount = 2;
    m.sourcePointCount = 16;
    m.bounds.maxX = 2.0;
    return m;
}

double totalArea(const RenderMesh& m) {
    double area = 0.0;
    for (std::size_t i = 0; i + 2 < m.indices.size(); i += 3) {
        const float* a = &m.vertices[m.indices[i] * 3];
        const float* b = &m.vertices[m.indices[i + 1] * 3];
        const float* c = &m.vertices[m.indices[i + 2] * 3];
        const double u[3] = {b[0]-a[0], b[1]-a[1], b[2]-a[2]};
        const double v[3] = {c[0]-a[0], c[1]-a[1], c[2]-a[2]};
        const double n[3] = {u[1]*v[2]-u[2]*v[1], u[2]*v[0]-u[0]*v[2], u[0]*v[1]-u[1]*v[0]};
        area += 0.5 * std::sqrt(n[0]*n[0] + n[1]*n[1] + n[2]*n[2]);
    }
    return area;
}

plane_section::Plane axisPlane(int axis, float t, const RenderMesh& m) {
    const double minv = axis == 0 ? m.bounds.minX : axis == 1 ? m.bounds.minY : m.bounds.minZ;
    const double maxv = axis == 0 ? m.bounds.maxX : axis == 1 ? m.bounds.maxY : m.bounds.maxZ;
    const double c = minv + static_cast<double>(t) * (maxv - minv);
    glm::dvec3 o(0.0), n(0.0);
    o[axis] = c;
    n[axis] = 1.0;
    return {o, n};
}
} // namespace

TEST_CASE("core.plane_section.single_hex_midplane") {
    RenderMesh m = unitHex();
    const auto r = plane_section::extract(m, axisPlane(2, 0.5f, m), "", nullptr);
    REQUIRE(!r.mesh.indices.empty());
    CHECK(r.mesh.indices.size() % 3 == 0);
    CHECK(totalArea(r.mesh) == doctest::Approx(1.0).epsilon(1e-4));
    REQUIRE(!r.mesh.vertices.empty());
    for (std::size_t i = 0; i < r.mesh.vertices.size(); i += 3)
        CHECK(r.mesh.vertices[i + 2] == doctest::Approx(0.5).epsilon(1e-5));
}

TEST_CASE("core.plane_section.scalar_interpolation") {
    RenderMesh m = unitHex();
    m.attributes = DatasetAttributes{};
    // Scalars = z: bottom face 0, top face 1.
    m.attributes->pointScalars["p"] = {0,0,0,0, 1,1,1,1};
    const auto r = plane_section::extract(m, axisPlane(2, 0.25f, m), "p", nullptr);
    REQUIRE(!r.mesh.scalars.empty());
    for (float v : r.mesh.scalars) CHECK(v == doctest::Approx(0.25).epsilon(1e-4));
    CHECK(r.scalarMin == doctest::Approx(0.25).epsilon(1e-4));
    CHECK(r.scalarMax == doctest::Approx(0.25).epsilon(1e-4));
}

TEST_CASE("core.plane_section.adjacent_cells_align") {
    RenderMesh m = twoHexesX();
    const auto r = plane_section::extract(m, axisPlane(1, 0.5f, m), "", nullptr);
    // Each cell contributes a 1 x 1 cut in the x-z plane; a gap or a double
    // -drawn band at the shared x = 1 face would break this area.
    CHECK(totalArea(r.mesh) == doctest::Approx(2.0).epsilon(1e-4));
    int seam = 0;
    for (std::size_t i = 0; i < r.mesh.vertices.size(); i += 3)
        if (std::fabs(r.mesh.vertices[i] - 1.0f) < 1e-5f) ++seam;
    CHECK(seam >= 2);
}

TEST_CASE("core.plane_section.face_coincident_plane") {
    // Two stacked hexes share the z = 0.5 face: the default slider position.
    RenderMesh m = unitHex();
    const float v[24] = {0,0,1, 1,0,1, 1,1,1, 0,1,1, 0,0,2, 1,0,2, 1,1,2, 0,1,2};
    m.vertices.insert(m.vertices.end(), v, v + 24);
    setTopology(m, {0,1,2,3,4,5,6,7, 8,9,10,11,12,13,14,15}, {8, 16},
                {cell_topology::kHexahedron, cell_topology::kHexahedron});
    m.unstructuredVolumeCellCount = 2;
    m.sourcePointCount = 16;
    m.bounds.maxZ = 2.0;
    m.bounds.extent = 2.0;

    const auto r = plane_section::extract(m, axisPlane(2, 0.5f, m), "", nullptr);
    CHECK(totalArea(r.mesh) == doctest::Approx(1.0).epsilon(1e-3));
}

TEST_CASE("core.plane_section.tet_degenerate") {
    // One tetra whose apex sits exactly on the cut plane: the cut degenerates to a
    // point/sliver. Contract: no crash and no zero-area triangle reaches the GPU.
    RenderMesh m;
    const float v[12] = {0,0,0, 1,0,0, 0,1,0, 0,0,1};
    m.vertices.assign(v, v + 12);
    setTopology(m, {0,1,2,3}, {4}, {cell_topology::kTetra});
    m.unstructuredVolumeCellCount = 1;
    m.sourcePointCount = 4;
    m.bounds.minX = 0; m.bounds.maxX = 1;
    m.bounds.minY = 0; m.bounds.maxY = 1;
    m.bounds.minZ = 0; m.bounds.maxZ = 1;
    m.bounds.extent = 1.0;
    m.hasBounds = true;

    // Plane nudged to max-e touches the apex: the cut is a sliver or empty. Contract:
    // no crash, whole triangles only, finite coordinates.
    const auto r = plane_section::extract(m, axisPlane(2, 1.0f, m), "", nullptr);
    CHECK(r.mesh.indices.size() % 3 == 0);
    for (float c : r.mesh.vertices) CHECK(std::isfinite(c));
    for (std::size_t i : r.mesh.indices) CHECK(i < r.mesh.vertices.size() / 3);
}

TEST_CASE("core.plane_section.empty_outside") {
    RenderMesh m = unitHex();
    CHECK(plane_section::extract(m, axisPlane(2, -0.1f, m), "", nullptr).mesh.indices.empty());
    CHECK(plane_section::extract(m, axisPlane(2, 1.5f, m), "", nullptr).mesh.indices.empty());

    RenderMesh flat = unitHex();
    flat.bounds.minZ = flat.bounds.maxZ = 0.0;
    flat.hasBounds = false;
    CHECK_FALSE(plane_section::canExtract(flat));
}

TEST_CASE("core.plane_section.vectors_and_cells") {
    RenderMesh m = unitHex();
    // Two native point runs, laid out run-major (the mesh_loader layout).
    m.pointVectorsData.assign(16, glm::vec3(0.0f, 0.0f, 1.0f));
    for (int i = 8; i < 16; ++i) m.pointVectorsData[i] = glm::vec3(1.0f, 0.0f, 0.0f);
    m.pointVectorOffset["velocity"] = 0;
    m.pointVectorOffset["gradP"] = 8;
    m.pointVectorCount = 8;                       // per SOURCE point
    m.availableVectorNames = {"velocity", "gradP"};
    m.vectorName = "velocity";
    // One native cell run (one source cell).
    m.cellVectorsData.assign(1, glm::vec3(0.0f, 1.0f, 0.0f));
    m.cellVectorOffset["gradT"] = 0;
    m.cellVectorCount = 1;
    m.availableCellVectorNames = {"gradT"};

    const auto r = plane_section::extract(m, axisPlane(2, 0.5f, m), "", nullptr);
    REQUIRE(!r.mesh.indices.empty());
    const std::size_t nVerts = r.mesh.vertices.size() / 3;
    const std::size_t nTris = r.mesh.indices.size() / 3;

    // Both point runs survive, each with one value per section vertex.
    CHECK(r.mesh.availableVectorNames.size() == 2);
    CHECK(r.mesh.pointVectorCount == nVerts);
    CHECK(r.mesh.pointVectorsData.size() == 2 * nVerts);
    CHECK(r.mesh.pointVectorOffset.at("velocity") == 0);
    CHECK(r.mesh.pointVectorOffset.at("gradP") == nVerts);
    for (std::size_t i = 0; i < nVerts; ++i) {
        CHECK(r.mesh.pointVectorsData[i].z == doctest::Approx(1.0f).epsilon(1e-5));
        CHECK(r.mesh.pointVectorsData[nVerts + i].x == doctest::Approx(1.0f).epsilon(1e-5));
    }

    // The native cell run survives, one value per emitted triangle.
    CHECK(r.mesh.cellCenters.size() == nTris);
    CHECK(r.mesh.cellVectorCount == nTris);
    CHECK(r.mesh.cellVectorsData.size() == nTris);
    for (const auto& v : r.mesh.cellVectorsData)
        CHECK(v.y == doctest::Approx(1.0f).epsilon(1e-5));

    CHECK(r.mesh.datasetType == "PLANE_SECTION");
    CHECK(r.mesh.sourcePointCount == static_cast<int>(nVerts));
    CHECK(r.mesh.gridDimZ == 0);
}

TEST_CASE("core.plane_section.cell_centered_field") {
    RenderMesh m = unitHex();
    m.attributes = DatasetAttributes{};
    m.attributes->cellScalars["p"] = {42.0f};
    const auto r = plane_section::extract(m, axisPlane(2, 0.5f, m), "p", nullptr);
    REQUIRE(!r.mesh.scalars.empty());
    for (float v : r.mesh.scalars) CHECK(v == doctest::Approx(42.0f).epsilon(1e-5));
}

TEST_CASE("core.plane_section.can_extract_gate") {
    RenderMesh structured = unitHex();
    structured.gridDimX = structured.gridDimY = structured.gridDimZ = 2;
    structured.topology.reset();
    structured.unstructuredVolumeCellCount = 0;
    CHECK_FALSE(plane_section::canExtract(structured));
    CHECK(plane_section::canExtract(unitHex()));
}

TEST_CASE("core.plane_section.arbitrary_normal") {
    RenderMesh m = unitHex();
    m.attributes = DatasetAttributes{};
    // x+y+z for vertices (0,0,0),(1,0,0),(1,1,0),(0,1,0),(0,0,1),(1,0,1),(1,1,1),(0,1,1)
    m.attributes->pointScalars["p"] = {0, 1, 2, 1, 1, 2, 3, 2};
    plane_section::Plane pl;
    pl.origin = {0.5, 0.5, 0.5};
    pl.normal = glm::normalize(glm::dvec3(1, 1, 1));
    const auto r = plane_section::extract(m, pl, "p", nullptr);
    REQUIRE(!r.mesh.indices.empty());
    for (float v : r.mesh.scalars) CHECK(v == doctest::Approx(1.5).epsilon(1e-3));
    for (std::size_t i = 0; i + 2 < r.mesh.vertices.size(); i += 3) {
        const glm::dvec3 p(r.mesh.vertices[i], r.mesh.vertices[i + 1], r.mesh.vertices[i + 2]);
        CHECK(std::abs(glm::dot(pl.normal, p - pl.origin)) < 1e-4);
    }
    for (std::size_t i = 0; i + 2 < r.mesh.indices.size(); i += 3) {
        const auto a = r.mesh.indices[i], b = r.mesh.indices[i + 1], c = r.mesh.indices[i + 2];
        const glm::dvec3 pa(r.mesh.vertices[a*3], r.mesh.vertices[a*3+1], r.mesh.vertices[a*3+2]);
        const glm::dvec3 pb(r.mesh.vertices[b*3], r.mesh.vertices[b*3+1], r.mesh.vertices[b*3+2]);
        const glm::dvec3 pc(r.mesh.vertices[c*3], r.mesh.vertices[c*3+1], r.mesh.vertices[c*3+2]);
        const glm::dvec3 fn = glm::cross(pb - pa, pc - pa);
        CHECK(glm::dot(fn, pl.normal) >= -1e-10);
    }
}

TEST_CASE("core.plane_section.invalid_normal") {
    RenderMesh m = unitHex();
    plane_section::Plane pl{{0, 0, 0}, {0, 0, 0}};
    CHECK(plane_section::extract(m, pl, "", nullptr).mesh.indices.empty());
    pl.normal = {std::numeric_limits<double>::quiet_NaN(), 0.0, 0.0};
    CHECK(plane_section::extract(m, pl, "", nullptr).mesh.indices.empty());
}
