#pragma once

// meshgen/mesh_pipeline.h
//
// Deep mesh pipeline: one entry point that owns the whole domain sequence -
// repair/self-intersection gate, watertight gate, solid normalization, the
// shared size field, staged surface remeshing, and volume fill (prism-first or
// octree) - and returns one structured result. Adapters (cfd/UI) translate
// their app types into MeshPipelineOptions and map the result back to their
// output types; they no longer own the step order or the volume dispatch.

#include "meshgen/prism_volume.h"
#include "meshgen/surface.h"
#include "meshgen/surface_remesh_staged.h"
#include "meshgen/volume_mesh.h"
#include "meshgen/volume_meshing.h"

#include <array>
#include <cstddef>
#include <string>

namespace meshgen {

struct MeshPipelineOptions {
    // Surface remeshing: algorithm limits + staged driver toggles.
    RemeshLimits remesh;
    RemeshStageOptions remeshStages;
    // Size field. hMin is the effective surface target, hMax the coarse cap;
    // the same field is used by the remesh and the volume fill (one sizing
    // policy for both stages).
    SizeFieldLimits sizeField;
    // Resolved domain box and the characteristic size (Base Size) for the
    // volume/remesh sizing and reporting.
    std::array<double, 3> domainMin{};
    std::array<double, 3> domainMax{};
    // Seed (locationInMesh) for the volume fill. When hasSeed is false
    // the pipeline derives it from the domain (domainMin + 1e-3*D) as
    // before; the mesher passes the resolver's seed (FD-P0-1).
    std::array<double, 3> seed{};
    bool hasSeed = false;
    double baseSize = 0.0;

    // Volume fill. When false, only the remeshed surface is produced.
    bool volumeMesh = false;
    bool prismFront = true;
    CoreFillMode coreFill = CoreFillMode::Tetrahedral; // prism-front core fill
    bool remeshBoxFaces = true; // prism-front: remesh box faces into the fill
    // Prism knobs; the pipeline builds PrismVolumeSettings with the shared size
    // field. layerCount 0 disables boundary-layer prisms.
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

struct MeshPipelineResult {
    // Surface path (always produced; the remeshed surface is what the volume
    // fill starts from).
    SurfaceMesh surface;
    RemeshReport remesh;
    RemeshStagedReport staged;
    bool remeshOk = false;
    bool surfaceWatertight = false; // for adapter log/report lines
    std::size_t trisInput = 0;
    std::size_t trisRemeshed = 0;
    std::size_t vertsRemeshed = 0;
    double effHMin = 0.0;
    std::string repairSummary;

    // Volume path (empty when !volumeMesh or on failure).
    VolumeMeshResult volume;
    VolumeMeshConfig volumeConfig;
    bool volumeOk = false;

    // Resolved context (echoed for adapters/logging).
    std::array<double, 3> domainMin{};
    std::array<double, 3> domainMax{};
    double baseSize = 0.0;

    // Refusal/failure reason (empty on success).
    std::string error;
    bool ok() const { return error.empty(); }
};

// Runs the full sequence on an already-loaded surface (the input is
// repaired/normalized in place). On refusal/failure,
// error holds the reason and ok() is false; partial results (e.g. the
// remeshed surface) may still be valid for diagnostics.
MeshPipelineResult runMeshPipeline(SurfaceMesh& input, const MeshPipelineOptions& opts);

} // namespace meshgen
