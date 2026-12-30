#pragma once

// stage 5/7: Thin Surface Processing. Detects flat surface regions and
// coarsens them by collapsing interior edges, producing visibly larger/flatter
// triangles on flat regions (e.g. cylinder caps). Matches reference's
// "thinSurface.numFlatSurfs" property tracking but actually remeshes.
//
// Internal stage: Thin Surface Processing. Implements the single
// remesh_engine stage contract; the staged driver is the only caller.

#include "meshgen/remesh_engine.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <string>
#include <unordered_set>
#include <vector>

namespace meshgen {



// Detect flat surfaces: connected regions of faces where adjacent face
// normals differ by less than flatThresholdDeg.
RemeshStageResult runThinSurfaceStage(const RemeshStageInput& in);

} // namespace meshgen
