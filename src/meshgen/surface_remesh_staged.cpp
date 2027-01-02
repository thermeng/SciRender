#include "meshgen/surface_remesh_staged.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
RemeshStagedReport remeshSurfaceStaged(SurfaceMesh& surf, const SizeField& sizes,
                                              const RemeshLimits& lim,
                                              const RemeshStageOptions& opts ) {
    using namespace remesh_staged_detail;
    RemeshStagedReport out;
    out.expectedTriangles = expectedTriangleCount(surf, sizes);
    out.resolvedChordalError = sizes.maxChordalError();
    out.resolvedHMin = sizes.hMin();
    out.resolvedHFloor = sizes.hFloor();
    out.resolvedHMax = sizes.hMax();
    const bool valid = triangleIndicesValid(surf) && !surf.tris.empty() && !surf.verts.empty();
    const bool watertight = valid && watertightReport(surf).watertight;
    if (!valid || !watertight) {
        out.keptFromInput = true;
        out.keepReason = valid ? "input surface is not watertight"
                              : "input surface is empty or has invalid indices";
        out.final.ok = false;
        out.final.error = out.keepReason;
        RemeshStageReport input;
        input.name = "input";
        input.facesBefore = input.facesAfter = surf.tris.size();
        input.vertsAfter = surf.verts.size();
        input.areaBefore = input.areaAfter = totalArea(surf);
        input.minAngleBeforeDeg = input.minAngleAfterDeg =
            surf.tris.empty() ? 0.0 : minSurfaceAngleDeg(surf);
        const auto q = assessSurfaceQuality(surf, 0.0);
        input.worstFaceQuality = q.worst;
        input.subQualityTriangles = q.subQuality;
        input.qualityHistogram = q.histogram;
        // lowAngleCounts returns both gauges in one triangle walk.
        const auto low = lowAngleCounts(surf, lim.minAngleFloorDeg);
        input.subFloorTriangles = low.first;
        input.sub10Triangles = low.second;
        input.selfIntersectingPairs = countSelfIntersections(surf);
        input.watertight = watertight;
        fillSizeMetrics(surf, sizes, lim, input.sizeViolations, input.maxSizeRatio);
        input.ok = false;
        input.error = out.keepReason;
        out.stages.push_back(input);
        out.final = reportFromStage(input);
        return out;
    }

    const SurfaceMesh original = surf;
    const TriIndex origIndex(original);
    RemeshReport emptyCounts;
    RemeshStageReport input =
        makeStageReport("input", original, original, emptyCounts, origIndex, sizes, lim, true);
    out.stages.push_back(input);

    // Sequential pipeline (global -> grading -> quality loop -> cleanup ->
    // post): each stage starts from the previous stage's mesh and the last
    // valid stage is the output, matching the reference remesher (no
    // best-stage retention).
    SurfaceMesh pipeline = original;

    const auto noteStage = [&](const RemeshStageReport& st) {
        out.stages.push_back(st);
    };

    {
        // Global limits: split/collapse sweeps until a sweep changes nothing.
        // The reference remesher has no user-tunable iteration/convergence
        // controls for this stage; the safety cap is internal only.
        constexpr int kGlobalSafetyCap = 50;
        SurfaceMesh cur = pipeline;
        RemeshReport cumulative;
        int sweeps = 0;
        for (; sweeps < kGlobalSafetyCap; ++sweeps) {
            RemeshReport iter;
            cur = applyRemeshPhases(std::move(cur), origIndex, sizes, lim,
                                    static_cast<unsigned>(Phase::Split) |
                                        static_cast<unsigned>(Phase::Collapse),
                                    iter);
            cumulative.splits += iter.splits;
            cumulative.collapses += iter.collapses;
            if (iter.splits == 0 && iter.collapses == 0) break;
        }
        RemeshStageReport st =
            makeStageReport("global", pipeline, cur, cumulative, origIndex, sizes, lim, true);
        st.iterationsUsed = sweeps + 1;
        st.bestIteration = sweeps + 1;
        st.stoppedReason = "no-change";
        pipeline = std::move(cur);
        noteStage(st);
    }

    if (lim.useFixEdgeFolds) {
        // stage 1/7: Fix Edge Folds — detect overlapping faces and repair
        // them via the existing split/collapse/flip/smooth engine. Single-pass
        // stage, like grading/cleanup.
        const auto foldResult = runFixEdgeFoldsStage({pipeline, origIndex, sizes, lim});
        RemeshReport foldCounts;
        RemeshStageReport st =
            makeStageReport("fix_edge_folds", pipeline, foldResult.mesh, foldCounts,
                            origIndex, sizes, lim, true);
        st.foldFacesFixed = foldResult.foldFacesFixed;
        st.ok = foldResult.ok;
        st.error = foldResult.error;
        pipeline = std::move(foldResult.mesh);
        noteStage(st);
    }

    if (opts.useGrading) {
        // Real growth-rate grading pass (Task 4): splits edges longer than
        // gradationRate x their adjacent quad's longest perimeter edge.
        // Feature edges are skipped; growth <=1 yields an explicit no-op stage.
        const auto graded = gradingPass(pipeline, origIndex, sizes, lim, opts.gradingPasses);
        RemeshReport gradingCounts;
        gradingCounts.splits = graded.splits;
        RemeshStageReport st =
            makeStageReport("grading", pipeline, graded.mesh, gradingCounts, origIndex, sizes, lim, true);
        st.gradingSplits = graded.splits;
        st.maxNeighborEdgeRatio = graded.maxNeighborEdgeRatio;
        pipeline = std::move(graded.mesh);
        noteStage(st);
    }

    // Improve Quality pass loop:
    //  - up to 20 passes (reference exits when the pass index exceeds 0x13);
    //  - every pass runs split/collapse/flip/smooth;
    //  - every 4th pass re-grades vertex target sizes;
    //  - on odd passes after pass 8 the 5/7 sub-operations run, each once:
    //    curve remeshing -> thin surfaces -> thin surfaces;
    //  - early exit when a pass changes nothing, but only after pass 12.
    // The pass sequence is not monotone: local flip/collapse/smooth decisions
    // can lower the global worst 2r/R and consecutive passes oscillate, so the
    // loop keeps the best pass by worst quality instead of returning whatever
    // the last pass happened to produce.
    {
        SurfaceMesh loopMesh = pipeline;
        RemeshReport loopCounts;
        bool curveDone = false, thinDone = false;
        int lastPass = 0;
        bool stoppedEarly = false;
        double bestWorst = -1.0;
        SurfaceMesh bestMesh;
        RemeshReport bestCounts;
        int bestPass = 0;
        for (int pass = 0; pass < 20; ++pass) {
            lastPass = pass;
            RemeshReport iterCounts;
            loopMesh = applyRemeshPhases(std::move(loopMesh), origIndex, sizes, lim,
                                         static_cast<unsigned>(Phase::Split) |
                                             static_cast<unsigned>(Phase::Collapse) |
                                             static_cast<unsigned>(Phase::Flip),
                                         iterCounts);
            loopCounts.splits += iterCounts.splits;
            loopCounts.collapses += iterCounts.collapses;
            loopCounts.flips += iterCounts.flips;
            loopCounts.flipBatches += iterCounts.flipBatches;
            loopCounts.flipFinalBatchSwaps = iterCounts.flipFinalBatchSwaps;
            // MW-P1-2B: bounded smoothing loop (quality stage only) with an
            // explicit plateau / zero-motion / cap stop reason.
            const auto smoothed = remesh_detail::smoothPhaseConverged(loopMesh, origIndex, lim);
            loopMesh = smoothed.mesh;
            iterCounts.smoothIters = smoothed.iterations;
            iterCounts.smoothStopReason = smoothed.stopReason;
            iterCounts.smoothDeltaWorstQ = smoothed.deltaWorstQ;
            iterCounts.smoothDeltaMinAngleDeg = smoothed.deltaMinAngleDeg;
            loopCounts.smoothIters += smoothed.iterations;
            loopCounts.smoothStopReason = smoothed.stopReason;
            loopCounts.smoothDeltaWorstQ = smoothed.deltaWorstQ;
            loopCounts.smoothDeltaMinAngleDeg = smoothed.deltaMinAngleDeg;
            // Targeted surface quality improvement toward a worst-quality
            // floor (bounded sweeps,
            // quality-accepting moves only).
            remesh_detail::surfaceSmoothImprove(
                loopMesh, origIndex, lim,
                std::clamp(std::max(lim.minFaceQuality, 0.55), 0.0, 0.65), 6);

            if ((pass & 3) == 0 && pass > 0) {
                const auto regraded = gradingPass(loopMesh, origIndex, sizes, lim, 1);
                loopMesh = regraded.mesh;
            }
            if ((pass & 1) == 1 && pass > 8) {
                if (lim.useCurveRemesh && !curveDone) {
                    loopMesh = runCurveRemeshStage({loopMesh, origIndex, sizes, lim}).mesh;
                    curveDone = true;
                }
                if (lim.useThinSurface && !thinDone) {
                    loopMesh = runThinSurfaceStage({loopMesh, origIndex, sizes, lim}).mesh;
                    thinDone = true;
                }
                if (lim.useThinSurface) {
                    loopMesh = runThinSurfaceStage({loopMesh, origIndex, sizes, lim}).mesh;
                }
            }

            const double worst = assessSurfaceQuality(loopMesh, lim.minFaceQuality).worst;
            if (worst > bestWorst + 1e-12) {
                bestWorst = worst;
                bestMesh = loopMesh;
                bestCounts = loopCounts;
                bestPass = pass;
            }
            const bool noChange =
                iterCounts.splits + iterCounts.collapses + iterCounts.flips == 0;
            if (noChange && pass > 12) {
                stoppedEarly = true;
                break;
            }
        }
        loopMesh = std::move(bestMesh);
        loopCounts = bestCounts;
        RemeshStageReport st = makeStageReport("quality", pipeline, loopMesh, loopCounts,
                                               origIndex, sizes, lim, true);
        st.iterationsUsed = lastPass + 1;
        st.bestIteration = bestPass + 1;
        st.stoppedReason = stoppedEarly ? "no-change" : "cap";
        pipeline = std::move(loopMesh);
        noteStage(st);
    }

    if (opts.useQualityCleanup) {
        // Real coarsening pass (Task 5): collapse edges longer than
        // coarsenFactor * local h with link/angle/2r/R guards, up to
        // cleanupPasses, until stable.
        RemeshReport cleanupCounts;
        SurfaceMesh cleaned =
            cleanupPhase(pipeline, origIndex, sizes, lim, cleanupCounts, opts.cleanupPasses);
        RemeshStageReport st =
            makeStageReport("cleanup", pipeline, cleaned, cleanupCounts, origIndex, sizes, lim, true);
        pipeline = std::move(cleaned);
        noteStage(st);
    }

    RemeshStageReport post =
        makeStageReport("post", pipeline, pipeline, emptyCounts, origIndex, sizes, lim, true);
    out.stages.push_back(post);
    // reference semantics: the pipeline's final mesh is the output; there is no
    // best-stage retention, so the last stage is always the kept one.
    out.keptStage = out.stages.size() - 1;
    out.keptFromInput = false;
    out.keepReason = "kept last stage (reference)";
    out.final = reportFromStage(out.stages.back());
    if (lim.strictMinFaceQuality && out.stages.back().subQualityTriangles > 0) {
        // Strict mode: report the refusal but keep the mesh available to the
        // caller (the service refuses when final.ok is false).
        out.final.ok = false;
        out.final.error = "strict min face quality: " +
                          std::to_string(out.stages.back().subQualityTriangles) +
                          " faces below " + std::to_string(lim.minFaceQuality);
    }
    surf = std::move(pipeline);
    return out;
}

