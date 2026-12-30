#pragma once

// Mesher service: STL file -> welded SurfaceMesh -> watertight gate ->
// surface remeshing -> remesh-preview or prism-first/octree volume output.
// Qt-free; the UI drives this from its worker thread (see CfdController::generateFromStl).

#include "cfd/cfd_mesh_adapter.h"
#include "cfd/domain_resolver.h"
#include "cfd/mesh_quality.h"
#include "meshgen/flow.h"
#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/size_field.h"

#include <algorithm>
#include <array>
#include <cstddef>
#include <functional>
#include <optional>
#include <string>
#include <utility>

namespace cfd {

enum class MesherMode { RemeshPreview, Volume, Refused };

const char* mesherModeName(MesherMode m);

// Surface-remeshing options exposed by the UI's "Remesher Settings" section.
// Sizing derives from Base Size (MesherRequest::hMin, 0 = auto) via the
// percentage controls below; this struct holds those knobs plus the remesh
// algorithm options. Defaults match the current mesher pipeline (2 % area
// drift), not the standalone remeshSurface default (1 %).
struct RemeshSettings {
    // meshgen::RemeshLimits
    int iterations = 5;
    double splitFactor = 1.3;
    double collapseFactor = 0.7;
    double minAngleDeg = 20.0;
    double minAngleFloorDeg = 5.0;
    double featureAngleDeg = 45.0;
    double maxAreaDrift = 2e-2;

