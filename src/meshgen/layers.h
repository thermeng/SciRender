#pragma once

// Boundary-layer prism generator: extrudes a stack of prism layers from a
// wall surface patch along smoothed vertex normals (into the solid or into
// the fluid, see BoundaryLayerSettings::extrudeInward), with medial-axis and
// face-thickness guards and collapse accounting.
//
// The output is a closed prism block (wall faces on the bottom, offset surface
// on top, lateral quads where the wall has boundary edges), ready to be
// stitched into the octree volume mesh.

#include "mesh/Mesh.h"
#include "meshgen/surface.h"

#include <cstddef>
#include <string>

namespace meshgen {

struct BoundaryLayerSettings {
    int nLayers = 3;
    double expansionRatio = 1.2;      // layer growth, [1, 2]
double totalThickness = 0.0;      // 0 = derive a default from the wall extent
    double firstLayerThickness = 0.0; // 0 = derive from the total; > 0 overrides
    // Aspect-ratio offset: > 0 overrides the scalar first layer
    // with a per-vertex first height = mean incident edge length / ratio
    // (prism base length / layer height). 0 = off.
    double firstAspectRatio = 0.0;
    // A stack thinner than this percentage of the schedule's total is
    // retracted to zero instead of being left as a sliver (0 = off).
    double minThicknessPct = 10.0;
    // Largest share (percent) of a narrow gap the prism stack may fill.
    // 0 is invalid.
    double gapFillPct = 30.0;
    // Cap on the total stack height as a multiple of the shortest wall edge
    // (0 = no cap).
    double maxFaceThicknessRatio = 0.0;
    int nSmoothSurfaceNormals = 1;
    // Extrude against the wall normal (into the solid, the default) or along
    // it (into the fluid, what the volume mesher needs).
    bool extrudeInward = true;
    int layerRetries = 3;
};

struct BoundaryLayerReport {
    std::size_t wallFaces = 0;
    std::size_t layersBuilt = 0;      // tallest stack over the patch (terraced)
    std::size_t minLayersBuilt = 0;   // shortest non-zero stack over the patch
    std::size_t collapsedLayers = 0;  // sum of unsupported layers per vertex
    std::size_t zeroLayerVertices = 0;
    double wallArea = 0.0;
    double zeroLayerAreaFraction = 0.0;
    double firstLayer = 0.0;
    double minFirstLayer = 0.0;       // actual thinnest first layer built
    double totalThickness = 0.0;      // the requested/achieved stack schedule
    double requestedTotalThickness = 0.0;
    double achievedTotalThickness = 0.0;
    double achievedMinThickness = 0.0; // thinnest non-zero stack actually built
    // Smallest medial/shortest-edge offset any wall vertex supports: when the
    // requested first layer is thicker, no vertex gets a full layer and the
    // build aborts. A driver can cap its stack to (a fraction of) this value.
    double minSupportedThickness = 0.0;
    double volume = 0.0;
    bool ok = false;
    std::string error;
};

// Validates prism-layer settings without touching a wall. Returns an empty
// string when valid, else a human-readable reason.
std::string validateBoundaryLayerSettings(const BoundaryLayerSettings& settings);

// Extrudes `wall` (a consistently oriented surface patch; its triangle normals
// point out of the solid) along its normals. Returns an empty prism mesh and
// fills report.error on invalid input or when too much of the wall cannot
// support a layer (E_LAYER_COLLAPSE).
struct BoundaryLayerMesh {
    fvm::Mesh<3> prisms;
    // Outer offset surface (the block's whole outer interface): the roof, one
    // triangle per wall triangle with its vertex ids in the same order as the
    // wall's (each vertex sits at the top its own medial/shortest-edge guard
    // supports), plus the step walls of a terraced stack and the lateral sides
    // of an open wall patch, so the front is closed whenever the wall is.
    // A wall triangle whose three vertices all support no layer keeps its
    // front triangle at the wall itself (no prism sits behind it, so the fluid
    // touches the wall there directly).
    SurfaceMesh front;
};
BoundaryLayerMesh buildBoundaryLayers(const SurfaceMesh& wall,
                                      const BoundaryLayerSettings& settings,
                                      BoundaryLayerReport& report);

} // namespace meshgen

