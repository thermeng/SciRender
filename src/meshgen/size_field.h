#pragma once

// Graded target edge length over the domain:
//   sizeAt(x) = clamp(hMin * (1 + growth * d(x) / hMin), hMin, hMax)
// with d(x) the distance to the input surface. Owns a copy of the surface
// so the borrowed TriIndex pointer stays valid for the field's lifetime.

#include "meshgen/classify3d.h"
#include "meshgen/surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <map>
#include <utility>
#include <vector>

namespace meshgen {

struct SizeFieldLimits {
    double hMin = 0.05;
    double hFloor = 0.0; // 0 => hMin; explicit floor below the target for
                         // curvature/chordal/LFS refinement (minimum size)
    double growth = 0.5; // per hMin of wall distance (legacy linear law)
    double volumeGrowthRate = 0.0; // >0: exponential exponential law hMin*rate^(d/hMin); 0 = legacy linear
    double hMax = 0.0;   // 0 => 0.08 * domain diagonal
    // Resolve thin features (e.g. a knife-edge trailing edge) below hMin:
    // the target size is capped by lfsScale * (shortest incident edge of
    // the closest surface triangle). 0 disables the cap. The CFD body-fit
    // path enables this explicitly; it stays off by default so generic
    // remeshing keeps the pure size-field behavior.
    double lfsScale = 0.0;
    // Curvature-aware sizing (all neutral/off by default so existing callers
    // and the pure size-field behavior are unchanged unless explicitly tuned).
    //   curvatureAngleDeg: max normal-angle change theta_max per edge (deg).
    //     h_angle = theta_max / max(kappa, eps). 0 disables.
    //   maxChordalError: max sagitta/chordal deviation delta_max. 0 disables.
    //     h_chord = sqrt(8 * delta_max / max(kappa, eps)).
    //   gradationRate: neighbor growth limit g (h_i <= g*h_j across edges).
    //     <=1 (or non-finite) disables; >1 enables the gradation pass.
    double curvatureAngleDeg = 0.0;
    double maxChordalError = 0.0;
    double gradationRate = 0.0;
    // curvature controls: # Pts/circle defines the 360-degree
    // discretization (theta_max per edge = 360/N degrees) and overrides
    // curvatureAngleDeg when > 0; Max # Pts/circle is an upper bound on N
    // (h is never refined below circumference/maxN).
    double curvaturePtsPerCircle = 0.0;
    double maxCurvaturePtsPerCircle = 0.0;
    // proximity refinement: refine where a second surface sheet is
    // within [searchFloor, searchCeiling] of a vertex; target = gap /
    // pointsInGap. searchCeiling <= 0 uses hMax. searchDirection: 0 inside,
    // 1 outside, 2 both (the mesh-only engine applies both).
    bool proximityRefinement = false;
    double proximityPointsInGap = 3.0;
    double proximitySearchFloor = 0.0;
    double proximitySearchCeiling = 0.0;
    int proximitySearchDirection = 2;
};

class SizeField {
  public:
    SizeField(const SurfaceMesh& s, const std::array<double, 3>& domMn,
              const std::array<double, 3>& domMx, const SizeFieldLimits& lim = {});

    double sizeAt(const std::array<double, 3>& p) const;

    // Graded base size at a distance from the surface: the growth law alone
    // (exponential rate or linear growth), clamped to the size bounds, with no
    // curvature/proximity cap. Exposed so a caller that already knows the
    // distance can compose its own refinement law.
    double gradedSizeAt(double distance) const;

    double hMin() const { return hMin_; }
    double hFloor() const { return hFloor_; }
    double hMax() const { return hMax_; }

  private:
    // Deterministic neighbor-gradation: limit adjacent size ratio to g in both
    // directions (h_i <= g*h_j) with fixed-order Gauss-Seidel sweeps until
    // stable (bounded iterations). Sizes are floored/clamped to [hMin,hMax].
    static void gradationPass(std::vector<double>& vsize, double g, double hMin,
                              double hMax, const SurfaceMesh& s);

  private:
    SurfaceMesh surf_;
    TriIndex index_;
    double hMin_ = 0.05;
    double hFloor_ = 0.0;
    double growth_ = 0.5;
    double volumeGrowthRate_ = 0.0; // >0: exponential law (Volume Growth Rate)
    double hMax_ = 0.0;
    double dCap_ = std::numeric_limits<double>::infinity();
    std::vector<double> lfs_;
    double lfsScale_ = 0.0;
    // Curvature-aware sizing state (populated only when enabled; neutral/off
    // by default so the pure size-field behavior is unchanged).
    double curvatureAngle_ = 0.0;   // theta_max (deg)
    double maxPtsPerCircle_ = 0.0;  // Max # Pts/circle (0 = no cap)
    bool proxOn_ = false;           // proximity refinement
    double proxN_ = 3.0;            // # Points in a gap
    double proxFloor_ = 0.0;        // Search Floor
    double proxCeil_ = 0.0;         // Search Ceiling (0 => hMax)
    int proxDir_ = 2;               // 0 inside, 1 outside, 2 both
    double maxChordal_ = 0.0;       // delta_max
    double gradationRate_ = 0.0;    // g, 0 = disabled
    std::vector<double> kappa_;     // per-vertex curvature (1/length), 0 = flat
    std::vector<double> curvLimit_; // per-vertex min(h_angle,h_chord), inf = flat
    std::vector<double> vsize_;     // per-vertex floored size + gradation
};

} // namespace meshgen