    // meshgen::SizeFieldLimits for the surface-remesh step and the volume
    // fill (the prism fill follows the same field).
    // Base-Size-relative sizing: Base Size is MesherRequest::hMin.
    double targetSurfaceSizePct = 100.0; // Target Surface Size % of Base Size
    double maxSizePct = 1000.0;          // Max Size % of Base Size (surface and volume)
    double volumeGrowthRate = 1.2;       // Volume Growth Rate (1.0-2.0)
    std::optional<double> lfsScale; // nullopt = path default (0 preview, 1 body-fit/core)
    double curvatureAngleDeg = 10.0;  // default (0 = off)
    // Curvature controls: # Pts/circle (0 = use curvatureAngleDeg) and
    // Max # Pts/circle (0 = no cap).
    double curvaturePtsPerCircle = 0.0;
    double maxCurvaturePtsPerCircle = 0.0;
    // Surface Proximity Properties. Search floor/ceiling are percentages
    // of Base Size (ceiling 0 = the size field's hMax). Off by default: our
    // mesh-only gap search cannot yet distinguish a real opposite sheet from
    // an ordinary neighbor triangle on the same surface, so enabling it
    // refines everything to the floor. Direction-aware proximity is the
    // remaining piece before it can default on.
    bool proximityRefinement = false;
    double proximityPointsInGap = 2.0;
    double proximitySearchFloorPct = 0.0;
    double proximitySearchCeilingPct = 10.0;
    int proximitySearchDirection = 2;  // 0 inside, 1 outside, 2 both
    double maxChordalError = 0.01;    // default (0 = off)
    // Single grading knob (migrated from the old separate surfaceGrowthRate:
    // an old value is mapped once, taking the stricter enabled value, then dropped).
    double gradationRate = 1.3;      // max neighbor size ratio; <=1 off
    // Boundary-layer prisms at the wall (prism-first volume path).
    bool prismLayers = true;       // build prisms at all
    int prismLayerCount = 3;       // layers per wall patch (terraced)
    double prismExpansion = 1.2;   // layer growth ratio (1-2)
    double prismThicknessPct = 40.0; // total stack thickness, % of Base Size
    // A stack thinner than this percentage of the request is retracted to
    // zero instead of left as a sliver (0 = off).
    double prismMinThicknessPct = 10.0;
    // Largest share of a narrow gap the prism stack may fill.
    double prismGapFillPct = 30.0;
    // Cap on the total prism height as a multiple of the shortest wall edge
    // (0 = no cap).
    double prismMaxLayerEdge = 0.0;
    double minFaceQuality = 0.05;     // default; 2r/R target (0-0.5, 0-0.2 recommended)
    bool strictMinFaceQuality = false; // final ok=false when sub-quality remains
    double coarsenFactor = 2.0;        // cleanup collapse threshold (>1)
    bool useFixEdgeFolds = true;       // stage 1/7: Fix Edge Folds (default on)
    bool useThinSurface = true;        // stage 5/7: Thin Surface Processing (default on)
    bool useCurveRemesh = true;        // stage 5/7: Curve Remeshing (default on)
    // Staged pipeline (global -> grading -> quality loop -> cleanup -> post);
    // the staged driver is the only surface-remeshing path.
    bool useGrading = true;          // grading pass (default)
    bool useQualityCleanup = true;   // coarsening cleanup stage (default)
    int gradingPasses = 8;
    int cleanupPasses = 8;
    double minSurfaceSizeFraction = 10.0; // Minimum Surface Size % of Base Size (0/100 = no floor)
};

// Remesh settings -> remesh/size-field limits. The single gradationRate
// fans out to both; there is no min/max merge.
meshgen::RemeshLimits remeshLimitsFrom(const RemeshSettings& s);
void applyRemeshSizeField(const RemeshSettings& s, meshgen::SizeFieldLimits& slim,
                          double defaultLfs, double baseSize);

enum class VolumeMesher { Octree, PrismFront };

struct MesherRequest {
    std::string stlPath;
    double hMin = 0.0; // Base Size; 0 = auto: resolved from the model diagonal (~100 cells across)
    bool remeshPreview = false; // return only the remeshed surface for display
    // Build a volume mesh of the fluid domain from the remeshed surface
    // instead of returning the surface preview.
    bool volumeMesh = false;
    VolumeMesher volumeMesher = VolumeMesher::PrismFront;
    RemeshSettings remesh{};
    // Optional already parsed surface for stlPath. The Meshing page keeps one
    // from its watertight check, so Generate does not read and log the STL a
    // second time. Empty = parse stlPath.
    std::optional<meshgen::SurfaceMesh> preloadedSurface;
    // Flow domain (FD-P0-1). Defaults (Auto, +X, Standard 3/6/3) reproduce
    // the previous hidden auto box; Custom uses explicit bounds.
    DomainSettings domain;
};

using MesherProgress = std::function<void(int percent, const char* stage)>;

struct MesherOutcome {
    MeshLoadResult result;
    std::string report;
    std::string repairSummary;
    MeshQualityReport quality;
// Output metadata. `mode` is Volume when a volume mesh was produced
    // (mesh3/patches/report describe it) and RemeshPreview for a surface
    // preview (mesh3 null, previewSurface set).
    meshgen::SurfaceMesh previewSurface;
    MesherMode requestedMode = MesherMode::RemeshPreview;
    MesherMode mode = MesherMode::RemeshPreview;
    // Resolved domain (FD-P0-1): echoed for the report/UI. When the request is
    // refused for an invalid domain, valid=false with the errors populated.
    DomainResolution domain;
};

std::pair<std::array<double, 3>, std::array<double, 3>> surfaceBounds(
    const meshgen::SurfaceMesh& s);

// Domain box padded from the surface bbox: upstream 3*D, downstream
// 6*D, sides 3*D, where D is the largest bbox extent and upstream is
// the inlet side for `flow`.
std::pair<std::array<double, 3>, std::array<double, 3>> autoDomain(
    const meshgen::SurfaceMesh& s, meshgen::FlowDir flow);

// Load an STL (via the core loader) and weld duplicate vertices by
// quantized position. On failure returns an empty mesh and sets error.
meshgen::SurfaceMesh surfaceFromStl(const std::string& path, std::string& error);

// Build a viewer-facing RenderMesh (vertices/indices/normals/bounds) from a
// remeshed surface. Quiet: does not log a parse/summary line.
std::shared_ptr<const RenderMesh> surfaceMeshToRenderMesh(const meshgen::SurfaceMesh& s);

// One-line cell count by element type ("tets=809,prisms=320"; zero counts are
// omitted, "none" for an empty mesh). Prisms are wedges, polyhedra anything
// that is not a tet/pyramid/wedge/hex.
std::string cellTypeSummary(const fvm::Mesh<3>& mesh);

MesherOutcome generateMeshFromStl(const MesherRequest& req,
                                  const MesherProgress& progress = MesherProgress{});

} // namespace cfd

