#include "meshgen/surface_remesh.h"
#include "meshgen/remesh_engine.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace meshgen {

namespace remesh_detail {

SurfaceMesh applyRemeshPhases(SurfaceMesh cur, const TriIndex& origIndex,
                                     const SizeField& sizes, const RemeshLimits& lim,
                                     unsigned mask, RemeshReport& rep) {
    std::vector<std::uint32_t> justSplit;
    if (mask & static_cast<unsigned>(Phase::Split)) {
        auto [split, newVerts] = splitPhase(std::move(cur), origIndex, sizes, lim, rep);
        cur = std::move(split);
        justSplit = std::move(newVerts);
    }
    if (mask & static_cast<unsigned>(Phase::Collapse))
        cur = collapsePhase(std::move(cur), origIndex, sizes, lim, justSplit, rep);
    if (mask & static_cast<unsigned>(Phase::Flip))
        cur = flipPhase(std::move(cur), lim, rep);
    if (mask & static_cast<unsigned>(Phase::Smooth))
        cur = smoothPhase(std::move(cur), origIndex, lim);
    return cur;
}
SurfaceMesh smoothPhase(SurfaceMesh cur, const TriIndex& origIndex,
                               const RemeshLimits& lim) {
    const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
    SurfaceMesh out = cur;
    // Incident-triangle data that does not depend on the candidate position:
    // the old normal (and its length) and the triangle's current min angle.
    // Both attempts below used to rebuild this per triangle; it changes only
    // when a vertex moves, so it is computed once per vertex.
    struct IncTri {
        std::array<std::uint32_t, 3> t;
        Pt oldN;
        double oldNLen;
        double beforeMin;
    };
    std::vector<IncTri> inc;
    for (std::size_t v = 0; v < cur.verts.size(); ++v) {
        if (idx.isFeatureVertex(v)) continue;
        const auto& nbrs = idx.vertexNeighbours(v);
        if (nbrs.empty()) continue;
        Pt centroid{0.0, 0.0, 0.0};
        for (const auto u : nbrs)
            for (int k = 0; k < 3; ++k) centroid[static_cast<std::size_t>(k)] += cur.verts[u][static_cast<std::size_t>(k)];
        for (int k = 0; k < 3; ++k) centroid[static_cast<std::size_t>(k)] /= static_cast<double>(nbrs.size());
        inc.clear();
        for (const auto ti : idx.vertexTriangles(v)) {
            IncTri it;
            it.t = cur.tris[ti];
            it.oldN = triNormal(cur, it.t);
            it.oldNLen = len3(it.oldN);
            it.beforeMin = triMinAngleDeg(cur.verts[it.t[0]], cur.verts[it.t[1]], cur.verts[it.t[2]]);
            inc.push_back(it);
        }
        Pt n{0.0, 0.0, 0.0};
        for (const auto& it : inc)
            for (int k = 0; k < 3; ++k) n[static_cast<std::size_t>(k)] += it.oldN[static_cast<std::size_t>(k)];
        const double nl = len3(n);
        if (nl <= 0.0) continue;
        for (double& x : n) x /= nl;
        Pt move = sub(centroid, cur.verts[v]);
        const double dn = dot3(move, n);
        for (int k = 0; k < 3; ++k) {
            const std::size_t kk = static_cast<std::size_t>(k);
            move[kk] -= dn * n[kk];
        }
        // Primary step, then a damped fallback: when the full 0.25 move is
        // rejected by the normal/angle guards (e.g. a gently curved vertex whose
        // full Laplacian step would dip an incident triangle), try a smaller
        // 0.10 move so the region can still make safe incremental progress.
        auto attempt = [&](double scale, Pt& outCand) -> bool {
            Pt c = cur.verts[v];
            for (int k = 0; k < 3; ++k) c[static_cast<std::size_t>(k)] += scale * move[static_cast<std::size_t>(k)];
            c = origIndex.closestPoint(c);
            for (const auto& it : inc) {
                Pt p0 = cur.verts[it.t[0]], p1 = cur.verts[it.t[1]], p2 = cur.verts[it.t[2]];
                if (it.t[0] == v) p0 = c;
                if (it.t[1] == v) p1 = c;
                if (it.t[2] == v) p2 = c;
                const Pt newN = cross3(sub(p1, p0), sub(p2, p0));
                const double newNLen = len3(newN);
                const double afterMin = triMinAngleDeg(p0, p1, p2);
                if (newNLen <= 0.0 || (it.oldNLen > 0.0 && newNLen <= 1e-12 * it.oldNLen) || dot3(it.oldN, newN) <= 0.0)
                    return false;
                if (it.beforeMin < lim.minAngleDeg) {
                    if (afterMin < it.beforeMin - 1e-12) return false;
                } else if (afterMin < lim.minAngleDeg) {
                    return false;
                }
            }
            outCand = c;
            return true;
        };
        Pt cand;
        if (!attempt(0.25, cand) && !attempt(0.10, cand)) continue; // rejected; leave vertex
        out.verts[v] = cand;
    }
    return out;
}
SmoothConvergence smoothPhaseConverged(SurfaceMesh cur, const TriIndex& origIndex,
                                       const RemeshLimits& lim) {
    // MW-P1-2B: bounded inner smoothing loop (quality stage only). Each
    // iteration is one guarded smoothPhase pass; convergence is judged on
    // the global quality residuals (worst 2r/R, min angle) plus exact
    // zero-motion, with lim.smoothMaxIterations as the hard cap.
    constexpr double kPlateauEpsWorstQ = 1e-4;
    constexpr double kPlateauEpsMinAngleDeg = 1e-2;
    constexpr int kPlateauRuns = 2; // consecutive sub-eps iterations to plateau
    SmoothConvergence out;
    const int cap = lim.smoothMaxIterations > 0 ? lim.smoothMaxIterations : 1;
    double prevWorstQ = 0.0, prevMinAngle = 0.0;
    bool havePrev = false;
    int plateauRuns = 0;
    for (int it = 0; it < cap; ++it) {
        SurfaceMesh next = smoothPhase(cur, origIndex, lim);
        double maxDisp = 0.0;
        if (next.verts.size() == cur.verts.size()) {
            for (std::size_t i = 0; i < cur.verts.size(); ++i) {
                const Pt d = sub(next.verts[i], cur.verts[i]);
                maxDisp = std::max(maxDisp, len3(d));
            }
        }
        const double worstQ = assessSurfaceQuality(next, lim.minFaceQuality).worst;
        const double minAngle = minSurfaceAngleDeg(next);
        out.iterations = it + 1;
        out.maxDisplacement = maxDisp;
        cur = std::move(next);
        if (havePrev) {
            out.deltaWorstQ = worstQ - prevWorstQ;
            out.deltaMinAngleDeg = minAngle - prevMinAngle;
        }
        if (maxDisp == 0.0) {
            out.stopReason = "zero-motion";
            break;
        }
        if (havePrev && std::abs(out.deltaWorstQ) < kPlateauEpsWorstQ &&
            std::abs(out.deltaMinAngleDeg) < kPlateauEpsMinAngleDeg) {
            if (++plateauRuns >= kPlateauRuns) {
                out.stopReason = "plateau";
                break;
            }
        } else {
            plateauRuns = 0;
        }
        prevWorstQ = worstQ;
        prevMinAngle = minAngle;
        havePrev = true;
    }
    if (out.stopReason.empty()) out.stopReason = "cap";
    out.mesh = std::move(cur);
    return out;
}

void surfaceSmoothImprove(SurfaceMesh& cur, const TriIndex& origIndex,
                          const RemeshLimits& lim, double targetWorstQ, int maxSweeps) {
    if (maxSweeps <= 0 || cur.tris.empty()) return;
    for (int sweep = 0; sweep < maxSweeps; ++sweep) {
        if (assessSurfaceQuality(cur, 0.0).worst >= targetWorstQ) break;
        const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
        std::size_t moved = 0;
        for (std::size_t v = 0; v < cur.verts.size(); ++v) {
            if (idx.isFeatureVertex(v)) continue;
            const auto& nbrs = idx.vertexNeighbours(v);
            const auto& incTris = idx.vertexTriangles(v);
            if (nbrs.empty() || incTris.empty()) continue;
            double minBefore = std::numeric_limits<double>::infinity();
            Pt nSum{0.0, 0.0, 0.0};
            struct Inc {
                std::array<std::uint32_t, 3> t;
                Pt oldN;
                double oldNLen;
                double beforeMin;
            };
            std::vector<Inc> inc;
            inc.reserve(incTris.size());
            for (const auto ti : incTris) {
                const auto& t = cur.tris[ti];
                Inc it;
                it.t = t;
                it.oldN = triNormal(cur, t);
                it.oldNLen = len3(it.oldN);
                it.beforeMin = triMinAngleDeg(cur.verts[t[0]], cur.verts[t[1]], cur.verts[t[2]]);
                minBefore = std::min(minBefore,
                                     triangleQuality2rR(cur.verts[t[0]], cur.verts[t[1]], cur.verts[t[2]]));
                for (int k = 0; k < 3; ++k)
                    nSum[static_cast<std::size_t>(k)] += it.oldN[static_cast<std::size_t>(k)];
                inc.push_back(it);
            }
            const double nl = len3(nSum);
            if (!(nl > 0.0)) continue;
            Pt nrm{nSum[0] / nl, nSum[1] / nl, nSum[2] / nl};
            Pt cen{0.0, 0.0, 0.0};
            for (const auto u : nbrs)
                for (int k = 0; k < 3; ++k)
                    cen[static_cast<std::size_t>(k)] += cur.verts[u][static_cast<std::size_t>(k)];
            for (double& x : cen) x /= static_cast<double>(nbrs.size());
            Pt cand = cur.verts[v];
            Pt move = sub(cen, cur.verts[v]);
            const double dn = dot3(move, nrm);
            for (int k = 0; k < 3; ++k)
                move[static_cast<std::size_t>(k)] -= dn * nrm[static_cast<std::size_t>(k)];
            for (int k = 0; k < 3; ++k)
                cand[static_cast<std::size_t>(k)] += 0.5 * move[static_cast<std::size_t>(k)];
            cand = origIndex.closestPoint(cand);
            double minAfter = std::numeric_limits<double>::infinity();
            bool ok = true;
            for (const auto& it : inc) {
                Pt p0 = cur.verts[it.t[0]], p1 = cur.verts[it.t[1]], p2 = cur.verts[it.t[2]];
                if (it.t[0] == v) p0 = cand;
                if (it.t[1] == v) p1 = cand;
                if (it.t[2] == v) p2 = cand;
                const Pt newN = cross3(sub(p1, p0), sub(p2, p0));
                const double newNLen = len3(newN);
                if (newNLen <= 0.0 || (it.oldNLen > 0.0 && newNLen <= 1e-12 * it.oldNLen) ||
                    dot3(it.oldN, newN) <= 0.0) {
                    ok = false;
                    break;
                }
                const double afterMin = triMinAngleDeg(p0, p1, p2);
                if (it.beforeMin < lim.minAngleDeg) {
                    if (afterMin < it.beforeMin - 1e-12) { ok = false; break; }
                } else if (afterMin < lim.minAngleDeg) {
                    ok = false;
                    break;
                }
                minAfter = std::min(minAfter, triangleQuality2rR(p0, p1, p2));
            }
            if (!ok || !(minAfter > minBefore + 1e-12)) continue;
            cur.verts[v] = cand;
            ++moved;
        }
        if (moved == 0) break;
    }
}

namespace {
// One flip sweep. `removedDiagonals` persists across batches within a
// flipPhase call: a diagonal removed by an accepted flip may not be
// recreated by a later batch in the same call. Without it, a quad whose
// min-angle rule and quality rule disagree oscillates flip/flip-back until
// the batch cap (and the result depends on cap parity).
SurfaceMesh flipSweepOnce(SurfaceMesh cur, const RemeshLimits& lim, RemeshReport& rep,
                          std::unordered_set<std::uint64_t>& removedDiagonals) {
    const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
    std::vector<char> usedTri(cur.tris.size(), 0);
    // Live edge set maintained across flips (O(1) average diagonal checks
    // instead of rescanning all triangles per candidate).
    std::unordered_set<std::uint64_t> edgeSet;
    const auto edges = uniqueEdges(cur);
    for (const auto& [a, b] : edges) edgeSet.insert(edgeKey64(a, b));
    for (const auto& [a, b] : edges) {
        if (idx.isFeatureEdge(a, b)) continue;
        const auto& tris = idx.edgeTriangles(a, b);
        if (tris.size() != 2) continue;
        const std::uint32_t t1 = tris[0], t2 = tris[1];
        if (usedTri[t1] || usedTri[t2]) continue;
        std::uint32_t c = 0, d = 0;
        for (const auto v : cur.tris[t1])
            if (v != a && v != b) c = v;
        for (const auto v : cur.tris[t2])
            if (v != a && v != b) d = v;
        // The new diagonal must not already be an edge — checked against
        // the live edge set, since an earlier flip in this batch may have
        // created exactly this diagonal (flipping onto it would duplicate
        // triangles and strand four tris on one edge).
        const std::uint64_t diagKey = edgeKey64(c, d);
        if (edgeSet.count(diagKey)) continue;
        const Pt& pa = cur.verts[a];
        const Pt& pb = cur.verts[b];
        const Pt& pc = cur.verts[c];
        const Pt& pd = cur.verts[d];
        const Pt n1 = triNormal(cur, cur.tris[t1]);
        const Pt n2 = triNormal(cur, cur.tris[t2]);
        const Pt nSum{n1[0] + n2[0], n1[1] + n2[1], n1[2] + n2[2]};
        const double nSumLen = len3(nSum);
        const double nScale = std::max(len3(n1), len3(n2));
        if (nScale <= 0.0 || nSumLen <= 1e-12 * nScale) continue; // opposite/degenerate normals
        const Pt qn{nSum[0] / nSumLen, nSum[1] / nSumLen, nSum[2] / nSumLen};
        const double quadScale = std::max({edgeLen(cur, a, b), edgeLen(cur, a, c),
                                          edgeLen(cur, c, b), edgeLen(cur, b, d),
                                          edgeLen(cur, d, a)});
        if (quadScale <= 0.0) continue;
        auto side = [&](const Pt& p, const Pt& x, const Pt& y) {
            const Pt cr = cross3(sub(y, x), sub(p, x));
            // Treat points numerically on the line as collinear; the product
            // test then refuses the flip instead of relying on sign noise.
            if (len3(cr) <= 1e-12 * quadScale * quadScale) return 0.0;
            return dot3(cr, qn);
        };
        // Convex quad: a,b on opposite sides of cd and c,d opposite of ab,
        // tested against one consistent quad normal so subtle per-triangle
        // winding/normal variations cannot flip the classification.
        if (side(pa, pc, pd) * side(pb, pc, pd) >= 0.0) continue;
        if (side(pc, pa, pb) * side(pd, pa, pb) >= 0.0) continue;
        const double before = std::min(triMinAngleDeg(pa, pb, pc), triMinAngleDeg(pb, pa, pd));
        std::array<std::uint32_t, 3> nt1{a, d, c};
        std::array<std::uint32_t, 3> nt2{d, b, c};
        // Orient each new tri against its parent: the stored vertex order of
        // the parents is arbitrary, and a fixed recipe breaks winding.
        {
            const Pt nn1 = cross3(sub(pd, pa), sub(pc, pa));
            if (dot3(nn1, qn) < 0.0) std::swap(nt1[1], nt1[2]);
            const Pt nn2 = cross3(sub(pb, pd), sub(pc, pd));
            if (dot3(nn2, qn) < 0.0) std::swap(nt2[1], nt2[2]);
        }
        const double after =
            std::min(triMinAngleDeg(cur.verts[nt1[0]], cur.verts[nt1[1]], cur.verts[nt1[2]]),
                     triMinAngleDeg(cur.verts[nt2[0]], cur.verts[nt2[1]], cur.verts[nt2[2]]));
        // Quality-aware flip acceptance (minFaceQuality > 0): a flip that does
        // not improve the minimum angle is still accepted when it improves the
        // worst 2r/R of the two affected triangles and leaves every new triangle
        // at/above the min-angle floor and the active min-face-quality target.
        // The quality pair is computed only when the min-angle rule fails and
        // the floor passes: with minFaceQuality == 0 (the core default) it is
        // never computed, and 2r/R is otherwise pure waste on rejected flips.
        bool accept = after > before + 1e-9;
        if (!accept && lim.minFaceQuality > 0.0 && after >= lim.minAngleFloorDeg - 1e-12) {
            const double qBefore = std::min(triangleQuality2rR(pa, pb, pc),
                                           triangleQuality2rR(pb, pa, pd));
            const double qAfter = std::min(
                triangleQuality2rR(cur.verts[nt1[0]], cur.verts[nt1[1]], cur.verts[nt1[2]]),
                triangleQuality2rR(cur.verts[nt2[0]], cur.verts[nt2[1]], cur.verts[nt2[2]]));
            accept = qAfter >= lim.minFaceQuality - 1e-12 && qAfter > qBefore + 1e-12;
        }
        if (!accept) continue;
        if (removedDiagonals.count(diagKey)) continue; // would undo an earlier flip in this call
        // Never manufacture a feature edge: a flip whose new diagonal (or a
        // perimeter edge against its outside neighbour) crosses the feature
        // threshold would be reclassified as a crease by later phases and
        // freeze its slivers (see flipCreatesFeatureEdge).
        if (flipCreatesFeatureEdge(cur, idx, a, b, c, d, t1, t2, nt1, nt2,
                                   lim.featureAngleDeg))
            continue;
        cur.tris[t1] = nt1;
        cur.tris[t2] = nt2;
        removedDiagonals.insert(edgeKey64(a, b));
        edgeSet.erase(edgeKey64(a, b));
        edgeSet.insert(diagKey);
        usedTri[t1] = usedTri[t2] = 1;
        ++rep.flips;
    }
    return cur;
}
} // namespace

SurfaceMesh flipPhase(SurfaceMesh cur, const RemeshLimits& lim, RemeshReport& rep) {
    // MW-P1-2A: one sweep marks each triangle used, so flips exposed by
    // earlier flips in the same sweep would wait for a later pass. Sweep
    // batches (each rebuilding the half-edge index + live edge set, which
    // also drops stale edgeTriangles entries) until a batch swaps nothing,
    // bounded by lim.flipMaxBatches; 0 swaps is the normal exit.
    const int maxBatches = lim.flipMaxBatches > 0 ? lim.flipMaxBatches : 1;
    std::unordered_set<std::uint64_t> removedDiagonals;
    for (int batch = 0; batch < maxBatches; ++batch) {
        const std::size_t before = rep.flips;
        cur = flipSweepOnce(std::move(cur), lim, rep, removedDiagonals);
        rep.flipBatches = static_cast<std::size_t>(batch + 1);
        rep.flipFinalBatchSwaps = rep.flips - before;
        if (rep.flipFinalBatchSwaps == 0) break; // settled
    }
    return cur;
}
SurfaceMesh cleanupPhase(const SurfaceMesh& cur, const TriIndex& origIndex,
                                const SizeField& sizes, const RemeshLimits& lim,
                                RemeshReport& rep, int maxPasses ) {
    if (!(lim.coarsenFactor > 1.0)) return cur;
    SurfaceMesh out = cur;
    const double startArea = totalArea(cur);
    if (!(startArea > 0.0)) return cur;
    const double maxDrift = (std::isfinite(lim.maxAreaDrift) && lim.maxAreaDrift >= 0.0)
                                ? lim.maxAreaDrift
                                : 0.01;
    const int passes = std::max(1, maxPasses);
    for (int p = 0; p < passes; ++p) {
        const std::size_t facesBefore = out.tris.size();
        const std::size_t collapsesBefore = rep.collapses;
        SurfaceMesh next = cleanupPass(out, origIndex, sizes, lim, rep);
        if (next.tris.size() == facesBefore) break; // stable / idempotent
        const double drift = std::fabs(totalArea(next) - startArea) / startArea;
        if (drift > maxDrift) {
            // Roll back this batch; the previous out is within the limit.
            rep.collapses = collapsesBefore;
            break;
        }
        out = std::move(next);
    }
    return out;
}
SurfaceMesh collapsePhase(SurfaceMesh cur, const TriIndex& origIndex,
                                 const SizeField& sizes, const RemeshLimits& lim,
                                 const std::vector<std::uint32_t>& justSplit,
                                 RemeshReport& rep) {
    const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
    std::vector<char> isNew(cur.verts.size(), 0);
    for (const auto v : justSplit)
        if (v < isNew.size()) isNew[v] = 1;
    // A split midpoint can sit inside the collapse band of a parent endpoint
    // when splitFactor < 2*collapseFactor; collapsing it there would undo
    // the split in the same iteration. In that case any edge with a new
    // endpoint is ineligible; otherwise the midpoint is outside that band.
    const bool splitUndoRisk = lim.splitFactor < 2.0 * lim.collapseFactor;
    struct Cand {
        double len;
        std::uint32_t a, b;
    };
    std::vector<Cand> cand;
    // Reusable scratch for link checks: sorted vectors + merge
    // intersection instead of per-candidate std::set node allocations.
    std::vector<std::uint32_t> na, nb, opp, common;
    na.reserve(64);
    nb.reserve(64);
    common.reserve(64);
    auto dedupeSorted = [](std::vector<std::uint32_t>& v) {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
    };
    // Link-condition helper shared by the candidate pre-pass and the
    // execution recheck: common neighbours must be exactly the edge's
    // opposite vertices, except cluster members (vertices within tiny
    // distance of an endpoint), which a sequential cluster collapse
    // merges in later steps of the same batch.
    // Extremely-tiny threshold: 5% of the local target, but at least 10%
    // of the size floor when the target is at/near the floor. At a floored
    // target (hLocal == hFloor, e.g. a trailing edge whose input stations
    // sit ~0.75% of Base Size apart under a 10% floor) a plain 5%-of-hLocal
    // threshold misses the near-duplicate pairs it exists to merge.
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
    for (const auto& [a, b] : uniqueEdges(cur)) {
        const Pt m = mid(cur.verts[a], cur.verts[b]);
        const double len = edgeLen(cur, a, b);
        const double hLocal = sizes.sizeAt(m);
        // Extremely tiny edges collapse regardless of feature involvement:
        // a near-duplicate pair along a sharp edge (e.g. trailing-edge
        // stations) otherwise survives every pass as a needle strip. The
        // collapse target is projected back to the original surface, and
        // link/min-angle guards below still apply.
        const bool tinyAll = len < std::max(0.05 * hLocal,
                                            (hLocal <= 2.0 * floor) ? tinyFloor : 0.0);
        if (!tinyAll &&
            (idx.isFeatureEdge(a, b) || idx.isFeatureVertex(a) || idx.isFeatureVertex(b)))
            continue;
        // Degenerate-tiny edges (a small fraction of the target size) are
        // connecting edges between midpoints of two different split edges —
        // e.g. where a split diagonal row converges on a split axial row.
        // Subdividing such slivers only reproduces them at half scale, and
        // flips cannot fix a converging strip, so merging the tiny edge is
        // the only remedy. A split sub-edge is always > splitFactor*h/2, so
        // a tiny edge is never a useful split product: allow collapsing it
        // even between just-split vertices. Feature/link/min-angle guards
        // below still apply.
        const bool tinyDegenerate = len < 0.25 * hLocal;
        if (!tinyDegenerate) {
            if (isNew[a] && isNew[b]) continue;
            if (splitUndoRisk && (isNew[a] || isNew[b])) continue;
        }
        if (!(len < lim.collapseFactor * hLocal)) continue;
        // Link condition: collapsing (a,b) must not pinch the surface.
        na.assign(idx.vertexNeighbours(a).begin(), idx.vertexNeighbours(a).end());
        nb.assign(idx.vertexNeighbours(b).begin(), idx.vertexNeighbours(b).end());
        opp.clear();
        for (const auto ti : idx.edgeTriangles(a, b))
            for (const auto v : cur.tris[ti])
                if (v != a && v != b) opp.push_back(v);
        dedupeSorted(na);
        dedupeSorted(nb);
        dedupeSorted(opp);
        common.clear();
        std::set_intersection(na.begin(), na.end(), nb.begin(), nb.end(),
                              std::back_inserter(common));
        if (!linkOk(common, opp, a, b, cur.verts, hLocal)) continue;
        cand.push_back({len, a, b});
    }
    std::sort(cand.begin(), cand.end(), [](const Cand& x, const Cand& y) { return x.len < y.len; });

    // Local mutable triangulation: arena tris + alive flags + per-vertex
    // incidence lists. Collapse checks touch only incident triangles
    // (the previous full rescans over out.tris per candidate were
    // O(candidates x tris) — quadratic at production sizes).
    std::vector<std::array<std::uint32_t, 3>> tris = std::move(cur.tris);
    std::vector<char> triAlive(tris.size(), 1);
    std::vector<Pt> verts = std::move(cur.verts);
    std::vector<std::vector<int>> vertTris(verts.size());
    for (std::size_t ti = 0; ti < tris.size(); ++ti)
        for (const auto v : tris[ti]) vertTris[v].push_back(static_cast<int>(ti));
    std::vector<char> removed(verts.size(), 0);
    std::vector<int> incident;
    // Per-triangle guard data that does not depend on the collapse target:
    // the old normal and the triangle's current min angle, cached while the
    // link check walks the incident triangles (the inversion guard used to
    // recompute both per candidate).
    struct IncGuard {
        std::uint32_t t[3];
        Pt oldN;
        double beforeMin;
    };
    std::vector<IncGuard> guards;
    for (const auto& c : cand) {
        std::uint32_t a = c.a, b = c.b;
        // No disjointness requirement: a vertex may absorb several merges
        // in one batch. Safety comes from the live link-condition and
        // min-angle rechecks below, which use the current triangulation.
        if (removed[a] || removed[b]) continue;
        incident.clear();
        for (const int ti : vertTris[a])
            if (triAlive[static_cast<std::size_t>(ti)]) incident.push_back(ti);
        for (const int ti : vertTris[b])
            if (triAlive[static_cast<std::size_t>(ti)]) incident.push_back(ti);
        std::sort(incident.begin(), incident.end());
        incident.erase(std::unique(incident.begin(), incident.end()), incident.end());
        // Re-verify the link condition against the current triangulation
        // (incident triangles only — earlier batch collapses may have
        // dropped or retargeted a triangle incident here). Same sorted
        // scratch buffers as the candidate pre-pass.
        na.clear();
        nb.clear();
        opp.clear();
        int edgeTris = 0;
        guards.clear();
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
            if (ha != hb) { // affected by the collapse, not dropped
                IncGuard g{{t[0], t[1], t[2]}, {}, 0.0};
                const Pt& p0 = verts[g.t[0]];
                const Pt& p1 = verts[g.t[1]];
                const Pt& p2 = verts[g.t[2]];
                g.oldN = cross3(sub(p1, p0), sub(p2, p0));
                g.beforeMin = triMinAngleDeg(p0, p1, p2);
                guards.push_back(g);
            }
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
        // Inversion guard over incident triangles only.
        bool bad = false;
        for (const auto& g : guards) {
            Pt op[3] = {verts[g.t[0]], verts[g.t[1]], verts[g.t[2]]};
            Pt np[3] = {op[0], op[1], op[2]};
            for (int k = 0; k < 3; ++k)
                if (g.t[k] == a || g.t[k] == b)
                    np[k] = target;
            const Pt newN = cross3(sub(np[1], np[0]), sub(np[2], np[0]));
            const double afterMin = triMinAngleDeg(np[0], np[1], np[2]);
            // Block only a newly-created sliver: a triangle at/above the
            // target that would drop below it. Already-bad triangles may
            // worsen transiently — on a sliver-heavy input nearly every
            // repair move worsens some already-bad incident triangle
            // slightly, and blocking those freezes the collapse phase.
            if (dot3(g.oldN, newN) <= 0.0 || len3(newN) <= 0.0 ||
                (g.beforeMin >= lim.minAngleDeg && afterMin < lim.minAngleDeg) ||
                (g.beforeMin >= lim.minAngleFloorDeg && afterMin < lim.minAngleFloorDeg)) {
                bad = true;
                break;
            }
        }
        if (bad) continue;
        verts[a] = target;
        removed[b] = 1;
        ++rep.collapses;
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
        // Cluster collapses can leave duplicate triangles (two incident
        // triangles differing only in a/b become identical after retarget);
        // drop the duplicates so the mesh stays manifold.
        {
            std::set<std::array<std::uint32_t, 3>> seenTris;
            for (const int ti : incident) {
                if (!triAlive[static_cast<std::size_t>(ti)]) continue;
                auto key = tris[static_cast<std::size_t>(ti)];
                std::sort(key.begin(), key.end());
                if (!seenTris.insert(key).second)
                    triAlive[static_cast<std::size_t>(ti)] = 0;
            }
        }
    }
    // Final compaction folded into the alive-triangle walk: renumber
    // vertices in first-encounter order and drop degenerate triangles as
    // compactMesh would, without materializing an intermediate mesh.
    SurfaceMesh out;
    std::vector<int> remap(verts.size(), -1);
    for (std::size_t ti = 0; ti < tris.size(); ++ti) {
        if (!triAlive[ti]) continue;
        const auto& t = tris[ti];
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
        std::array<std::uint32_t, 3> nt{};
        for (int i = 0; i < 3; ++i) {
            if (remap[t[static_cast<std::size_t>(i)]] < 0) {
                remap[t[static_cast<std::size_t>(i)]] = static_cast<int>(out.verts.size());
                out.verts.push_back(verts[t[static_cast<std::size_t>(i)]]);
            }
            nt[static_cast<std::size_t>(i)] =
                static_cast<std::uint32_t>(remap[t[static_cast<std::size_t>(i)]]);
        }
        out.tris.push_back(nt);
    }
    return out;
}
GradingPassResult gradingPass(const SurfaceMesh& cur, const TriIndex& origIndex,
                                    const SizeField& sizes, const RemeshLimits& lim,
                                    int maxPasses ) {
    GradingPassResult result;
    result.active = std::isfinite(lim.gradationRate) && lim.gradationRate > 1.0;
    if (!result.active) {
        result.mesh = cur;
        return result;
    }
    SurfaceMesh out = cur;
    RemeshReport counts;
    const int passes = std::max(1, maxPasses);
    for (int i = 0; i < passes; ++i) {
        const std::size_t facesBefore = out.tris.size();
        const auto splitResult =
            splitPhase(std::move(out), origIndex, sizes, lim, counts, SplitMode::Growth);
        out = std::move(splitResult.first);
        result.splits += counts.splits;
        counts = RemeshReport{};
        if (out.tris.size() == facesBefore) break; // stable / idempotent
    }
    result.mesh = std::move(out);
    result.maxNeighborEdgeRatio = maxNeighborEdgeRatio(result.mesh, lim);
    return result;
}
std::pair<SurfaceMesh, std::vector<std::uint32_t>> splitPhase(
    SurfaceMesh cur, const TriIndex& origIndex, const SizeField& sizes,
    const RemeshLimits& lim, RemeshReport& rep, SplitMode mode ) {
    std::unordered_map<std::uint64_t, std::uint32_t> midpointOf;
    std::vector<std::uint32_t> newVerts;
    // Reject split midpoints that coincide with an existing vertex (a stale
    // midpoint/edge in the current mesh): duplicating a vertex yields
    // zero-area triangles and breaks watertightness. Check against the edge
    // endpoints and its adjacent opposites via a half-edge index (O(1) per
    // candidate edge).
    const HalfEdgeIndex idx(cur, {lim.featureAngleDeg});
    auto pointCoincident = [&](const Pt& p, std::uint32_t a, std::uint32_t b) {
        const double tol = 1e-9 * (1.0 + edgeLen(cur, a, b));
        const auto near = [&](std::uint32_t v) {
            const Pt& q = cur.verts[v];
            return std::abs(p[0] - q[0]) <= tol && std::abs(p[1] - q[1]) <= tol &&
                   std::abs(p[2] - q[2]) <= tol;
        };
        if (near(a) || near(b)) return true;
        for (const auto ti : idx.edgeTriangles(a, b))
            for (const auto v : cur.tris[ti])
                if (v != a && v != b && near(v)) return true;
        return false;
    };
    // Combined split guards, one edge lookup and one opposite-vertex scan for
    // both checks (they previously re-fetched edgeTriangles and re-found the
    // opposites). Same predicates, same order as the two separate guards.
    auto splitGuards = [&](std::uint32_t a, std::uint32_t b, const Pt& pv) -> bool {
        const auto& tris = idx.edgeTriangles(a, b);
        // Sub-floor: refuse a split that would CREATE a sub-floor triangle out
        // of an adjacent triangle that was already at/above the floor (don't
        // spawn new slivers in good regions). If the adjacent triangle is
        // already below the floor (a pre-existing sliver), ALLOW the split so
        // the remesh can break it up instead of freezing it.
        for (const auto ti : tris) {
            const auto& t = cur.tris[ti];
            std::uint32_t c = 0;
            bool have = false;
            for (auto v : t) if (v != a && v != b) { c = v; have = true; break; }
            if (!have) continue;
            const double beforeMin = triMinAngleDeg(cur.verts[a], cur.verts[b], cur.verts[c]);
            if (beforeMin < lim.minAngleFloorDeg) continue; // already a sliver: allow breaking it
            if (triMinAngleDeg(cur.verts[a], pv, cur.verts[c]) < lim.minAngleFloorDeg) return true;
            if (triMinAngleDeg(pv, cur.verts[b], cur.verts[c]) < lim.minAngleFloorDeg) return true;
        }
        // Ring guard: refuse a split that would CREATE a ~90-degree new edge
        // (the new edges (a,pv)/(b,pv) between the two new triangles).
        // Pre-existing 90-degree seams (box edges, base rims, sphere features)
        // are not created by splits and are untouched; this stops the fine-h
        // over-split from building 90-degree ring creases on a smooth barrel.
        if (tris.size() != 2) return false;
        std::uint32_t c = 0, d = 0; bool hc = false, hd = false;
        for (auto v : cur.tris[tris[0]]) if (v != a && v != b) { c = v; hc = true; }
        for (auto v : cur.tris[tris[1]]) if (v != a && v != b) { d = v; hd = true; }
        if (!hc || !hd) return false;
        const Pt& pa = cur.verts[a],& pb = cur.verts[b],& pc = cur.verts[c],& pd = cur.verts[d];
        auto nrm = [](const Pt& u, const Pt& v, const Pt& w) {
            const Pt n = cross3(sub(v, u), sub(w, u)); const double l = len3(n);
            return l > 0.0 ? Pt{ n[0]/l, n[1]/l, n[2]/l } : Pt{0.0, 0.0, 0.0};
        };
        auto ang = [](const Pt& x, const Pt& y) {
            const double dd = dot3(x, y), lx = len3(x), ly = len3(y);
            if (lx <= 0.0 || ly <= 0.0) return 0.0;
            return std::acos(std::clamp(dd / (lx * ly), -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
        };
        const double d1 = ang(nrm(pa, pv, pc), nrm(pa, pv, pd)); // new edge (a,pv)
        const double d2 = ang(nrm(pv, pb, pc), nrm(pv, pb, pd)); // new edge (b,pv)
        // Allow splitting an existing ~90-degree edge (box/rim seam: real, not a
        // ring). Refuse only a NON-90 edge split that CREATES a 90 new edge.
        const double dab = ang(triNormal(cur, cur.tris[tris[0]]), triNormal(cur, cur.tris[tris[1]]));
        if (dab > 85.0 && dab < 95.0) return false;
        return (d1 > 85.0 && d1 < 95.0) || (d2 > 85.0 && d2 < 95.0);
    };
    for (const auto& [a, b] : uniqueEdges(cur)) {
        const Pt m = mid(cur.verts[a], cur.verts[b]);
        bool shouldSplit = false;
        if (mode == SplitMode::Growth) {
            if (idx.isFeatureEdge(a, b)) continue;
            const auto& tris = idx.edgeTriangles(a, b);
            if (tris.size() != 2) continue;
            std::uint32_t c = 0, d = 0;
            bool hc = false, hd = false;
            for (auto v : cur.tris[tris[0]]) if (v != a && v != b) { c = v; hc = true; }
            for (auto v : cur.tris[tris[1]]) if (v != a && v != b) { d = v; hd = true; }
            if (!hc || !hd) continue;
            const double neighborMax = std::max({edgeLen(cur, a, c), edgeLen(cur, c, b),
                                                edgeLen(cur, b, d), edgeLen(cur, d, a)});
            // Never split below the local size-field target: the growth
            // criterion is relative and can cascade on a coarse/flat mesh
            // (splitting every outlier creates new outliers), refining to the
            // min-size floor. The size stage already owns the absolute band.
            const double h = sizes.sizeAt(m);
            shouldSplit = edgeLen(cur, a, b) > std::max(lim.gradationRate * neighborMax, h);
        } else {
            shouldSplit = edgeLen(cur, a, b) > lim.splitFactor * sizes.sizeAt(m);
        }
        if (shouldSplit) {
            const Pt pv = origIndex.closestPoint(m);
            if (pointCoincident(pv, a, b) || splitGuards(a, b, pv)) continue;
            const std::uint32_t id = static_cast<std::uint32_t>(cur.verts.size());
            cur.verts.push_back(pv);
            midpointOf[edgeKey64(a, b)] = id;
            newVerts.push_back(id);
        }
    }
    rep.splits += midpointOf.size();
    if (midpointOf.empty()) return {std::move(cur), std::move(newVerts)};
    std::vector<std::array<std::uint32_t, 3>> tris;
    // Exactly F + 2 per split edge: every split edge is shared by two
    // triangles and adds one triangle to each. The old x2 under-reserved
    // when most edges split.
    tris.reserve(cur.tris.size() + 2 * midpointOf.size());
    auto get = [&](std::uint32_t a, std::uint32_t b) -> int {
        const auto it = midpointOf.find(edgeKey64(a, b));
        return it == midpointOf.end() ? -1 : static_cast<int>(it->second);
    };
    for (const auto& t : cur.tris) {
        const std::uint32_t v0 = t[0], v1 = t[1], v2 = t[2];
        const int m01 = get(v0, v1), m12 = get(v1, v2), m20 = get(v2, v0);
        auto u = [](int m) { return static_cast<std::uint32_t>(m); };
        if (m01 < 0 && m12 < 0 && m20 < 0) {
            tris.push_back(t);
        } else if (m01 >= 0 && m12 < 0 && m20 < 0) {
            tris.push_back({v0, u(m01), v2});
            tris.push_back({u(m01), v1, v2});
        } else if (m01 < 0 && m12 >= 0 && m20 < 0) {
            tris.push_back({v0, v1, u(m12)});
            tris.push_back({v0, u(m12), v2});
        } else if (m01 < 0 && m12 < 0 && m20 >= 0) {
            tris.push_back({v0, v1, u(m20)});
            tris.push_back({u(m20), v1, v2});
        } else if (m01 >= 0 && m12 >= 0 && m20 < 0) {
            tris.push_back({v0, u(m01), v2});
            tris.push_back({u(m01), u(m12), v2});
            tris.push_back({u(m01), v1, u(m12)});
        } else if (m01 < 0 && m12 >= 0 && m20 >= 0) {
            tris.push_back({v0, v1, u(m12)});
            tris.push_back({v0, u(m12), u(m20)});
            tris.push_back({u(m20), u(m12), v2});
        } else if (m01 >= 0 && m12 < 0 && m20 >= 0) {
            tris.push_back({v0, u(m01), u(m20)});
            tris.push_back({u(m01), v1, v2});
            tris.push_back({u(m01), v2, u(m20)});
        } else {
            tris.push_back({v0, u(m01), u(m20)});
            tris.push_back({v1, u(m12), u(m01)});
            tris.push_back({v2, u(m20), u(m12)});
            tris.push_back({u(m01), u(m12), u(m20)});
        }
    }
    cur.tris = std::move(tris);
    return {std::move(cur), std::move(newVerts)};
}

} // namespace remesh_detail

RemeshReport remeshSurface(SurfaceMesh& surf, const SizeField& sizes,
                                  const RemeshLimits& lim ) {
    using namespace remesh_detail;
    RemeshReport rep;
    const auto applyQuality = [&](RemeshReport& r, const SurfaceMesh& m) {
        const auto q = assessSurfaceQuality(m, lim.minFaceQuality);
        r.worstFaceQuality = q.worst;
        r.subQualityTriangles = q.subQuality;
        r.qualityHistogram = q.histogram;
        r.selfIntersectingPairs = countSelfIntersections(m);
    };
    if (!std::isfinite(lim.splitFactor) || !(lim.splitFactor > 0.0))
        rep.error = "invalid remesh limits: splitFactor must be finite and > 0";
    else if (!std::isfinite(lim.collapseFactor) || !(lim.collapseFactor > 0.0))
        rep.error = "invalid remesh limits: collapseFactor must be finite and > 0";
    else if (!std::isfinite(lim.maxAreaDrift) || lim.maxAreaDrift < 0.0)
        rep.error = "invalid remesh limits: maxAreaDrift must be finite and >= 0";
    else if (lim.flipMaxBatches < 1)
        rep.error = "invalid remesh limits: flipMaxBatches must be >= 1";
    else if (lim.smoothMaxIterations < 1)
        rep.error = "invalid remesh limits: smoothMaxIterations must be >= 1";
    if (!rep.error.empty())
        return rep; // surf untouched
    if (!triangleIndicesValid(surf)) {
        rep.error = "invalid triangle indices";
        return rep;
    }
    if (surf.tris.empty() || surf.verts.empty()) {
        rep.error = "empty surface";
        return rep;
    }
    rep.areaBefore = totalArea(surf);
    rep.minAngleBeforeDeg = minSurfaceAngleDeg(surf);
    const auto inLow = lowAngleCounts(surf, lim.minAngleFloorDeg);
    rep.subFloorTriangles = inLow.first;
    rep.sub10Triangles = inLow.second;
    applyQuality(rep, surf);
    if (!watertightReport(surf).watertight) {
        rep.error = "input surface is not watertight";
        rep.areaAfter = rep.areaBefore;
        rep.minAngleAfterDeg = rep.minAngleBeforeDeg;
        return rep; // surf unchanged
    }
    const SurfaceMesh orig = surf;
    const TriIndex origIndex(orig);
    SurfaceMesh cur = surf;
    for (int it = 0; it < std::max(1, lim.iterations); ++it) {
        cur = applyRemeshPhases(std::move(cur), origIndex, sizes, lim, kAllPhases, rep);
    }
    rep.areaAfter = totalArea(cur);
    rep.minAngleAfterDeg = minSurfaceAngleDeg(cur);
    const auto outLow = lowAngleCounts(cur, lim.minAngleFloorDeg);
    rep.subFloorTriangles = outLow.first;
    rep.sub10Triangles = outLow.second;
    rep.maxDeviation = 0.0;
    for (const auto& v : cur.verts) rep.maxDeviation = std::max(rep.maxDeviation, origIndex.distance(v));
    const double drift = rep.areaBefore > 0.0
                             ? std::abs(rep.areaAfter - rep.areaBefore) / rep.areaBefore
                             : std::numeric_limits<double>::infinity();
    const bool watertight = watertightReport(cur).watertight;
    // Output quality against the active target (minFaceQuality == 0 means the
    // report is plain worst/sub-10 style; >0 counts faces below the target).
    applyQuality(rep, cur);
    const std::size_t failedSubQuality = rep.subQualityTriangles;
    const bool qualityOk = !lim.strictMinFaceQuality || rep.subQualityTriangles == 0;
    const bool ok = watertight && drift <= lim.maxAreaDrift && qualityOk;
    rep.ok = ok;
    if (!ok) {
        if (!watertight)
            rep.error = "remesh broke watertightness";
        else if (drift > lim.maxAreaDrift)
            rep.error = "surface area drifted by " + std::to_string(drift * 100.0) + "%";
        else if (lim.strictMinFaceQuality && failedSubQuality > 0)
            rep.error = "strict min face quality: " +
                        std::to_string(failedSubQuality) + " faces below " +
                        std::to_string(lim.minFaceQuality);
        else
            rep.error = "surface not acceptable";
        // Roll back: the caller receives the input surface, not a failed mesh.
        surf = orig;
        rep.areaAfter = rep.areaBefore;
        rep.minAngleAfterDeg = rep.minAngleBeforeDeg;
        rep.subFloorTriangles = inLow.first;
        rep.sub10Triangles = inLow.second;
        rep.maxDeviation = 0.0;
        applyQuality(rep, orig); // restore input quality metrics
    } else {
        surf = std::move(cur);
    }
    return rep;
}


SurfaceMesh makeBoxShellSurface(const std::array<double, 3>& mn,
                                const std::array<double, 3>& mx, double target) {
    const double x0 = mn[0], x1 = mx[0];
    const double y0 = mn[1], y1 = mx[1];
    const double z0 = mn[2], z1 = mx[2];
    const double tgt = target > 0.0 ? target : std::max({x1 - x0, y1 - y0, z1 - z0}) / 4.0;
    const int nx = std::max(1, static_cast<int>(std::lround((x1 - x0) / tgt)));
    const int ny = std::max(1, static_cast<int>(std::lround((y1 - y0) / tgt)));
    const int nz = std::max(1, static_cast<int>(std::lround((z1 - z0) / tgt)));
    SurfaceMesh box;
    std::map<std::array<int, 3>, std::uint32_t> weld;
    auto vid = [&](int i, int j, int k) {
        const std::array<int, 3> key{i, j, k};
        const auto it = weld.find(key);
        if (it != weld.end()) return it->second;
        const std::uint32_t id = static_cast<std::uint32_t>(box.verts.size());
        weld[key] = id;
        box.verts.push_back({x0 + (x1 - x0) * i / nx, y0 + (y1 - y0) * j / ny,
                             z0 + (z1 - z0) * k / nz});
        return id;
    };
    auto quad = [&](std::uint32_t a, std::uint32_t b, std::uint32_t c, std::uint32_t d) {
        box.tris.push_back({a, b, c});
        box.tris.push_back({a, c, d});
    };
    // Quad corners CCW seen from outside (outward normals).
    for (int i = 0; i < nx; ++i)
        for (int j = 0; j < ny; ++j) {
            quad(vid(i, j, 0), vid(i, j + 1, 0), vid(i + 1, j + 1, 0), vid(i + 1, j, 0)); // bottom -z
            quad(vid(i, j, nz), vid(i + 1, j, nz), vid(i + 1, j + 1, nz), vid(i, j + 1, nz)); // top +z
        }
    for (int i = 0; i < nx; ++i)
        for (int k = 0; k < nz; ++k) {
            quad(vid(i, 0, k), vid(i + 1, 0, k), vid(i + 1, 0, k + 1), vid(i, 0, k + 1)); // front -y
            quad(vid(i, ny, k), vid(i, ny, k + 1), vid(i + 1, ny, k + 1), vid(i + 1, ny, k)); // back +y
        }
    for (int j = 0; j < ny; ++j)
        for (int k = 0; k < nz; ++k) {
            quad(vid(0, j, k), vid(0, j, k + 1), vid(0, j + 1, k + 1), vid(0, j + 1, k)); // left -x
            quad(vid(nx, j, k), vid(nx, j + 1, k), vid(nx, j + 1, k + 1), vid(nx, j, k + 1)); // right +x
        }
    return box;
}

} // namespace meshgen
