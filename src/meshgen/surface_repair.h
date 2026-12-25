#pragma once

// STL-soup repair before meshing: weld coincident vertices, drop degenerate
// and duplicate triangles, make the winding consistently outward, fill small
// holes and report self-intersections. Every action is counted, and the
// caller decides whether a repaired surface is good enough to mesh.

#include "meshgen/classify3d.h"
#include "meshgen/surface.h"
#include "meshgen/triangle_quality.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace meshgen {

struct RepairLimits {
    double weldRelTol = 1e-6;        // x bbox diagonal
    int maxHoleEdges = 64;
    double maxHoleDiagFactor = 0.02; // x bbox diagonal
};

struct RepairReport {
    std::size_t weldedVertices = 0;
    std::size_t removedDegenerate = 0;
    std::size_t flippedComponents = 0;
    std::size_t holesFilled = 0;
    std::size_t holesRefused = 0;
    std::size_t selfIntersectingPairs = 0;
    bool changed = false;
    bool watertight = false;
    std::string summary; // "welded 12, flipped 1 component, filled 1 hole"
};

namespace repair_detail {

using ::meshgen::bboxDiagonal;

using ::meshgen::triangleArea;

double signedTriangleVolume(const std::array<double, 3>& a,
                                   const std::array<double, 3>& b,
                                   const std::array<double, 3>& c);

struct VertexKey {
    std::int64_t x, y, z;
    bool operator==(const VertexKey& o) const { return x == o.x && y == o.y && z == o.z; }
};
struct VertexKeyHash {
    std::size_t operator()(const VertexKey& k) const {
        std::uint64_t h = static_cast<std::uint64_t>(k.x + 0x9e3779b97f4a7c15ULL);
        h ^= static_cast<std::uint64_t>(k.y + 0x9e3779b97f4a7c15ULL) + (h << 6) + (h >> 2);
        h ^= static_cast<std::uint64_t>(k.z + 0x9e3779b97f4a7c15ULL) + (h << 6) + (h >> 2);
        return static_cast<std::size_t>(h);
    }
};

bool pointInTriangleInterior(const std::array<double, 3>& p,
                                    const std::array<double, 3>& a,
                                    const std::array<double, 3>& b,
                                    const std::array<double, 3>& c);

// True when the open segment p->q crosses the triangle's interior. Edges that
// only touch a shared vertex or edge do not count.
bool segmentCrossesTriangle(const std::array<double, 3>& p,
                                   const std::array<double, 3>& q,
                                   const std::array<double, 3>& a,
                                   const std::array<double, 3>& b,
                                   const std::array<double, 3>& c);

bool trianglesCross(const std::array<double, 3>* t1, const std::array<double, 3>* t2);

bool sharesVertex(const std::array<std::uint32_t, 3>& a,
                         const std::array<std::uint32_t, 3>& b);

// Ear-clipping triangulation of a simple loop (vertex ids in patch
// orientation). Projects to the dominant plane of the loop normal.
// Returns false when no ear exists (degenerate/self-intersecting loop),
// in which case the caller refuses the hole instead of emitting an
// overlapping fan patch.
bool earClipLoop(const std::vector<std::array<double, 3>>& verts,
                        const std::vector<std::uint32_t>& loopIn,
                        std::vector<std::array<std::uint32_t, 3>>& outTris);

} // namespace repair_detail

// Report-only capped count of intersecting triangle pairs (no welding/repair).
// Pairs sharing a vertex/edge are excluded (they touch, not cross); the count
// is capped at 8 like the repair report. Used by stage reports to answer
// "no intersections found".
inline std::size_t countSelfIntersections(const SurfaceMesh& surface) {
    if (surface.tris.size() < 2) return 0;
    const TriIndex index(surface);
    constexpr std::size_t kCap = 8;
    std::size_t count = 0;
    for (std::size_t i = 0; i < surface.tris.size() && count < kCap; ++i) {
        const auto& t = surface.tris[i];
        std::array<double, 3> mn = surface.verts[t[0]];
        std::array<double, 3> mx = mn;
        for (int k = 1; k < 3; ++k) {
            const auto& p = surface.verts[t[static_cast<std::size_t>(k)]];
            for (int d = 0; d < 3; ++d) {
                mn[static_cast<std::size_t>(d)] = std::min(mn[static_cast<std::size_t>(d)], p[d]);
                mx[static_cast<std::size_t>(d)] = std::max(mx[static_cast<std::size_t>(d)], p[d]);
            }
        }
        for (const auto j : index.candidates(mn, mx)) {
            if (j <= i) continue;
            const auto& u = surface.tris[j];
            if (repair_detail::sharesVertex(t, u)) continue;
            std::array<double, 3> tri1[3], tri2[3];
            for (int k = 0; k < 3; ++k) {
                tri1[k] = surface.verts[t[static_cast<std::size_t>(k)]];
                tri2[k] = surface.verts[u[static_cast<std::size_t>(k)]];
            }
            if (repair_detail::trianglesCross(tri1, tri2)) {
                ++count;
                break;
            }
        }
    }
    return count;
}

RepairReport repairSurface(SurfaceMesh& surface, const RepairLimits& limits = {});

} // namespace meshgen
