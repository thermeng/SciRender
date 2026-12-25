#pragma once

// Front recovery for prism-first volume meshing: face adjacency over a
// tetrahedral mesh, and flipping to enforce constrained triangles (the prism
// front) as faces so the fill never crosses into the prism block.

#include <array>
#include <cstdint>
#include <map>
#include <set>
#include <utility>
#include <vector>

namespace meshgen {

struct TetAdjacency {
    std::vector<std::array<std::uint32_t, 4>> tets; // positively oriented
    // Sorted vertex triple -> incident tet ids (one or two for a manifold mesh).
    std::map<std::array<std::uint32_t, 3>, std::vector<std::uint32_t>> faceToTets;
    // Vertex -> the faces that use it. Lets a constrained-face search start
    // from the target triangle's own vertices instead of every face.
    std::map<std::uint32_t, std::vector<std::array<std::uint32_t, 3>>> facesAtVertex;
// Undirected edge -> number of tets using it, so an edge query is a
    // lookup instead of a scan over the face map.
    std::map<std::pair<std::uint32_t, std::uint32_t>, int> edgeUse;
    // Undirected edge -> incident tets, so 3-2 flips and the last-resort
    // edge scan are local instead of O(tets) per lookup.
    std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> edgeToTets;
};

// Builds the face map for `tets`. The caller guarantees positive orientation.
TetAdjacency buildTetAdjacency(std::vector<std::array<std::uint32_t, 4>> tets);

// Signed volume of the tetrahedron (a,b,c,d); positive for the orientation
// orient3d(a,b,c,d) > 0.
double tetVolumeSigned(const std::array<double, 3>& a, const std::array<double, 3>& b,
                       const std::array<double, 3>& c, const std::array<double, 3>& d);

// Makes `tri` a face of `adj` by flipping, keeping every tet volume positive.
// First recovers its three edges (segment recovery), then fills the triangle.
// Returns false (the mesh may be left changed) when no flip sequence is found;
// the caller counts that as unrecovered and refuses.
bool recoverTriangle(
    TetAdjacency& adj, const std::array<std::uint32_t, 3>& tri,
    const std::vector<std::array<double, 3>>& points,
    const std::set<std::array<std::uint32_t, 3>>* protectedFaces = nullptr);

// Makes the edge (a,b) present in `adj` by 2-3 flips of the faces the segment
// pierces. Returns true when the edge exists afterwards (it may already).
bool recoverEdge(TetAdjacency& adj, std::uint32_t a, std::uint32_t b,
                 const std::vector<std::array<double, 3>>& points,
                 const std::set<std::array<std::uint32_t, 3>>* protectedFaces = nullptr);

// 3-2 flip around the edge (a,b): the three tets sharing it become the two tets
// sharing the face of their outer vertices. With `createdFace`, only a flip
// that creates that (sorted) face is applied. Returns true when a flip
// happened; every resulting tet has a positive volume.
bool flip32(TetAdjacency& adj, std::uint32_t a, std::uint32_t b,
            const std::vector<std::array<double, 3>>& points,
            const std::set<std::array<std::uint32_t, 3>>* protectedFaces = nullptr,
            const std::array<std::uint32_t, 3>* createdFace = nullptr);

} // namespace meshgen


