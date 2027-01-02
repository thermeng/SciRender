#pragma once

// meshgen/volume_meshing.h
//
// Deep volume-meshing module: one request/report and one entry point with the
// backend choice inside (prism-first vs octree). The consumer reads a single
// report shape; backend-specific data (cut-cell stats, front-recovery stats,
// layer guards) is carried as optional fields on that report. Shared setup
// (domain/seed/hMax/size field/backend settings) stays local to the module.

#include "meshgen/prism_volume.h"
#include "meshgen/surface.h"
#include "meshgen/size_field.h"
#include "meshgen/volume_mesh.h"

#include <array>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace meshgen {

struct VolumeMeshConfig {
    std::array<double, 3> domainMin{};
    std::array<double, 3> domainMax{};
    double hMin = 0.0; // fallback only; the size field is authoritative
    double hMax = 0.0;
    std::array<double, 3> seed{};
    bool prismFront = true;
    CoreFillMode coreFill = CoreFillMode::Tetrahedral; // prism-front core fill
    bool remeshBoxFaces = false; // prism-front: remesh box faces into the fill
    const SurfaceMesh* boxSurface = nullptr; // union-remeshed box shell (optional)
    // Prism knobs (layerCount 0 disables boundary-layer prisms).
    int prismLayerCount = 0;
    double prismExpansion = 1.2;
    double prismThicknessTotal = 0.0;
    double prismFirstLayerThickness = 0.0; // 0 = derive from total
    double prismFirstAspectRatio = 0.0;    // >0: aspect-ratio offset mode
    double prismMinThicknessPct = 10.0;
    double prismGapFillPct = 30.0;
    double prismMaxLayerEdge = 0.0;
    std::array<std::string, 6> boxPatchNames{};
};

struct UnifiedVolumeReport {
    // Common shape (both backends).
    std::size_t cells = 0;
    std::size_t faces = 0;
    std::size_t vertices = 0;
    std::size_t nonManifoldFaces = 0;
    double fluidVolume = 0.0;
    std::vector<std::pair<std::string, std::size_t>> patches;
    std::string error;

    bool prismFront = false;
    bool prismsSkipped = false;

    // Prism-front extras.
    std::size_t prismCells = 0;
    std::size_t tetCells = 0;
    std::size_t polyhedraCells = 0;
    std::size_t boxFillPoints = 0;
    std::size_t refinedPoints = 0;
    std::size_t smoothedPoints = 0;
    std::size_t advFrontPoints = 0;
    std::size_t improvedFlips = 0;
    std::size_t layers = 0;
    std::size_t layersRequested = 0;
    std::size_t layersScheduled = 0;
    std::size_t minLayers = 0;
    double firstLayer = 0.0;
    double minFirstLayer = 0.0;
    double firstLayerRequested = 0.0;
    std::size_t truePrismCells = 0;
    std::size_t mixedPrismCells = 0;
    std::size_t zeroLayerVertices = 0;
    std::size_t frontRecovered = 0;
    std::size_t frontTriangles = 0;
    std::size_t frontConstrainedKept = 0;
    std::size_t frontConstrainedTotal = 0;
    std::size_t points = 0;
    std::size_t collapsedLayers = 0;
    double zeroLayerAreaFraction = 0.0;
    double requestedTotalThickness = 0.0;
    double achievedTotalThickness = 0.0;
    double minSupportedThickness = 0.0;
    double prismVolume = 0.0;
    std::string warning;

    // Octree extras.
    std::size_t cutLeaves = 0;
    std::size_t cutCellsClipped = 0;
    std::size_t cutCellsApproximated = 0;
    std::size_t cutCellsDropped = 0;
    std::size_t fluidLeaves = 0;
    std::size_t solidLeaves = 0;
    std::array<std::size_t, 16> leavesByLevel{};

    // Effective backend settings (sizeField intentionally not stored; the
    // caller owns the field). Used for logging/report shaping.
    PrismVolumeSettings prismSettings{};
    VolumeMeshSettings octreeSettings{};

    bool ok() const { return error.empty(); }
};

struct VolumeMeshResult {
    fvm::Mesh<3> mesh; // empty when the fill failed
    UnifiedVolumeReport report;
};

// Fills the domain with a volume mesh using cfg.prismFront to select the
// backend. Returns the mesh and the unified report; on failure mesh is empty
// and report.error explains why.
VolumeMeshResult generateVolumeMesh(const SurfaceMesh& surface, const SizeField& sizes,
                                    const VolumeMeshConfig& cfg);

// Backend-specific detail appended to the volume report (the prism layer
// stats or the octree cut-cell breakdown), in the same shape as before.
std::string formatVolumeDetail(const UnifiedVolumeReport& report);

} // namespace meshgen
