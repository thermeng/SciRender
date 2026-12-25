#pragma once

// stage 5/7: Thin Surface Processing. Detects flat surface regions and
// coarsens them by collapsing interior edges, producing visibly larger/flatter
// triangles on flat regions (e.g. cylinder caps). Matches reference's
// "thinSurface.numFlatSurfs" property tracking but actually remeshes.
//
// Header-only, Qt-free. `thinSurfaceStage` is opt-in via the staged driver;
// `remeshSurface` is unaffected.

#include "meshgen/classify3d.h"
#include "meshgen/surface.h"
#include "meshgen/surface_halfedge.h"
#include "meshgen/surface_remesh.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

namespace meshgen {

// Result of the Thin Surface Processing stage.
struct ThinSurfaceResult {
    SurfaceMesh mesh;          // full surface; equals input when skipped
    bool ok = false;           // stage succeeded
    std::string error;         // non-empty when ok == false
    std::size_t numFlatSurfs = 0;          // flat surface count
    std::size_t numStepSurfs = 0;          // step surface count
    std::size_t numFlatSurfsRemoved = 0;   // flat surfaces coarsened
    std::size_t numStepSurfsRemoved = 0;   // step surfaces coarsened
    bool ran = false;          // stage actually ran (not early-exit)
    bool watertight = false;   // output mesh watertight?
};

// Detect flat surfaces: connected regions of faces where adjacent face
// normals differ by less than flatThresholdDeg.
ThinSurfaceResult thinSurfaceStage(
    const SurfaceMesh& s, const SizeField& sizes, double featureAngleDeg,
    double collapseFactor);

} // namespace meshgen
