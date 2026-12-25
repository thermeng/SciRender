#pragma once

// Feature-preserving surface remesh: split long edges, collapse short
// edges, flip for minimum angle, tangential smoothing — projecting every
// moved vertex back to the closest point on the input surface after each
// phase. The geometry never changes (deviation ~0 by construction); only
// the triangulation moves toward the size field's target edge length.
// Connectivity is rebuilt between phases (HalfEdgeIndex) rather than
// maintained dynamically.

#include "meshgen/classify3d.h"
#include "meshgen/edge_key.h"
#include "meshgen/size_field.h"
#include "meshgen/surface.h"
#include "meshgen/surface_halfedge.h"
#include "meshgen/surface_repair.h"
#include "meshgen/triangle_quality.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace meshgen {

enum class Phase : unsigned {
    Split = 1u,
    Collapse = 2u,
    Flip = 4u,
    Smooth = 8u,
};
constexpr unsigned kAllPhases =
    static_cast<unsigned>(Phase::Split) | static_cast<unsigned>(Phase::Collapse) |
    static_cast<unsigned>(Phase::Flip) | static_cast<unsigned>(Phase::Smooth);

struct RemeshLimits {
    double splitFactor = 1.3;    // split edges longer than splitFactor * h
    double collapseFactor = 0.7; // collapse edges shorter than collapseFactor * h
    double surfaceGrowthRate = 1.0; // grading pass: split an edge longer than
                                   // this x its adjacent quad's longest perimeter
                                   // edge; 1.0 = off (growth 1.3)
    double minFaceQuality = 0.0;    // 2r/R target for quality flips/cleanup;
                                   // 0 = off (default: min-angle-only flips)
    bool strictMinFaceQuality = false; // final ok=false when sub-quality remains
    double coarsenFactor = 2.0;     // cleanup: collapse edges longer than
                                   // coarsenFactor * local h (>1)
    bool useFixEdgeFolds = true;    // stage 1/7: Fix Edge Folds (on by default)
    bool useThinSurface = true;     // stage 5/7: Thin Surface Processing (on by default)
    bool useCurveRemesh = true;     // stage 5/7: Curve Remeshing (on by default)
    double minAngleDeg = 20.0;   // outcome target, asserted by tests
    double minAngleFloorDeg = 5.0; // hard floor: never CREATE a triangle below this (anti-degenerate/sliver)
    double featureAngleDeg = 45.0;
    int iterations = 5;
    double maxAreaDrift = 1e-2; // ok requires area drift <= this fraction
};

struct RemeshReport {
    std::size_t splits = 0;
    std::size_t collapses = 0;
    std::size_t flips = 0;
    double areaBefore = 0.0;
    double areaAfter = 0.0;
    double minAngleBeforeDeg = 0.0;
    double minAngleAfterDeg = 0.0;
    // Triangle-quality counts for the OUTPUT surface (the input surface when
    // the remesh failed and rolled back): triangles whose minimum interior
    // angle is below minAngleFloorDeg / below 10 degrees. Surface quality is
    // reported, not gated: `ok` remains watertight + area drift only.
    std::size_t subFloorTriangles = 0;
    std::size_t sub10Triangles = 0;
    // 2r/R quality report for the output surface (input on rollback), matching
    // the Delaunay report. Reported, not gated.
    double worstFaceQuality = 0.0;
    std::size_t subQualityTriangles = 0;
    QualityHistogram qualityHistogram{};
    std::size_t selfIntersectingPairs = 0;
    double maxDeviation = 0.0;
    // Surface-grading pass metrics (0 when the grading stage is disabled or
    // growth is 1.0/off). `gradingSplits` are the splits performed by the
    // grading pass; `maxNeighborEdgeRatio` is the worst edge/adjacent-quad
    // perimeter ratio after grading (feature/boundary edges excluded).
    std::size_t gradingSplits = 0;
    double maxNeighborEdgeRatio = 0.0;
    bool ok = false;
    std::string error;
};

