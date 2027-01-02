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
    double gradationRate = 1.0; // grading pass: split an edge longer than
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
    int flipMaxBatches = 12; // bounded flip sweeps until a batch swaps nothing
    int smoothMaxIterations = 8; // quality-stage bounded smooth-loop cap
    double maxAreaDrift = 1e-2; // ok requires area drift <= this fraction
};

struct RemeshReport {
    std::size_t splits = 0;
    std::size_t collapses = 0;
    std::size_t flips = 0;
    // Flip-convergence bookkeeping (last flipPhase call on a cumulative
    // report): batches run and swaps in the final batch (0 = settled).
    std::size_t flipBatches = 0;
    std::size_t flipFinalBatchSwaps = 0;
    // Bounded smooth-loop bookkeeping (quality stage; 0/empty elsewhere).
    int smoothIters = 0;
    std::string smoothStopReason; // plateau / zero-motion / cap / no-change
    double smoothDeltaWorstQ = 0.0;
    double smoothDeltaMinAngleDeg = 0.0;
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



// Internals (phase engine, helpers, stage contract) live in
// remesh_engine.h; this header exposes the single-call API only.

RemeshReport remeshSurface(SurfaceMesh& surf, const SizeField& sizes,
                                  const RemeshLimits& lim = {});

// Axis-aligned box shell (6 faces, outward orientation) grid-seeded at
// ~target spacing per axis, for union surface remeshing / farfield seeding.
SurfaceMesh makeBoxShellSurface(const std::array<double, 3>& mn,
                                const std::array<double, 3>& mx, double target);

} // namespace meshgen
