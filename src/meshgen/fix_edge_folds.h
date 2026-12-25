#pragma once

// stage 1/7: Fix Edge Folds. Detects overlapping faces (duplicate or
// nearly-coincident triangles sharing an edge) and repairs them by removing
// one face from each overlapping pair. Rolls back if watertightness breaks.
//
// Header-only, Qt-free. `fixEdgeFoldsStage` is opt-in via the staged driver;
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

// Result of the Fix Edge Folds stage.
struct FixEdgeFoldsResult {
    SurfaceMesh mesh;          // full surface; equals input when skipped
    bool ok = false;           // stage succeeded (watertight, area drift ok)
    std::string error;         // non-empty when ok == false
    std::size_t foldFacesFixed = 0; // overlapping face pairs repaired
    double areaDrift = 0.0;
    bool watertight = false;
};

namespace fix_edge_folds_detail {

using remesh_detail::sub;
using remesh_detail::len3;
using remesh_detail::totalArea;

// Detect overlapping faces: pairs of triangles sharing an edge whose third
// vertices are nearly coincident (within kVertexTol * local edge length) or
// exactly coincident (duplicate triangles). Returns the set of shared edge
// keys that bound overlapping face pairs.
inline std::vector<std::uint64_t> findOverlappingFoldEdges(
    const SurfaceMesh& s, double /*featureAngleDeg*/) {
    std::vector<std::uint64_t> folds;
    if (s.tris.size() < 2) return folds;

    // Build edge -> face list map.
    struct FaceRef { std::uint32_t ti; std::uint32_t thirdV; };
    std::unordered_map<std::uint64_t, std::vector<FaceRef>> edgeFaces;
    edgeFaces.reserve(s.tris.size() * 3);
    for (std::uint32_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t a = t[e], b = t[(e + 1) % 3];
            const auto k = (a < b)
                ? (static_cast<std::uint64_t>(a) << 32) | b
                : (static_cast<std::uint64_t>(b) << 32) | a;
            const std::uint32_t third = t[(e + 2) % 3];
            edgeFaces[k].push_back(FaceRef{ti, third});
        }
    }

    // For each edge shared by 2+ faces, check if any pair of faces has
    // nearly-coincident third vertices (overlapping faces). In a clean
    // watertight mesh each edge has exactly 2 faces; a duplicate triangle
    // makes its edges shared by 3+ faces.
    const double kVertexTol = 1e-4;
    for (const auto& [k, refs] : edgeFaces) {
        if (refs.size() < 2) continue;
        const std::uint32_t a = static_cast<std::uint32_t>(k >> 32);
        const std::uint32_t b = static_cast<std::uint32_t>(k & 0xffffffffu);
        const double edgeLen = len3(sub(s.verts[a], s.verts[b]));
        if (edgeLen <= 0.0) continue;
        // Check all pairs of faces sharing this edge.
        for (std::size_t i = 0; i < refs.size(); ++i) {
            for (std::size_t j = i + 1; j < refs.size(); ++j) {
                const std::uint32_t c1 = refs[i].thirdV;
                const std::uint32_t c2 = refs[j].thirdV;
                const double sep = len3(sub(s.verts[c1], s.verts[c2]));
                if (sep <= kVertexTol * edgeLen) {
                    folds.push_back(k);
                    break; // one overlapping pair per edge is enough
                }
            }
        }
    }
    return folds;
}

// Repair overlapping faces by removing one face from each overlapping pair.
// For duplicate triangles (same 3 vertices), removing one copy leaves the
// other covering the same area with all edges still 2-manifold.
SurfaceMesh repairFolds(const SurfaceMesh& s,
                               const std::vector<std::uint64_t>& foldEdges);

} // namespace fix_edge_folds_detail

// Top-level Fix Edge Folds stage.
FixEdgeFoldsResult fixEdgeFoldsStage(
    const SurfaceMesh& s, const TriIndex& origIndex, const SizeField& sizes,
    const RemeshLimits& lim);

} // namespace meshgen
