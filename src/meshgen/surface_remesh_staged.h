#pragma once

// Staged surface remeshing driver: input -> global limits -> (grading) ->
// quality -> post, with best-stage retention. The existing split/collapse/
// flip/smooth core is the quality engine; this header adds stage metrics and
// keeps the best valid stage instead of blindly keeping the last iteration.
//
// Header-only, Qt-free. `remeshSurface` remains the single-call default path
// and is behavior-compatible; this driver is opt-in at the service/UI level.

#include "meshgen/surface_remesh.h"
#include "meshgen/remesh_engine.h"
#include "meshgen/fix_edge_folds.h"
#include "meshgen/thin_surface.h"
#include "meshgen/curve_remesh.h"
#include "meshgen/triangle_quality.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <vector>

namespace meshgen {

using remesh_detail::applyRemeshPhases;
using remesh_detail::cleanupPhase;
using remesh_detail::edgeLen;
using remesh_detail::gradingPass;
using remesh_detail::lowAngleCounts;
using remesh_detail::minSurfaceAngleDeg;
using remesh_detail::totalArea;
using remesh_detail::uniqueEdges;

struct RemeshStageReport {
    std::string name;
    std::size_t facesBefore = 0;
    std::size_t facesAfter = 0;
    std::size_t vertsAfter = 0;
    double areaBefore = 0.0;
    double areaAfter = 0.0;
    double minAngleBeforeDeg = 0.0;
    double minAngleAfterDeg = 0.0;
    double worstFaceQuality = 0.0;
    std::size_t subQualityTriangles = 0;
    QualityHistogram qualityHistogram{};
    std::size_t subFloorTriangles = 0;
    std::size_t sub10Triangles = 0;
    std::size_t selfIntersectingPairs = 0;
    std::size_t splits = 0;
    std::size_t collapses = 0;
    std::size_t flips = 0;
    std::size_t flipBatches = 0;
    std::size_t flipFinalBatchSwaps = 0;
    int smoothIters = 0;
    std::string smoothStopReason;
    double smoothDeltaWorstQ = 0.0;
    double smoothDeltaMinAngleDeg = 0.0;
    double maxDeviation = 0.0;
    // Stage 1/7 Fix Edge Folds: overlapping face pairs repaired.
    std::size_t foldFacesFixed = 0;
    // Stage 5/7 Thin Surface Processing: flat/step surface counts.
    std::size_t numFlatSurfs = 0;
    std::size_t numStepSurfs = 0;
    // Stage 5/7 Curve Remeshing: curved boundary chains processed.
    std::size_t curveChainsProcessed = 0;
    std::size_t curveVertsAdded = 0;
    // Grading-pass metrics (Task 4); zero when the grading stage is disabled
    // or the growth limit is off.
    std::size_t gradingSplits = 0;
    double maxNeighborEdgeRatio = 0.0;
    bool watertight = false;
    // Size compliance against the remesh size field: edges outside
    // [collapseFactor*h, splitFactor*h] and the worst edge/h ratio. This is
    // what makes the global-limits stage competitive with the input when the
    // input is coarse; without it the face-count tie-break would keep the
    // input and never run the pipeline. Only gross violations are counted
    // (see fillSizeMetrics): split halves legitimately land just below
    // collapseFactor*h, so the raw band would penalize refined meshes.
    std::size_t sizeViolations = 0;
    double maxSizeRatio = 0.0;
    // Convergence bookkeeping for global/quality stages (zero/empty for
    // grading/cleanup/input/post, which do not use the convergence loop).
    int iterationsUsed = 0;      // sweeps run (0 = input best / no sweeps)
    int bestIteration = 0;       // 0 = stage input, else 1-based best sweep
    std::string stoppedReason;   // "stable" / "cap" for converged stages
    bool ok = false;
    std::string error;
};

// Driver tuning only. Stage toggles and coarsenFactor are owned by
// RemeshLimits; duplicating them here let the two drift apart (the service
// used to set both).
struct RemeshStageOptions {
    bool useGrading = false;
    bool useQualityCleanup = false;
    int gradingPasses = 8;
    int cleanupPasses = 8;
};

struct RemeshStagedReport {
    RemeshReport final;                 // metrics of the kept mesh
    std::vector<RemeshStageReport> stages; // metrics only, not meshes
    std::size_t keptStage = 0;          // index into stages (last is "post")
    bool keptFromInput = false;
    std::string keepReason;
    // Resolved-sizing diagnostic for the input surface (MW-P1-1): the
    // size field's effective target/floor/max and absolute chordal cap,
    // plus the area-weighted expected triangle count at those sizes.
    double expectedTriangles = 0.0;
    double resolvedChordalError = 0.0;
    double resolvedHMin = 0.0;
    double resolvedHFloor = 0.0;
    double resolvedHMax = 0.0;
};

namespace remesh_staged_detail {

void fillSizeMetrics(const SurfaceMesh& s, const SizeField& sizes,
                            const RemeshLimits& lim, std::size_t& violations,
                            double& maxRatio);

RemeshStageReport makeStageReport(const char* name, const SurfaceMesh& before,
                                         const SurfaceMesh& after, const RemeshReport& counts,
                                         const TriIndex& origIndex, const SizeField& sizes,
                                         const RemeshLimits& lim, bool baseOk);

RemeshReport reportFromStage(const RemeshStageReport& st);

} // namespace remesh_staged_detail

RemeshStagedReport remeshSurfaceStaged(SurfaceMesh& surf, const SizeField& sizes,
                                              const RemeshLimits& lim,
                                              const RemeshStageOptions& opts = {});

} // namespace meshgen