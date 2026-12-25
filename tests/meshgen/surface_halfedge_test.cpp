// Half-edge adjacency over a triangle surface: vertex/edge incidence and
// feature edges (dihedral deviation above a limit), the connectivity the
// remesher and the prism layer builder walk.
#include "doctest/doctest.h"

#include "meshgen/surface_halfedge.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>

TEST_SUITE("meshgen") {

TEST_CASE("meshgen.halfedge.cube_adjacency_and_features") {
    const auto cube = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    const meshgen::HalfEdgeIndex idx(cube);
    CHECK(idx.nVerts() == cube.verts.size());
    CHECK(idx.nTris() == cube.tris.size());
    // Every edge of a closed cube has exactly two incident triangles.
    for (const auto& t : cube.tris)
        for (int e = 0; e < 3; ++e)
            CHECK(idx.edgeTriangles(t[e], t[(e + 1) % 3]).size() == 2);
    // Cube edges are 90-degree features; face diagonals are flat. In
    // boxSurface vertex 0=(x0,y0,z0), 1=(x1,y0,z0), 2=(x1,y1,z0): edge
    // (0,1) is a cube edge, (0,2) is the bottom face diagonal.
    CHECK(idx.isFeatureEdge(0, 1));
    CHECK(idx.dihedralDeg(0, 1) == doctest::Approx(90.0).epsilon(1e-9));
    CHECK_FALSE(idx.isFeatureEdge(0, 2));
    // A corner vertex belongs to three normal groups (one per face).
    CHECK(idx.vertexNormalGroups(0).size() == 3);
}

TEST_CASE("meshgen.halfedge.sphere_has_no_features") {
    const auto s = meshgen::fixtures::icosphere(1.0, 2);
    const meshgen::HalfEdgeIndex idx(s);
    for (std::size_t v = 0; v < idx.nVerts(); ++v) {
        CHECK_FALSE(idx.isFeatureVertex(v));
        CHECK(idx.vertexNormalGroups(v).size() == 1);
    }
    // Neighbour fans are consistent: every vertex appears in its neighbours' lists.
    for (std::size_t v = 0; v < idx.nVerts(); ++v)
        for (const auto u : idx.vertexNeighbours(v)) {
            const auto& back = idx.vertexNeighbours(u);
            CHECK(std::find(back.begin(), back.end(), v) != back.end());
        }
}

TEST_CASE("meshgen.halfedge.cylinder_rims_are_features") {
    const auto cyl = meshgen::fixtures::finiteCylinder(0.5, -1.0, 1.0, 24);
    const meshgen::HalfEdgeIndex idx(cyl);
    std::size_t featureEdges = 0;
    for (std::size_t v = 0; v < idx.nVerts(); ++v)
        for (const auto u : idx.vertexNeighbours(v))
            if (u > v && idx.isFeatureEdge(static_cast<std::uint32_t>(v), u)) ++featureEdges;
    // Two rims of 24 segments; side-side edges (15 deg) and cap fan edges are not features.
    CHECK(featureEdges == 48);
}

TEST_CASE("meshgen.halfedge.open_surface_boundary_is_feature") {
    meshgen::SurfaceMesh one;
    one.verts = {{0, 0, 0}, {1, 0, 0}, {0, 1, 0}};
    one.tris = {{0, 1, 2}};
    const meshgen::HalfEdgeIndex idx(one);
    CHECK(idx.edgeTriangles(0, 1).size() == 1);
    CHECK(idx.isFeatureEdge(0, 1));
    CHECK(idx.isFeatureVertex(0));
    CHECK(idx.vertexTriangles(0).size() == 1);
}

TEST_CASE("meshgen.halfedge.malformed_triangle_is_ignored_consistently") {
    auto s = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    const std::size_t validTris = s.tris.size();
    // Out-of-range indices in each position: the old incidence loop checked
    // only the first endpoint, so these could leave dangling edges.
    s.tris.push_back({0, 1, 999});
    s.tris.push_back({999, 0, 1});
    const meshgen::HalfEdgeIndex idx(s);
    CHECK(idx.nTris() == validTris);
    // Valid cube adjacency is unchanged; the malformed tris created no
    // dangling edges and did not perturb the valid feature groups.
    for (const auto& t : s.tris) {
        if (t[0] >= s.verts.size() || t[1] >= s.verts.size() || t[2] >= s.verts.size()) continue;
        for (int e = 0; e < 3; ++e)
            CHECK(idx.edgeTriangles(t[e], t[(e + 1) % 3]).size() == 2);
    }
    CHECK_FALSE(idx.isFeatureEdge(0, 999));
    CHECK(idx.edgeTriangles(0, 999).empty());
    CHECK(idx.vertexNormalGroups(0).size() == 3);
}

TEST_CASE("meshgen.halfedge.degenerate_triangle_neighbor_is_feature") {
    meshgen::SurfaceMesh s;
    // 0,1,2 are collinear: the first triangle has a zero normal. It shares
    // edge (0,1) with the valid triangle, so the dihedral is undefined there.
    s.verts = {{0, 0, 0}, {1, 0, 0}, {2, 0, 0}, {0, 0, 1}};
    s.tris = {{0, 1, 2}, {0, 1, 3}};
    const meshgen::HalfEdgeIndex idx(s);
    CHECK(idx.edgeTriangles(0, 1).size() == 2);
    CHECK(idx.isFeatureEdge(0, 1));
    CHECK(idx.dihedralDeg(0, 1) == doctest::Approx(90.0).epsilon(1e-9));
    // The valid triangle's cap edges remain ordinary boundary edges.
    CHECK(idx.edgeTriangles(0, 3).size() == 1);
}

} // TEST_SUITE("meshgen")
