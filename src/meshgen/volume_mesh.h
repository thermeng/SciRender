#pragma once

// Octree volume mesher: builds the background field over an axis-aligned box,
// classifies it against a closed input surface and assembles a conforming
// polyhedral mesh of the fluid region (box minus solid). The seed point picks
// the fluid side; only exterior flow (seed outside the surface) is supported.
//
// Stages so far: octree + 2:1 balance + classification + conforming assembly
// (hanging nodes are split so every face matches its neighbour exactly).
// Cut-cell clipping, refinement regions and boundary layers extend this.

#include "mesh/Mesh.h"
#include "meshgen/octree.h"
#include "meshgen/size_field.h"
#include "meshgen/surface.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace meshgen {

// One arbitrary refinement region: a shape in space refined to an absolute
// octree level. Box uses a/b as opposite corners, Sphere uses a as the centre
// and radius, Cylinder uses the segment a-b as its axis and radius.
struct RefinementRegion {
    enum class Shape { Box, Sphere, Cylinder };
    Shape shape = Shape::Box;
    std::array<double, 3> a{0.0, 0.0, 0.0};
    std::array<double, 3> b{0.0, 0.0, 0.0};
    double radius = 0.0;
    int level = 0; // target level (absolute, clamped to maxLevel)
};

struct VolumeMeshSettings {
    double hMin = 0.1; // finest cell size, used around the surface
    double hMax = 0.0; // coarsest cell size; 0 = the whole box (root level)
    // locationInMesh: must be inside the box and outside the surface.
    std::array<double, 3> seed{0.0, 0.0, 0.0};
    // Surface band level (cells the surface passes through) and the finer
    // feature-capture band level around sharp edges; -1 = maxLevel / surface.
    int levelSurfaceMin = -1;
    int levelSurfaceMax = -1;
    double featureAngleDeg = 45.0; // dihedral above which an edge is a feature
    double distanceBand = 0.0;     // refine within this distance of the surface
    int distanceBandLevel = -1;    // -1 = levelSurfaceMin
    int transitionCells = 0;       // extra buffer rings around level jumps
    // Boundary-layer slabs inside cut cells: `layerCount` slabs of geometric
    // thickness (ratio `layerExpansion`) totalling `layerTotalThickness`,
    // measured inward from the wall. 0 layers = off.
    int layerCount = 0;
    double layerExpansion = 1.2;
    double layerTotalThickness = 0.0;
    std::vector<RefinementRegion> regions;
    // Shared sizing: when set, the local cell size comes from this field
    // (the same one the surface remesher used), so the volume mesh follows
    // Base Size, curvature, proximity, floor and growth exactly. hMin/hMax
    // are then only fallbacks for the bounds it cannot express.
    const SizeField* sizeField = nullptr;
    // Optional names for the six domain-box faces (xmin, xmax, ymin, ymax,
    // zmin, zmax). Empty entries fall back to surface_1..surface_6.
    std::array<std::string, 6> boxPatchNames{};
    // Background fill strategy: true keeps the octree background mesh; false
    // uses the prism-first path (wall prisms + Delaunay core fill).
    bool useOctreeBackground = true;
};

struct VolumeMeshReport {
    std::vector<std::pair<std::string, std::size_t>> patches; // name, face count
    std::array<std::size_t, 16> leavesByLevel{};
    std::size_t cells = 0;
    std::size_t faces = 0;
    std::size_t vertices = 0;
    std::size_t fluidLeaves = 0;
    std::size_t solidLeaves = 0;
    std::size_t cutLeaves = 0;
    std::size_t cutCellsClipped = 0;    // cut cells clipped by their plane
    std::size_t cutCellsApproximated = 0; // no usable plane: kept whole
    std::size_t cutCellsDropped = 0;    // cap failed / cell degenerated
    std::size_t nonManifoldFaces = 0;
    double fluidVolume = 0.0;
    std::string error;
};

// Sanitize the six user-supplied box-face names: empty entries become
// surface_1..surface_6, duplicates get a numeric suffix, and "wall" is avoided.
std::array<std::string, 6> resolveBoxPatchNames(
    const std::array<std::string, 6>& requested);

// Meshes the fluid side of `surf` inside [boxMn, boxMx]. `surf` may be empty
// (a plain box, useful for tests). Returns an empty mesh and fills
// report.error on invalid input.
fvm::Mesh<3> generateVolumeMesh(const SurfaceMesh& surf, const std::array<double, 3>& boxMn,
                               const std::array<double, 3>& boxMx,
                               const VolumeMeshSettings& settings, VolumeMeshReport& report);

} // namespace meshgen
