#pragma once

// stage 5/7: Curve Remeshing. Detects curved boundary/feature chains and
// subdivides edges along them, producing visibly smoother/more-subdivided rim
// circles (e.g. cylinder top/bottom rims). Matches reference's
// "doExactCurveSizing" operation but actually remeshes.
//
// Header-only, Qt-free. `curveRemeshStage` is opt-in via the staged driver;
// `remeshSurface` is unaffected.

#include "meshgen/classify3d.h"
#include "meshgen/surface.h"
#include "meshgen/surface_halfedge.h"
#include "meshgen/surface_remesh.h"

#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace meshgen {

using remesh_detail::Pt;
using remesh_detail::dot3;
using remesh_detail::len3;

// Result of the Curve Remeshing stage.
struct CurveRemeshResult {
    SurfaceMesh mesh;          // full surface; equals input when skipped
    bool ok = false;           // stage succeeded
    std::string error;         // non-empty when ok == false
    std::size_t curveChainsProcessed = 0; // boundary/feature chains processed
    std::size_t vertsAdded = 0; // vertices inserted along curves
    double areaDrift = 0.0;
    bool watertight = false;
};

// Detect curved feature chains: feature edges (dihedral > featureAngleDeg)
// that form closed loops — these are rim circles on cylinders etc.
// Groups consecutive feature edges into chains.
inline std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>>
findCurvedFeatureChains(const SurfaceMesh& s, double featureAngleDeg) {
    std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> chains;
    if (s.tris.empty()) return chains;

    HalfEdgeLimits hl{featureAngleDeg};
    HalfEdgeIndex idx(s, hl);

    // Compute face normals for dihedral check.
    std::vector<Pt> normals(s.tris.size());
    for (std::size_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        normals[ti] = {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    }
    auto normLen = [](const Pt& p) { return std::sqrt(dot3(p, p)); };

    // Find feature edges: shared by 2 faces with dihedral > featureAngleDeg.
    std::unordered_set<std::uint64_t> featureEdges;
    for (std::size_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t a = t[e], b = t[(e + 1) % 3];
            const auto nti = idx.edgeTriangles(a, b);
            if (nti.size() != 2) continue; // not an interior edge
            const auto& n1 = normals[nti[0]];
            const auto& n2 = normals[nti[1]];
            const double l1 = normLen(n1), l2 = normLen(n2);
            if (l1 <= 1e-12 || l2 <= 1e-12) continue;
            const double cs = std::clamp(dot3(n1, n2) / (l1 * l2), -1.0, 1.0);
            const double dihedral = std::acos(cs) * 180.0 / 3.14159265358979323846;
            if (dihedral > featureAngleDeg) {
                const auto k = (a < b)
                    ? (static_cast<std::uint64_t>(a) << 32) | b
                    : (static_cast<std::uint64_t>(b) << 32) | a;
                featureEdges.insert(k);
            }
        }
    }

    // Group feature edges into chains (share vertices, degree 2 within chain).
    std::unordered_map<std::uint32_t, std::vector<std::pair<std::uint32_t, std::uint32_t>>>
        vertexEdges;
    for (const auto& k : featureEdges) {
        const std::uint32_t a = static_cast<std::uint32_t>(k >> 32);
        const std::uint32_t b = static_cast<std::uint32_t>(k & 0xffffffffu);
        vertexEdges[a].push_back({a, b});
        vertexEdges[b].push_back({a, b});
    }

    std::unordered_set<std::uint64_t> visited;
    for (const auto& k : featureEdges) {
        if (visited.count(k)) continue;
        // BFS to build chain. (Never `stack{k}`: with a uint64_t k the
        // initializer-list overload is not viable and the size constructor
        // would try to allocate k elements.)
        std::vector<std::pair<std::uint32_t, std::uint32_t>> chain;
        std::vector<std::pair<std::uint32_t, std::uint32_t>> stack;
        stack.push_back({static_cast<std::uint32_t>(k >> 32),
                         static_cast<std::uint32_t>(k & 0xffffffffu)});
        visited.insert(k);
        while (!stack.empty()) {
            auto [ca, cb] = stack.back();
            stack.pop_back();
            chain.push_back({ca, cb});
            for (std::uint32_t v : {ca, cb}) {
                auto vit = vertexEdges.find(v);
                if (vit == vertexEdges.end()) continue;
                for (const auto& e : vit->second) {
                    const auto ek = (e.first < e.second)
                        ? (static_cast<std::uint64_t>(e.first) << 32) | e.second
                        : (static_cast<std::uint64_t>(e.second) << 32) | e.first;
                    if (!visited.count(ek)) {
                        visited.insert(ek);
                        stack.push_back(e);
                    }
                }
            }
        }
        chains.push_back(std::move(chain));
    }
    return chains;
}

// Subdivide edges along curved feature chains: insert a midpoint vertex on
// each chain edge and retriangulate the two adjacent triangles.
// Only edges coarser than the local target size h are split: a rim already
// finer than h needs no refinement, and splitting it anyway creates slivers
// that destabilize later stages.
// Returns the mesh with chain edges split once (midpoint).
SurfaceMesh subdivideCurveChains(
    const SurfaceMesh& s, const SizeField& sizes, const TriIndex& orig,
    const std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>>& chains);

// Top-level Curve Remeshing stage.
CurveRemeshResult curveRemeshStage(
    const SurfaceMesh& s, const TriIndex& origIndex, const SizeField& sizes,
    const RemeshLimits& lim);

} // namespace meshgen