namespace remesh_staged_detail {

RemeshReport reportFromStage(const RemeshStageReport& st) {
    RemeshReport r;
    r.splits = st.splits;
    r.collapses = st.collapses;
    r.flips = st.flips;
    r.flipBatches = st.flipBatches;
    r.flipFinalBatchSwaps = st.flipFinalBatchSwaps;
    r.smoothIters = st.smoothIters;
    r.smoothStopReason = st.smoothStopReason;
    r.smoothDeltaWorstQ = st.smoothDeltaWorstQ;
    r.smoothDeltaMinAngleDeg = st.smoothDeltaMinAngleDeg;
    r.areaBefore = st.areaBefore;
    r.areaAfter = st.areaAfter;
    r.minAngleBeforeDeg = st.minAngleBeforeDeg;
    r.minAngleAfterDeg = st.minAngleAfterDeg;
    r.subFloorTriangles = st.subFloorTriangles;
    r.sub10Triangles = st.sub10Triangles;
    r.worstFaceQuality = st.worstFaceQuality;
    r.subQualityTriangles = st.subQualityTriangles;
    r.qualityHistogram = st.qualityHistogram;
    r.selfIntersectingPairs = st.selfIntersectingPairs;
    r.maxDeviation = st.maxDeviation;
    r.gradingSplits = st.gradingSplits;
    r.maxNeighborEdgeRatio = st.maxNeighborEdgeRatio;
    r.ok = st.ok;
    r.error = st.ok ? std::string() : st.error;
    return r;
}
RemeshStageReport makeStageReport(const char* name, const SurfaceMesh& before,
                                         const SurfaceMesh& after, const RemeshReport& counts,
                                         const TriIndex& origIndex, const SizeField& sizes,
                                         const RemeshLimits& lim, bool baseOk) {
    RemeshStageReport st;
    st.name = name;
    st.facesBefore = before.tris.size();
    st.facesAfter = after.tris.size();
    st.vertsAfter = after.verts.size();
    st.areaBefore = totalArea(before);
    st.areaAfter = totalArea(after);
    st.minAngleBeforeDeg = minSurfaceAngleDeg(before);
    st.minAngleAfterDeg = minSurfaceAngleDeg(after);
    st.splits = counts.splits;
    st.collapses = counts.collapses;
    st.flips = counts.flips;
    st.flipBatches = counts.flipBatches;
    st.flipFinalBatchSwaps = counts.flipFinalBatchSwaps;
    st.smoothIters = counts.smoothIters;
    st.smoothStopReason = counts.smoothStopReason;
    st.smoothDeltaWorstQ = counts.smoothDeltaWorstQ;
    st.smoothDeltaMinAngleDeg = counts.smoothDeltaMinAngleDeg;
    const auto q = assessSurfaceQuality(after, lim.minFaceQuality);
    st.worstFaceQuality = q.worst;
    st.subQualityTriangles = q.subQuality;
    st.qualityHistogram = q.histogram;
    const auto low = lowAngleCounts(after, lim.minAngleFloorDeg);
    st.subFloorTriangles = low.first;
    st.sub10Triangles = low.second;
    st.selfIntersectingPairs = countSelfIntersections(after);
    st.maxDeviation = 0.0;
    for (const auto& v : after.verts)
        st.maxDeviation = std::max(st.maxDeviation, origIndex.distance(v));
    fillSizeMetrics(after, sizes, lim, st.sizeViolations, st.maxSizeRatio);
    const double drift = st.areaBefore > 0.0
                             ? std::abs(st.areaAfter - st.areaBefore) / st.areaBefore
                             : std::numeric_limits<double>::infinity();
    const bool wt = watertightReport(after).watertight;
    st.watertight = wt;
    st.ok = baseOk && wt && drift <= lim.maxAreaDrift;
    if (!st.ok) {
        if (!wt) st.error = "stage broke watertightness";
        else if (drift > lim.maxAreaDrift) st.error = "stage area drift exceeded tolerance";
        else st.error = "stage failed";
    }
    return st;
}
void fillSizeMetrics(const SurfaceMesh& s, const SizeField& sizes,
                            const RemeshLimits& lim, std::size_t& violations,
                            double& maxRatio) {
    violations = 0;
    maxRatio = 0.0;
    // Feature edges are locked and may legitimately be finer than the local
    // target (CAD rims/rims are not refinable by the template), so they are
    // excluded from the size-violation count. They are still reported by
    // maxSizeRatio? No: maxRatio is measured on the same non-feature set.
    HalfEdgeIndex idx(s, {lim.featureAngleDeg});
    for (const auto& e : uniqueEdges(s)) {
        if (idx.isFeatureEdge(e.first, e.second)) continue;
        const auto& a = s.verts[e.first];
        const auto& b = s.verts[e.second];
        const double len = edgeLen(s, e.first, e.second);
        const std::array<double, 3> mid{(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5,
                                        (a[2] + b[2]) * 0.5};
        const double h = sizes.sizeAt(mid);
        const double ratio = len / std::max(h, 1e-30);
        maxRatio = std::max(maxRatio, ratio);
        // Only gross violations count: a split of a splitFactor*h edge
        // legitimately halves to ~0.65h, just below collapseFactor*h, so
        // counting every edge in the outer band would penalize refined meshes
        // for split artifacts. The deadband (2x split / 0.5x collapse) keeps
        // real gross violations and ignores that normal fringe.
        if (ratio > 2.0 * lim.splitFactor || ratio < 0.5 * lim.collapseFactor)
            ++violations;
    }
}
} // namespace remesh_staged_detail
} // namespace meshgen
