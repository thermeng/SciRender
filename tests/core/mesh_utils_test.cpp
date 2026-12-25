// Shared mesh finalization: what every surface parser (and the hand-built
// remesh preview) gets from the common tail in mesh_utils.
#include "doctest/doctest.h"

#include "io/mesh_loader.h"

#include <vector>

TEST_SUITE("core") {

TEST_CASE("core.mesh_utils.finalize_surface_mesh_fills_wire_edges") {
    RenderMesh mesh;
    mesh.vertices = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    mesh.indices = {0, 1, 2};
    mesh_utils::finalizeSurfaceMesh(mesh, "TEST", "TEST", "");
    // Three unique edges, two indices each: the geometry-shader wireframe
    // path needs this index, and without it a core profile keeps 1 px lines.
    CHECK(mesh.cellEdgeIndices.size() == 6);
}

TEST_CASE("core.mesh_utils.finalize_surface_mesh_keeps_existing_wire_edges") {
    RenderMesh mesh;
    mesh.vertices = {0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f};
    mesh.indices = {0, 1, 2};
    mesh.cellEdgeIndices = {0, 1}; // a caller-provided subset wins
    mesh_utils::finalizeSurfaceMesh(mesh, "TEST", "TEST", "");
    CHECK(mesh.cellEdgeIndices == std::vector<std::uint32_t>{0, 1});
}

} // namespace core
