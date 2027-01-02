#pragma once

// Prism-first volume meshing: extrude boundary-layer prisms from the wall,
// then fill the remaining fluid domain with a Delaunay tetrahedralization
// seeded by the prism front. The front triangles are passed as constrained
// faces to the Delaunay insertion and recovered as fill faces where they
// never formed, so prisms and tets share exact faces.
// Fill Mode = Polyhedra dualizes the assembled prism+tet mesh (see
// CoreFillMode).

#include "mesh/Mesh.h"
#include "meshgen/layers.h"
#include "meshgen/surface.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace meshgen {

class SizeField;

// Core fill mode behind the prism front: Tetrahedral keeps the Delaunay
// tets as-is; Polyhedra dualizes the assembled prism+tet mesh into
// polyhedral cells (one per primal vertex, prism layers preserved
// topologically).
enum class CoreFillMode { Tetrahedral, Polyhedra };

struct PrismVolumeSettings {
    BoundaryLayerSettings layers;
    double hMax = 0.0; // far-field spacing on the box (0 = box extent / 4)
    std::array<double, 3> seed{0.0, 0.0, 0.0}; // locationInMesh (outside the solid)
    const SizeField* sizeField = nullptr; // optional graded interior spacing
    CoreFillMode coreFill = CoreFillMode::Tetrahedral;
    // Remesh the outer domain box as its own surface at the farfield size
    // (hMax) and seed its points into the fill, so box faces triangulate
    // regularly instead of Delaunay fans from sparse lattice corners.
    bool remeshBoxFaces = false;
    // Pre-remeshed box shell from a union surface remesh (pipeline path);
    // when set, its points/field are used instead of remeshing the box here.
    const SurfaceMesh* boxSurface = nullptr;
    // Skewness-based refinement sweeps (0 = off): worst tets get centroid
    // insertions, worst-first, per sweep, with re-Delaunay between sweeps.
    int refineLevels = 2;
    // Interior-point smoothing sweeps before the final Delaunay (0 = off):
    // movable lattice points move toward neighbor centroids under guards.
    int smoothIterations = 2;
    // Advancing-front interior points: offset layers along front normals
    // with geometric growth, seeded before the lattice fill (lattice
    // points near an advancing-front point are suppressed).
    bool advancingFront = true;
    // Template-octree interior points (leaf centres, PDF-refined + 2:1
    // balanced) instead of lattice-corner points.
    bool templateOctree = true;
    // Final-mesh improve sweeps on the assembled prism+tet mesh (0 = off):
    // interior smoothing + quality edge flips, prism/front/box vertices frozen.
    int improveIterations = 2;
    // Optional names for the six domain-box faces (xmin..zmax).
    std::array<std::string, 6> boxPatchNames{};
};

struct PrismVolumeReport {
    std::vector<std::pair<std::string, std::size_t>> patches;
    std::size_t prismCells = 0;       // cells in the kept prism block (mixed included)
    std::size_t truePrismCells = 0;   // nv==6 && nf==5
    std::size_t mixedPrismCells = 0;  // other prism-block cells
    std::size_t tetCells = 0;
    std::size_t polyhedraCells = 0; // agglomerated core cells (Polyhedra fill only)
    std::size_t boxFillPoints = 0;  // remeshed box-face points seeded into the fill
    std::size_t refinedPoints = 0;  // centroid insertions from refinement sweeps
    std::size_t smoothedPoints = 0; // interior point moves from smoothing sweeps
    std::size_t advFrontPoints = 0; // advancing-front interior points seeded
    std::size_t improvedFlips = 0;  // quality flips in final-mesh improve sweeps
    std::size_t zeroLayerVertices = 0;
    double zeroLayerAreaFraction = 0.0;
    std::size_t collapsedLayers = 0;
    double minSupportedThickness = 0.0;
    std::size_t points = 0; // total fill points (front + lattice)
    std::size_t vertices = 0;
    std::size_t faces = 0;
    std::size_t nonManifoldFaces = 0;
    std::size_t frontTriangles = 0;
    std::size_t frontRecovered = 0;
    std::size_t frontConstrainedKept = 0;  // front faces present after constrained Delaunay (pre-recovery)
    std::size_t frontConstrainedTotal = 0; // valid constrained front faces requested
    std::size_t layersRequested = 0; // stack asked for
    std::size_t layersScheduled = 0; // stack of the last prism build (after peeling)
    std::size_t layers = 0;          // tallest stack actually built
    std::size_t minLayers = 0;       // shortest non-zero stack actually built
    bool prismsSkipped = false;      // wall too tight: filled without a prism block
    double firstLayer = 0.0;         // first-layer thickness of the last prism build
    double minFirstLayer = 0.0;      // actual thinnest first layer built
    double firstLayerRequested = 0.0; // first layer implied by the request
    double requestedTotalThickness = 0.0;
    double achievedTotalThickness = 0.0;
    double fluidVolume = 0.0;
    double prismVolume = 0.0;
    std::string warning;             // non-fatal quality/limit note
    std::string error;
};

// Meshes the fluid side of `surf` inside [boxMn, boxMx] with prisms at the wall
// and tets in the core. The prisms always extrude into the fluid (from the wall
// to the front), whatever BoundaryLayerSettings::extrudeInward says. The wall
// must be watertight; open patches are rejected. Returns an empty mesh and
// fills report.error on invalid input.
fvm::Mesh<3> generatePrismVolumeMesh(const SurfaceMesh& surf,
                                    const std::array<double, 3>& boxMn,
                                    const std::array<double, 3>& boxMx,
                                    const PrismVolumeSettings& settings,
                                    PrismVolumeReport& report);

// Validates an assembled prism volume mesh: every cell must have a positive
// finite volume and the face topology must be closed (no face shared by more
// than two cells). Returns an empty string when valid, else the reason.
std::string validatePrismVolumeMesh(const fvm::Mesh<3>& mesh);

} // namespace meshgen