namespace remesh_detail {

using geom::Pt;
using geom::sub;
using geom::dot3;
using geom::cross3;
using geom::len3;
using geom::edgeKey;
using geom::median;

inline Pt mid(const Pt& a, const Pt& b) { return {(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5, (a[2] + b[2]) * 0.5}; }
inline std::uint64_t edgeKey64(std::uint32_t a, std::uint32_t b) { return edgeKey(a, b); }
inline double edgeLen(const SurfaceMesh& s, std::uint32_t a, std::uint32_t b) {
    return len3(sub(s.verts[b], s.verts[a]));
}
inline Pt triNormal(const SurfaceMesh& s, const std::array<std::uint32_t, 3>& t) {
    return geom::triNormal(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
}
inline double totalArea(const SurfaceMesh& s) {
    double total = 0.0;
    for (const auto& t : s.tris)
        total += triangleArea(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
    return total;
}
inline std::vector<std::pair<std::uint32_t, std::uint32_t>> uniqueEdges(const SurfaceMesh& s) {
    // Collect every triangle edge as a (lo,hi) pair and sort-unique once: the
    // result is sorted anyway, so the intermediate hash set only added node
    // allocations (a closed manifold has ~1.5 edges per triangle).
    std::vector<std::pair<std::uint32_t, std::uint32_t>> out;
    out.reserve(s.tris.size() * 3);
    for (const auto& t : s.tris)
        for (int e = 0; e < 3; ++e) {
            std::uint32_t a = t[e], b = t[(e + 1) % 3];
            if (a > b) std::swap(a, b);
            out.emplace_back(a, b);
        }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}
// Smallest interior angle (degrees) of a triangle given its vertex positions.
using ::meshgen::triMinAngleDeg;
inline double minSurfaceAngleDeg(const SurfaceMesh& s) {
    if (s.tris.empty()) return 0.0;
    double best = 180.0;
    for (const auto& t : s.tris)
        for (int i = 0; i < 3; ++i)
            best = std::min(best, triMinAngleDeg(s.verts[t[i]], s.verts[t[(i + 1) % 3]],
                                               s.verts[t[(i + 2) % 3]]));
    return best;
}
// Counts of triangles with minimum interior angle below floorDeg / below
// 10 degrees (the sub-10 threshold is a fixed, limit-independent gauge).
inline std::pair<std::size_t, std::size_t> lowAngleCounts(const SurfaceMesh& s, double floorDeg) {
    std::size_t subFloor = 0, sub10 = 0;
    for (const auto& t : s.tris) {
        const double m = triMinAngleDeg(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
        if (m < floorDeg) ++subFloor;
        if (m < 10.0) ++sub10;
    }
    return {subFloor, sub10};
}
// Angle between two (unnormalized) normals, mirroring HalfEdgeIndex's
// dihedral definition: acos of the clamped unit dot; a degenerate (zero)
// normal counts as 90 degrees (conservative: treated like a crease).
inline double normalAngleDeg(const Pt& n1, const Pt& n2) {
    const double l1 = len3(n1), l2 = len3(n2);
    if (!(l1 > 0.0) || !(l2 > 0.0)) return 90.0;
    const double cs = std::clamp(dot3(n1, n2) / (l1 * l2), -1.0, 1.0);
    return std::acos(cs) * 180.0 / 3.14159265358979323846;
}
// Would flipping diagonal (a,b)->(c,d) (old tris t1/t2, new tris nt1 = the
// (a,c,d) side and nt2 = the (b,c,d) side) CREATE a feature-classified edge?
// Checks the new diagonal (nt1 vs nt2) and each perimeter edge against its
// outside neighbour: reports creation when the new dihedral exceeds
// featureAngleDeg while the old one did not. Without this guard a quality
// flip can manufacture ~90-degree "ring crease" edges on a smooth surface;
// HalfEdgeIndex then reclassifies them as features and every later phase
// (collapse/flip/smooth/Delaunay) freezes the slivers they belong to.
inline bool flipCreatesFeatureEdge(const SurfaceMesh& s, const HalfEdgeIndex& idx,
                                   std::uint32_t a, std::uint32_t b, std::uint32_t c,
                                   std::uint32_t d, std::uint32_t t1, std::uint32_t t2,
                                   const std::array<std::uint32_t, 3>& nt1,
                                   const std::array<std::uint32_t, 3>& nt2,
                                   double featureAngleDeg) {
    const Pt nn1 = triNormal(s, nt1);
    const Pt nn2 = triNormal(s, nt2);
    if (normalAngleDeg(nn1, nn2) > featureAngleDeg) return true; // new diagonal becomes a crease
    const Pt on1 = triNormal(s, s.tris[t1]);
    const Pt on2 = triNormal(s, s.tris[t2]);
    struct Perim { std::uint32_t u, v; const Pt* newN; const Pt* oldN; };
    const Perim perims[4] = {{a, c, &nn1, &on1}, {c, b, &nn2, &on1},
                             {b, d, &nn2, &on2}, {d, a, &nn1, &on2}};
    for (const auto& p : perims) {
        for (const auto ti : idx.edgeTriangles(p.u, p.v)) {
            if (ti == t1 || ti == t2) continue;
            const Pt neighN = triNormal(s, s.tris[ti]);
            if (normalAngleDeg(*p.newN, neighN) > featureAngleDeg &&
                normalAngleDeg(*p.oldN, neighN) <= featureAngleDeg)
                return true;
        }
    }
    return false;
}
inline SurfaceMesh compactMesh(const SurfaceMesh& s) {
    SurfaceMesh out;
    std::vector<int> remap(s.verts.size(), -1);
    for (const auto& t : s.tris) {
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
        std::array<std::uint32_t, 3> nt{};
        for (int i = 0; i < 3; ++i) {
            if (remap[t[i]] < 0) {
                remap[t[i]] = static_cast<int>(out.verts.size());
                out.verts.push_back(s.verts[t[i]]);
            }
            nt[i] = static_cast<std::uint32_t>(remap[t[i]]);
        }
        out.tris.push_back(nt);
    }
    return out;
}

// Split every edge longer than splitFactor*h at its projected midpoint.
// With SplitMode::Growth, split instead every edge longer than
// surfaceGrowthRate times the longest perimeter edge of its adjacent quad,
// but never below the local size-field target (the relative criterion can
// cascade otherwise); the same guards apply.
enum class SplitMode { Size, Growth };

std::pair<SurfaceMesh, std::vector<std::uint32_t>> splitPhase(
    SurfaceMesh cur, const TriIndex& origIndex, const SizeField& sizes,
    const RemeshLimits& lim, RemeshReport& rep, SplitMode mode = SplitMode::Size);

// Longest perimeter edge of the quad on each side of (a,b), ignoring feature
// edges and boundary/non-manifold edges. Used by the grading pass and to
// report how close the mesh is to the growth limit after grading.
inline double maxNeighborEdgeRatio(const SurfaceMesh& s, const RemeshLimits& lim) {
    const HalfEdgeIndex idx(s, {lim.featureAngleDeg});
    double maxRatio = 0.0;
    for (const auto& [a, b] : uniqueEdges(s)) {
        if (idx.isFeatureEdge(a, b)) continue;
        const auto& tris = idx.edgeTriangles(a, b);
        if (tris.size() != 2) continue;
        std::uint32_t c = 0, d = 0;
        bool hc = false, hd = false;
        for (auto v : s.tris[tris[0]]) if (v != a && v != b) { c = v; hc = true; }
        for (auto v : s.tris[tris[1]]) if (v != a && v != b) { d = v; hd = true; }
        if (!hc || !hd) continue;
        const double neighborMax = std::max({edgeLen(s, a, c), edgeLen(s, c, b),
                                            edgeLen(s, b, d), edgeLen(s, d, a)});
        if (!(neighborMax > 0.0) || !std::isfinite(neighborMax)) continue;
        maxRatio = std::max(maxRatio, edgeLen(s, a, b) / neighborMax);
    }
    return maxRatio;
}

struct GradingPassResult {
    SurfaceMesh mesh;
    std::size_t splits = 0;
    double maxNeighborEdgeRatio = 0.0;
    bool active = false;
};

// grading pass: split interior edges whose length exceeds
// `surfaceGrowthRate` times the longest perimeter edge of the adjacent quad,
// using the same coincident/sub-floor/right-angle guards as the size split
// and never splitting below the local size-field target. Feature edges are
// never split. Runs full passes until stable (or maxPasses); a second pass on
// an already-graded mesh is a no-op. growth <=1 disables the pass and returns
// the input unchanged.
GradingPassResult gradingPass(const SurfaceMesh& cur, const TriIndex& origIndex,
                                    const SizeField& sizes, const RemeshLimits& lim,
                                    int maxPasses = 8);

// Collapse short non-feature edges between non-feature vertices (a
// ruling: feature vertices are never collapsed — they may only be split
// along the feature), except extremely tiny edges (< 5% of local size),
// which collapse regardless of feature involvement: near-duplicate pairs
// on a sharp edge (e.g. trailing-edge stations) otherwise survive every
// pass as needle strips. The link condition likewise tolerates extra
// common neighbours that are themselves tiny-cluster members. Vertices
// created by this iteration's split phase are ineligible as a pair, so a
// just-split edge cannot immediately collapse back.
SurfaceMesh collapsePhase(SurfaceMesh cur, const TriIndex& origIndex,
                                 const SizeField& sizes, const RemeshLimits& lim,
                                 const std::vector<std::uint32_t>& justSplit,
                                 RemeshReport& rep);

// One cleanup batch: collapse edges LONGER than coarsenFactor * local h when
// the link condition and the collapse target guards pass and every affected
// triangle stays at/above minAngleFloorDeg and (when active) minFaceQuality.
// Feature edges/vertices are never collapsed. The caller repeats until stable
// or maxPasses; this single batch is the unit the staged driver reports.
inline SurfaceMesh cleanupPass(const SurfaceMesh& cur, const TriIndex& origIndex,
                              const SizeField& sizes, const RemeshLimits& lim,
                              RemeshReport& rep) {
    if (!(lim.coarsenFactor > 1.0)) return cur;
    const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
    struct Cand {
        double len;
        std::uint32_t a, b;
    };
    std::vector<Cand> cand;
    for (const auto& [a, b] : uniqueEdges(cur)) {
        if (idx.isFeatureEdge(a, b) || idx.isFeatureVertex(a) || idx.isFeatureVertex(b))
            continue;
        const double len = edgeLen(cur, a, b);
        const double hLocal = sizes.sizeAt(mid(cur.verts[a], cur.verts[b]));
        if (len > lim.coarsenFactor * hLocal) cand.push_back({len, a, b});
    }
    // Longest first: coarsening prefers the most oversized edges.
    std::sort(cand.begin(), cand.end(),
              [](const Cand& x, const Cand& y) { return x.len > y.len; });

    std::vector<std::array<std::uint32_t, 3>> tris = cur.tris;
    std::vector<char> triAlive(tris.size(), 1);
    std::vector<Pt> verts = cur.verts;
    std::vector<std::vector<int>> vertTris(verts.size());
    for (std::size_t ti = 0; ti < tris.size(); ++ti)
        for (const auto v : tris[ti]) vertTris[v].push_back(static_cast<int>(ti));
    std::vector<char> removed(cur.verts.size(), 0);
    std::size_t aliveTris = tris.size();
    const double originalArea = totalArea(cur);
    double currentArea = originalArea;
    std::vector<int> incident;
    std::vector<std::uint32_t> na, nb, opp, common;
    na.reserve(64);
    nb.reserve(64);
    opp.reserve(64);
    common.reserve(64);
    auto dedupeSorted = [](std::vector<std::uint32_t>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    };
    for (const auto& c : cand) {
        const std::uint32_t a = c.a, b = c.b;
        if (removed[a] || removed[b]) continue;
        incident.clear();
        for (const int ti : vertTris[a])
            if (triAlive[static_cast<std::size_t>(ti)]) incident.push_back(ti);
        for (const int ti : vertTris[b])
            if (triAlive[static_cast<std::size_t>(ti)]) incident.push_back(ti);
        std::sort(incident.begin(), incident.end());
        incident.erase(std::unique(incident.begin(), incident.end()), incident.end());
        na.clear();
        nb.clear();
        opp.clear();
        int edgeTris = 0;
        for (const int ti : incident) {
            const auto& t = tris[static_cast<std::size_t>(ti)];
            const bool ha = t[0] == a || t[1] == a || t[2] == a;
            const bool hb = t[0] == b || t[1] == b || t[2] == b;
            if (ha && hb) {
                ++edgeTris;
                for (const auto v : t)
                    if (v != a && v != b) opp.push_back(v);
            }
            if (ha)
                for (const auto v : t)
                    if (v != a) na.push_back(v);
            if (hb)
                for (const auto v : t)
                    if (v != b) nb.push_back(v);
        }
        dedupeSorted(na);
        dedupeSorted(nb);
        dedupeSorted(opp);
        common.clear();
        std::set_intersection(na.begin(), na.end(), nb.begin(), nb.end(),
                              std::back_inserter(common));
        if (edgeTris != 2 || common != opp) continue;
        const Pt target = origIndex.closestPoint(mid(verts[a], verts[b]));
        // Guard every affected triangle: no inversion, no newly created
        // sub-floor triangle, and (when active) no triangle below the 2r/R
        // target. Already-bad triangles may be improved but must stay at/above
        // the thresholds to accept the collapse.
        bool bad = false;
        double beforeSum = 0.0, afterSum = 0.0;
        for (const int ti : incident) {
            const auto& t = tris[static_cast<std::size_t>(ti)];
            const bool hasA = t[0] == a || t[1] == a || t[2] == a;
            const bool hasB = t[0] == b || t[1] == b || t[2] == b;
            if (hasA && hasB) {
                beforeSum += repair_detail::triangleArea(verts[t[0]], verts[t[1]], verts[t[2]]);
                continue; // dropped by the collapse
            }
            if (!hasA && !hasB) continue;
            Pt op[3] = {verts[t[0]], verts[t[1]], verts[t[2]]};
            Pt np[3] = {op[0], op[1], op[2]};
            for (int k = 0; k < 3; ++k)
                if (t[static_cast<std::size_t>(k)] == a || t[static_cast<std::size_t>(k)] == b)
                    np[k] = target;
            beforeSum += repair_detail::triangleArea(op[0], op[1], op[2]);
            afterSum += repair_detail::triangleArea(np[0], np[1], np[2]);
            const Pt oldN = cross3(sub(op[1], op[0]), sub(op[2], op[0]));
            const Pt newN = cross3(sub(np[1], np[0]), sub(np[2], np[0]));
            if (dot3(oldN, newN) <= 0.0 || len3(newN) <= 0.0) {
                bad = true;
                break;
            }
            if (triMinAngleDeg(np[0], np[1], np[2]) < lim.minAngleFloorDeg - 1e-12) {
                bad = true;
                break;
            }
            if (lim.minFaceQuality > 0.0 &&
                triangleQuality2rR(np[0], np[1], np[2]) < lim.minFaceQuality - 1e-12) {
                bad = true;
                break;
            }
        }
        if (bad) continue;
        // Cumulative area guard: a cleanup pass coarsens, it does not reshape.
        // Skip collapses that would push the stage area drift beyond 1%.
        const double delta = afterSum - beforeSum;
        if (std::fabs(currentArea + delta - originalArea) / originalArea > 0.01)
            continue;
        // Never collapse a closed mesh down to a sliver/empty result: keep at
        // least a tetrahedron (4 triangles) after the batch. Without this a
        // uniform coarse mesh can collapse every edge in one batch.
        if (aliveTris < 6) continue;
        verts[a] = target;
        removed[b] = 1;
        ++rep.collapses;
        aliveTris -= 2;
        currentArea += delta;
        for (const int ti : incident) {
            auto& t = tris[static_cast<std::size_t>(ti)];
            const bool hasA = t[0] == a || t[1] == a || t[2] == a;
            const bool hasB = t[0] == b || t[1] == b || t[2] == b;
            if (hasA && hasB) {
                triAlive[static_cast<std::size_t>(ti)] = 0;
                continue;
            }
            if (hasB) {
                for (auto& x : t)
                    if (x == b) x = a;
                if (std::find(vertTris[a].begin(), vertTris[a].end(), ti) == vertTris[a].end())
                    vertTris[a].push_back(ti);
            }
        }
    }
    SurfaceMesh out;
    out.verts = std::move(verts);
    for (std::size_t ti = 0; ti < tris.size(); ++ti)
        if (triAlive[ti]) out.tris.push_back(tris[ti]);
    return compactMesh(out);
}

// Repeated cleanup coarsening up to maxPasses (or until no collapse).
// The area guard is cumulative across batches: each batch is limited to 1%
// drift, and a batch that would push the total past 1% is rolled back so the
// coarsening coarsens without reshaping the surface.
SurfaceMesh cleanupPhase(const SurfaceMesh& cur, const TriIndex& origIndex,
                                const SizeField& sizes, const RemeshLimits& lim,
                                RemeshReport& rep, int maxPasses = 8);

SurfaceMesh flipPhase(SurfaceMesh cur, const RemeshLimits& lim, RemeshReport& rep);

SurfaceMesh smoothPhase(SurfaceMesh cur, const TriIndex& origIndex,
                               const RemeshLimits& lim);

// Apply a subset of the regularization phases in canonical order
// (split -> collapse -> flip -> smooth). `mask` is a combination of
// meshgen::Phase values. Counts accumulate in `rep`; the caller owns
// rollback/best-stage decisions.
SurfaceMesh applyRemeshPhases(SurfaceMesh cur, const TriIndex& origIndex,
                                     const SizeField& sizes, const RemeshLimits& lim,
                                     unsigned mask, RemeshReport& rep);

} // namespace remesh_detail

RemeshReport remeshSurface(SurfaceMesh& surf, const SizeField& sizes,
                                  const RemeshLimits& lim = {});

} // namespace meshgen
