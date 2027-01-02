#pragma once

// Internal implementation header for surface remeshing: the phase engine,
// its helpers, and the stage contract shared by the driver and the stage
// modules. Deliberately not part of the public surface_remesh.h seam:
// callers (mesher_service, UI, tools) include surface_remesh.h and call one
// entry point; only the module itself and white-box tests include this.

#include "meshgen/surface_remesh.h"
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
            const auto& nt = s.tris[ti];
            bool hasU = false, hasV = false;
            for (const auto vtx : nt) {
                if (vtx == p.u) hasU = true;
                if (vtx == p.v) hasV = true;
            }
            if (!hasU || !hasV) continue; // stale index entry after a prior flip
            const Pt neighN = triNormal(s, nt);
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
// gradationRate times the longest perimeter edge of its adjacent quad,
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
// `gradationRate` times the longest perimeter edge of the adjacent quad,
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
// the link condition and the collapse target guards pass and no affected
// triangle is flipped or pushed below minAngleFloorDeg / minFaceQuality when it
// was at/above that threshold before. Feature edges/vertices are never
// collapsed. The caller repeats until stable or maxPasses; this single batch
// is the unit the staged driver reports.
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
    if (!(originalArea > 0.0)) return cur;
    const double maxDrift = (std::isfinite(lim.maxAreaDrift) && lim.maxAreaDrift >= 0.0)
                                ? lim.maxAreaDrift
                                : 0.01;
    double currentArea = originalArea;
    // Same tiny/cluster tolerance as collapsePhase: near-duplicate vertices
    // near the size floor must not block the link condition.
    const double floor = sizes.hFloor();
    const double tinyFloor = 0.1 * floor;
    auto linkOk = [&](const std::vector<std::uint32_t>& common,
                      const std::vector<std::uint32_t>& opp, std::uint32_t a, std::uint32_t b,
                      const std::vector<Pt>& verts, double hLocal) {
        const double tinyTol = std::max(0.05 * hLocal,
                                        (hLocal <= 2.0 * floor) ? tinyFloor : 0.0);
        const double tiny2 = tinyTol * tinyTol;
        for (const auto x : common) {
            if (std::binary_search(opp.begin(), opp.end(), x)) continue;
            auto nearPt = [&](const Pt& P, const Pt& Q) {
                double s = 0.0;
                for (int d = 0; d < 3; ++d) { const double e = P[d] - Q[d]; s += e * e; }
                return s < tiny2;
            };
            if (!nearPt(verts[x], verts[a]) && !nearPt(verts[x], verts[b])) return false;
        }
        return true;
    };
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
        const double hLocalExec = sizes.sizeAt(mid(verts[a], verts[b]));
        if (edgeTris != 2 || !linkOk(common, opp, a, b, verts, hLocalExec)) continue;
        const Pt target = origIndex.closestPoint(mid(verts[a], verts[b]));
        // Guard every affected triangle: no inversion, no newly-created
        // sub-floor triangle, and (when active) no newly-created sub-quality
        // triangle. Triangles already below a threshold may improve but are not
        // blocked just for staying below it (same policy as collapsePhase).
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
            const double beforeMin = triMinAngleDeg(op[0], op[1], op[2]);
            const double afterMin = triMinAngleDeg(np[0], np[1], np[2]);
            if (beforeMin >= lim.minAngleFloorDeg && afterMin < lim.minAngleFloorDeg - 1e-12) {
                bad = true;
                break;
            }
            if (lim.minFaceQuality > 0.0) {
                const double beforeQ = triangleQuality2rR(op[0], op[1], op[2]);
                const double afterQ = triangleQuality2rR(np[0], np[1], np[2]);
                if (beforeQ >= lim.minFaceQuality - 1e-12 && afterQ < lim.minFaceQuality - 1e-12) {
                    bad = true;
                    break;
                }
            }
        }
        if (bad) continue;
        // Cumulative area guard: a cleanup pass coarsens, it does not reshape.
        // Skip collapses that would push the stage area drift beyond the limit.
        const double delta = afterSum - beforeSum;
        if (std::fabs(currentArea + delta - originalArea) / originalArea > maxDrift)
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

// Bounded smooth loop for the staged quality stage: repeats the single
// tangential-Laplacian smoothPhase pass until the quality metrics plateau
// (worst 2r/R and min-angle deltas below eps for two consecutive iterations),
// motion stops entirely, or lim.smoothMaxIterations is reached. All
// smoothPhase guards apply on every iteration.
struct SmoothConvergence {
    SurfaceMesh mesh;
    int iterations = 0;
    std::string stopReason; // plateau / zero-motion / cap / no-change
    double deltaWorstQ = 0.0;       // final-iteration worstQ change
    double deltaMinAngleDeg = 0.0;  // final-iteration min-angle change
    double maxDisplacement = 0.0;   // largest vertex move in the final iteration
};

SmoothConvergence smoothPhaseConverged(SurfaceMesh cur, const TriIndex& origIndex,
                                       const RemeshLimits& lim);

// Targeted surface quality improvement:
// sweeps moving each non-feature vertex toward its neighbor centroid
// (tangential, projected to the original surface), accepting a move only
// when the worst incident-triangle quality (2r/R) strictly improves and
// normal/angle guards pass. Stops at targetWorstQ, on no moves, or cap.
void surfaceSmoothImprove(SurfaceMesh& cur, const TriIndex& origIndex,
                          const RemeshLimits& lim, double targetWorstQ, int maxSweeps);

// Apply a subset of the regularization phases in canonical order
// (split -> collapse -> flip -> smooth). `mask` is a combination of
// meshgen::Phase values. Counts accumulate in `rep`; the caller owns
// rollback/best-stage decisions.
SurfaceMesh applyRemeshPhases(SurfaceMesh cur, const TriIndex& origIndex,
                                     const SizeField& sizes, const RemeshLimits& lim,
                                     unsigned mask, RemeshReport& rep);

// Single internal contract for the optional pipeline stages (edge-fold
// repair, thin-surface coarsening, curve remeshing). The staged driver
// and the stage modules speak only this, so a stage never reaches into
// remesh_detail helpers directly and every stage reports through one
// shape; stage-specific metrics ride along in the result.
struct RemeshStageInput {
    const SurfaceMesh& mesh;
    const TriIndex& origIndex;
    const SizeField& sizes;
    const RemeshLimits& lim;
};

struct RemeshStageResult {
    SurfaceMesh mesh;                 // unchanged when the stage skips
    RemeshReport counts;              // ops performed by the stage
    bool ok = false;
    std::string error;
    // Stage-specific metrics (zero when not applicable); the staged
    // driver copies these into RemeshStageReport.
    std::size_t foldFacesFixed = 0;
    std::size_t numFlatSurfs = 0;
    std::size_t numStepSurfs = 0;
    std::size_t numFlatSurfsRemoved = 0;
    std::size_t numStepSurfsRemoved = 0;
    bool ran = false;
    std::size_t curveChainsProcessed = 0;
    std::size_t vertsAdded = 0;
    double areaDrift = 0.0;
    bool watertight = false;
};

} // namespace remesh_detail

// The contract is used at meshgen scope by the driver and the stage
// translation units; the types/implementations live in remesh_detail.
using remesh_detail::RemeshStageInput;
using remesh_detail::RemeshStageResult;

RemeshStageResult runFixEdgeFoldsStage(const RemeshStageInput& in);
RemeshStageResult runThinSurfaceStage(const RemeshStageInput& in);
RemeshStageResult runCurveRemeshStage(const RemeshStageInput& in);

} // namespace meshgen
