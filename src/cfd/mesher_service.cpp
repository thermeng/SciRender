#include "cfd/mesher_service.h"
#include "cfd/mesh_quality.h"

#include "io/mesh_loader.h"
#include "meshgen/classify3d.h"
#include "meshgen/size_field.h"
#include "meshgen/prism_volume.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_remesh_staged.h"
#include "meshgen/volume_mesh.h"
#include "meshgen/surface_repair.h"
#include "meshgen/solid_normalization.h"

#include <chrono>
#include <cmath>
#include <iomanip>
#include <iostream>
#include <limits>
#include <map>
#include <sstream>
#include <utility>

namespace cfd {

std::pair<std::array<double, 3>, std::array<double, 3>> surfaceBounds(
    const meshgen::SurfaceMesh& s) {
    std::array<double, 3> mn{std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity()};
    std::array<double, 3> mx{-std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity()};
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) {
            mn[d] = std::min(mn[d], v[d]);
            mx[d] = std::max(mx[d], v[d]);
        }
    if (s.verts.empty()) {
        mn = {0.0, 0.0, 0.0};
        mx = {0.0, 0.0, 0.0};
    }
    return {mn, mx};
}

std::pair<std::array<double, 3>, std::array<double, 3>> autoDomain(
    const meshgen::SurfaceMesh& s, meshgen::FlowDir flow) {
    const auto [mn, mx] = surfaceBounds(s);
    double extent = 0.0;
    for (int d = 0; d < 3; ++d) extent = std::max(extent, mx[d] - mn[d]);
    const double D = extent > 0.0 ? extent : 1.0;
    std::array<double, 3> domMn = mn, domMx = mx;
    for (int d = 0; d < 3; ++d) {
        domMn[d] -= 3.0 * D;
        domMx[d] += 3.0 * D;
    }
    const int fa = meshgen::detail::flowAxisOf(flow);
    const bool positive = meshgen::detail::flowPositive(flow);
    // Upstream extends 3*D beyond the inlet side; downstream 6*D.
    // Sides already padded 3*D above, so adjust the downstream end.
    if (positive) domMx[fa] += 3.0 * D;
    else domMn[fa] -= 3.0 * D;
    return {domMn, domMx};
}

meshgen::SurfaceMesh surfaceFromStl(const std::string& path, std::string& error) {
    meshgen::SurfaceMesh surf;
    RenderMesh rm;
    try {
        rm = loadMeshFile(path);
    } catch (const std::exception& ex) {
        error = std::string("Could not load STL: ") + ex.what();
        return surf;
    }
    if (rm.vertices.empty() || rm.indices.empty()) {
        error = "Could not load STL: no triangles found";
        return surf;
    }
    std::map<std::array<std::int64_t, 3>, std::uint32_t> weld;
    auto vertId = [&](std::size_t vi) {
        const double x = rm.vertices[vi * 3 + 0];
        const double y = rm.vertices[vi * 3 + 1];
        const double z = rm.vertices[vi * 3 + 2];
        const std::array<std::int64_t, 3> key{static_cast<std::int64_t>(std::llround(x * 1e9)),
                                              static_cast<std::int64_t>(std::llround(y * 1e9)),
                                              static_cast<std::int64_t>(std::llround(z * 1e9))};
        auto it = weld.find(key);
        if (it != weld.end()) return it->second;
        const auto id = static_cast<std::uint32_t>(surf.verts.size());
        weld[key] = id;
        surf.verts.push_back({x, y, z});
        return id;
    };
    for (std::size_t i = 0; i + 2 < rm.indices.size(); i += 3) {
        surf.tris.push_back({vertId(rm.indices[i]), vertId(rm.indices[i + 1]),
                             vertId(rm.indices[i + 2])});
    }
    if (surf.tris.empty()) {
        error = "Could not load STL: no triangles found";
        surf.verts.clear();
    }
    return surf;
}

namespace {

std::string gateError(const meshgen::WatertightReport& rep) {
    std::ostringstream ss;
    ss << "STL is not watertight: " << rep.openEdges << " open edges, "
       << rep.nonManifoldEdges << " non-manifold edges, " << rep.degenerate
       << " degenerate triangles";
    if (rep.nonManifoldVerts > 0)
        ss << ", " << rep.nonManifoldVerts << " non-manifold vertices";
    return ss.str();
}

meshgen::RemeshLimits remeshLimitsFrom(const RemeshSettings& s) {
    meshgen::RemeshLimits lim;
    lim.splitFactor = s.splitFactor;
    lim.collapseFactor = s.collapseFactor;
    // The size-field gradation and the post-size-field grading pass share one
    // effective limit; when both are enabled the stricter (smaller) wins.
    const double gr = (s.gradationRate > 1.0) ? s.gradationRate : 0.0;
    const double sr = (s.surfaceGrowthRate > 1.0) ? s.surfaceGrowthRate : 0.0;
    lim.surfaceGrowthRate = (gr > 0.0 && sr > 0.0) ? std::min(gr, sr) : std::max(gr, sr);
    lim.minFaceQuality = s.minFaceQuality;
    lim.strictMinFaceQuality = s.strictMinFaceQuality;
    lim.coarsenFactor = s.coarsenFactor;
    lim.useFixEdgeFolds = s.useFixEdgeFolds;
    lim.useThinSurface = s.useThinSurface;
    lim.useCurveRemesh = s.useCurveRemesh;
    lim.minAngleDeg = s.minAngleDeg;
    lim.minAngleFloorDeg = s.minAngleFloorDeg;
    lim.featureAngleDeg = s.featureAngleDeg;
    lim.iterations = s.iterations;
    lim.maxAreaDrift = s.maxAreaDrift;
    return lim;
}

// Applies the exposed SizeField knobs to a remesh size field. `defaultLfs` is
// the path default when the user did not enable a custom thin-feature scale
// (0 for preview, 1 for body-fit/core). The volume fill intentionally keeps
// its own sizing policy; these knobs control the surface-remesh step.
void applyRemeshSizeField(const RemeshSettings& s, meshgen::SizeFieldLimits& slim,
                          double defaultLfs, double baseSize) {
    slim.volumeGrowthRate = s.volumeGrowthRate;
    slim.hMax = s.maxSizePct > 0.0 ? baseSize * s.maxSizePct / 100.0 : 0.0;
    slim.lfsScale = s.lfsScale.value_or(defaultLfs);
    slim.curvatureAngleDeg = s.curvatureAngleDeg;
    slim.curvaturePtsPerCircle = s.curvaturePtsPerCircle;
    slim.maxCurvaturePtsPerCircle = s.maxCurvaturePtsPerCircle;
    slim.proximityRefinement = s.proximityRefinement;
    slim.proximityPointsInGap = s.proximityPointsInGap;
    slim.proximitySearchFloor =
        s.proximitySearchFloorPct > 0.0 ? baseSize * s.proximitySearchFloorPct / 100.0 : 0.0;
    slim.proximitySearchCeiling =
        s.proximitySearchCeilingPct > 0.0 ? baseSize * s.proximitySearchCeilingPct / 100.0 : 0.0;
    slim.proximitySearchDirection = s.proximitySearchDirection;
    slim.maxChordalError = s.maxChordalError;
    slim.gradationRate = [&] {
        const double gr = (s.gradationRate > 1.0) ? s.gradationRate : 0.0;
        const double sr = (s.surfaceGrowthRate > 1.0) ? s.surfaceGrowthRate : 0.0;
        // Stricter (smaller) limit wins when both are enabled: the size-field
        // gradation pass and the post-size-field grading pass share the tighter
        // ratio. One enabled source passes through; both off means 0 (off).
        return (gr > 0.0 && sr > 0.0) ? std::min(gr, sr) : std::max(gr, sr);
    }();
    const double target = slim.hMin > 0.0 ? slim.hMin : 0.05;
    const double frac = (s.minSurfaceSizeFraction > 0.0 && s.minSurfaceSizeFraction < 100.0)
                            ? s.minSurfaceSizeFraction
                            : 100.0;
    slim.hFloor = frac >= 100.0 ? 0.0 : std::min(target, baseSize * frac / 100.0);
}

std::string validateRemeshSettings(const RemeshSettings& s) {
    if (!std::isfinite(s.splitFactor) || s.splitFactor <= 0.0)
        return "splitFactor must be finite and > 0";
    if (!std::isfinite(s.collapseFactor) || s.collapseFactor <= 0.0)
        return "collapseFactor must be finite and > 0";
    if (s.collapseFactor >= s.splitFactor)
        return "collapseFactor must be < splitFactor";
    if (!std::isfinite(s.minAngleDeg) || s.minAngleDeg <= 0.0 || s.minAngleDeg >= 180.0)
        return "minAngleDeg must be in (0, 180)";
    if (!std::isfinite(s.minAngleFloorDeg) || s.minAngleFloorDeg < 0.0 ||
        s.minAngleFloorDeg > s.minAngleDeg)
        return "minAngleFloorDeg must be in [0, minAngleDeg]";
    if (!std::isfinite(s.featureAngleDeg) || s.featureAngleDeg <= 0.0 ||
        s.featureAngleDeg >= 180.0)
        return "featureAngleDeg must be in (0, 180)";
    if (!std::isfinite(s.maxAreaDrift) || s.maxAreaDrift < 0.0 || s.maxAreaDrift > 1.0)
        return "maxAreaDrift must be in [0, 1]";
    if (s.iterations < 1 || s.iterations > 200)
        return "iterations must be in [1, 200]";
    if (!std::isfinite(s.volumeGrowthRate) || s.volumeGrowthRate < 1.0 ||
        s.volumeGrowthRate > 2.0)
        return "volumeGrowthRate must be in [1.0, 2.0]";
    if (!std::isfinite(s.targetSurfaceSizePct) || s.targetSurfaceSizePct <= 0.0 ||
        s.targetSurfaceSizePct > 1000.0)
        return "targetSurfaceSizePct must be in (0, 1000]";
    if (!std::isfinite(s.maxSizePct) || s.maxSizePct < 100.0 ||
        s.maxSizePct > 1000000.0)
        return "maxSizePct must be in [100, 1000000]";
    if (s.lfsScale && (!std::isfinite(*s.lfsScale) || *s.lfsScale < 0.0))
        return "lfsScale must be finite and >= 0 when set";
    if (!std::isfinite(s.curvatureAngleDeg) || s.curvatureAngleDeg < 0.0)
        return "curvatureAngleDeg must be finite and >= 0";
    if (!std::isfinite(s.maxChordalError) || s.maxChordalError < 0.0)
        return "maxChordalError must be finite and >= 0";
    if (!std::isfinite(s.gradationRate) || s.gradationRate < 0.0)
        return "gradationRate must be finite and >= 0";
    if (s.prismLayers && (s.prismLayerCount < 1 || s.prismLayerCount > 255))
        return "prismLayerCount must be in [1, 255]";
    if (!std::isfinite(s.prismExpansion) || s.prismExpansion < 1.0 || s.prismExpansion > 2.0)
        return "prismExpansion must be in [1, 2]";
    if (!std::isfinite(s.prismThicknessPct) || s.prismThicknessPct <= 0.0 ||
        s.prismThicknessPct > 1000.0)
        return "prismThicknessPct must be in (0, 1000]";
    if (!std::isfinite(s.prismMinThicknessPct) || s.prismMinThicknessPct < 0.0 ||
        s.prismMinThicknessPct > 100.0)
        return "prismMinThicknessPct must be in [0, 100]";
    if (!std::isfinite(s.prismGapFillPct) || s.prismGapFillPct <= 0.0 ||
        s.prismGapFillPct > 100.0)
        return "prismGapFillPct must be in (0, 100]";
    if (!std::isfinite(s.prismMaxLayerEdge) || s.prismMaxLayerEdge < 0.0)
        return "prismMaxLayerEdge must be finite and >= 0 (0 = no cap)";
    if (!std::isfinite(s.surfaceGrowthRate) || s.surfaceGrowthRate < 1.0 ||
        s.surfaceGrowthRate > 2.0)
        return "surfaceGrowthRate must be in [1.0, 2.0] (1.0 = off)";
    if (!std::isfinite(s.minFaceQuality) || s.minFaceQuality < 0.0 || s.minFaceQuality > 0.5)
        return "minFaceQuality must be in [0, 0.5] (0 = off)";
    if (!std::isfinite(s.coarsenFactor) || s.coarsenFactor <= 1.0)
        return "coarsenFactor must be finite and > 1";
    if (s.gradingPasses < 1 || s.gradingPasses > 200)
        return "gradingPasses must be in [1, 200]";
    if (s.cleanupPasses < 1 || s.cleanupPasses > 200)
        return "cleanupPasses must be in [1, 200]";
    if (!std::isfinite(s.minSurfaceSizeFraction) || s.minSurfaceSizeFraction < 0.0 ||
        s.minSurfaceSizeFraction > 100.0)
        return "minSurfaceSizeFraction must be in [0, 100]";
    return {};
}

std::string remeshSettingsSummary(const RemeshSettings& s) {
    std::ostringstream ss;
    ss << "remeshSettings: iters=" << s.iterations
       << " split=" << s.splitFactor
       << " collapse=" << s.collapseFactor
       << " minA=" << s.minAngleDeg
       << " floor=" << s.minAngleFloorDeg
       << " feat=" << s.featureAngleDeg
       << " drift=" << s.maxAreaDrift
       << " volGrowth=" << s.volumeGrowthRate
       << " targetPct=" << s.targetSurfaceSizePct
       << " maxSizePct=" << s.maxSizePct
       << " lfs=" << (s.lfsScale ? std::to_string(*s.lfsScale) : std::string("auto"))
       << " curv=" << s.curvatureAngleDeg
       << " chord=" << s.maxChordalError
       << " grad=" << s.gradationRate
       << " sGrow=" << s.surfaceGrowthRate
       << " minQ=" << s.minFaceQuality
       << " strict=" << (s.strictMinFaceQuality ? 1 : 0)
       << " coarsen=" << s.coarsenFactor
       << " useGrad=" << (s.useGrading ? 1 : 0)
       << " useClean=" << (s.useQualityCleanup ? 1 : 0)
<< " gpPasses=" << s.gradingPasses
        << " cPasses=" << s.cleanupPasses
        << " minSizeFrac=" << s.minSurfaceSizeFraction
        << " prisms=" << (s.prismLayers ? 1 : 0)
        << " pLayers=" << s.prismLayerCount
        << " pExp=" << s.prismExpansion
        << " pThick=" << s.prismThicknessPct
        << " pMin=" << s.prismMinThicknessPct
        << " pGap=" << s.prismGapFillPct
        << " pMaxEdge=" << s.prismMaxLayerEdge
        << ";";
    return ss.str();
}

const char* qualityLevelName(QualityLevel level) {
    switch (level) {
    case QualityLevel::Fail: return "FAIL";
    case QualityLevel::Warn: return "WARN";
    case QualityLevel::Pass: break;
    }
    return "PASS";
}

} // namespace

const char* mesherModeName(MesherMode m) {
    switch (m) {
    case MesherMode::RemeshPreview: return "remesh-preview";
    case MesherMode::Volume: return "volume-mesh";
    case MesherMode::Refused: return "refused";
    }
    return "unknown";
}

std::string cellTypeSummary(const fvm::Mesh<3>& mesh) {
    std::size_t tets = 0, pyramids = 0, prisms = 0, hexes = 0, polyhedra = 0;
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        const std::size_t nv = mesh.cellVertices(c).size();
        const std::size_t nf = mesh.cellFaces(c).size();
        if (nv == 4 && nf == 4) ++tets;
        else if (nv == 5 && nf == 5) ++pyramids;
        else if (nv == 6 && nf == 5) ++prisms;
        else if (nv == 8 && nf == 6) ++hexes;
        else ++polyhedra;
    }
    std::ostringstream ss;
    bool first = true;
    auto add = [&](const char* name, std::size_t n) {
        if (n == 0) return;
        if (!first) ss << ',';
        first = false;
        ss << name << '=' << n;
    };
    add("tets", tets);
    add("pyramids", pyramids);
    add("prisms", prisms);
    add("hexes", hexes);
    add("polyhedra", polyhedra);
    return first ? "none" : ss.str();
}

// Compact fixed-width number for the human-readable remesh log: four
// significant digits are enough to compare runs and short enough to scan.
static std::string brief(double v) {
    std::ostringstream ss;
    ss << std::setprecision(4) << v;
    return ss.str();
}
static void logRemeshSummary(const char* stage, const meshgen::RemeshReport& rem,
                             std::size_t trisBefore, std::size_t trisAfter,
                             std::size_t verts, double hmin, bool watertight) {
    std::cout << "[Remesh] " << std::left << std::setw(9) << stage << std::right
              << ' ' << trisBefore << " -> " << trisAfter << " tris (" << verts << " verts)"
              << " | splits " << rem.splits << " collapses " << rem.collapses
              << " flips " << rem.flips
              << " | worstQ " << brief(rem.worstFaceQuality)
              << " | area " << brief(rem.areaBefore) << " -> " << brief(rem.areaAfter)
              << " | minAngle " << brief(rem.minAngleBeforeDeg) << " -> "
              << brief(rem.minAngleAfterDeg) << " deg"
              << " | sub5 " << rem.subFloorTriangles << " sub10 " << rem.sub10Triangles
              << " | dev " << brief(rem.maxDeviation) << " | h " << brief(hmin)
              << " | watertight " << (watertight ? "yes" : "no");
    if (!rem.ok) std::cout << " | FAILED: " << rem.error;
    std::cout << std::endl;
}
// Run the selected remesh path (staged driver or the single-call legacy
// path) and normalize the result for logging/reporting.
struct RemeshRun {
    meshgen::SurfaceMesh mesh;
    meshgen::RemeshReport report;
    meshgen::RemeshStagedReport staged; // always staged
};

static RemeshRun runRemesh(const meshgen::SurfaceMesh& input, const meshgen::SizeField& sizes,
                          const meshgen::RemeshLimits& lim, const RemeshSettings& s) {
    RemeshRun out;
    out.mesh = input;
    meshgen::RemeshStageOptions opts;
    opts.useGrading = s.useGrading;
    opts.useQualityCleanup = s.useQualityCleanup;
    opts.gradingPasses = s.gradingPasses;
    opts.cleanupPasses = s.cleanupPasses;
    opts.useFixEdgeFolds = s.useFixEdgeFolds;
    opts.useThinSurface = s.useThinSurface;
    opts.useCurveRemesh = s.useCurveRemesh;
    meshgen::SurfaceMesh work = input;
    out.staged = meshgen::remeshSurfaceStaged(work, sizes, lim, opts);
    out.mesh = std::move(work);
    out.report = out.staged.final;
    return out;
}

static const char* kQualityBinLabels[13] = {"<0.001", "<0.01",  "<0.05", "<0.1",
                                           "<0.2",  "<0.3",  "<0.4",  "<0.5",
                                           "<0.6",  "<0.7",  "<0.8",  "<0.9",
                                           "<1.0"};

static void logStagedStages(const char* stage, const meshgen::RemeshStagedReport& staged) {
    if (staged.stages.empty()) return;
    std::cout << "[Remesh] " << stage << ": kept '" << staged.stages[staged.keptStage].name
              << "'" << (staged.keptFromInput ? " (input)" : "") << " - " << staged.keepReason
              << std::endl;
    for (const auto& st : staged.stages) {
        const double drift = st.areaBefore > 0.0
                                 ? std::fabs(st.areaAfter - st.areaBefore) / st.areaBefore
                                 : 0.0;
        std::cout << "[Remesh]   " << std::left << std::setw(15) << st.name << std::right
                  << st.facesBefore << " -> " << st.facesAfter << " faces"
                  << " | worstQ " << brief(st.worstFaceQuality)
                  << " subQ " << st.subQualityTriangles
                  << " | split " << st.splits << " collapse " << st.collapses
                  << " flip " << st.flips;
        if (st.gradingSplits) std::cout << " grade " << st.gradingSplits;
        if (st.sizeViolations)
            std::cout << " | sizeViol " << st.sizeViolations << " (max "
                      << brief(st.maxSizeRatio) << ")";
        std::cout << " | drift " << brief(drift);
        if (!st.stoppedReason.empty())
            std::cout << " | iters " << st.iterationsUsed << " (best " << st.bestIteration
                      << ", " << st.stoppedReason << ")";
        std::cout << " | watertight " << (st.watertight ? "yes" : "no") << " | "
                  << (st.ok ? std::string("ok") : ("FAILED: " + st.error)) << std::endl;
    }
    const auto& h = staged.stages[staged.keptStage].qualityHistogram;
    std::cout << "[Remesh]   quality" << std::setprecision(4);
    for (int i = 0; i < meshgen::QualityHistogram::kBins; ++i)
        std::cout << ' ' << kQualityBinLabels[i] << '=' << h.counts[static_cast<std::size_t>(i)];
    std::cout << " total=" << h.total << std::endl;
}

static std::string leavesByLevelText(const meshgen::VolumeMeshReport& r) {
    std::ostringstream ss;
    bool first = true;
    for (int level = 0; level < static_cast<int>(r.leavesByLevel.size()); ++level) {
        const auto n = r.leavesByLevel[static_cast<std::size_t>(level)];
        if (n == 0) continue;
        if (!first) ss << ' ';
        first = false;
        ss << level << ':' << n;
    }
    return first ? std::string("0") : ss.str();
}

static std::string patchesText(
    const std::vector<std::pair<std::string, std::size_t>>& patches) {
    if (patches.empty()) return "none";
    std::ostringstream ss;
    for (std::size_t i = 0; i < patches.size(); ++i) {
        if (i) ss << ',';
        ss << patches[i].first << '=' << patches[i].second;
    }
    return ss.str();
}

static void logVolumePrism(const meshgen::PrismVolumeSettings& ps,
                          const meshgen::PrismVolumeReport& r,
                          const fvm::Mesh<3>& mesh, const cfd::MeshQualityReport& q,
                          const std::string& cellTypes) {
    std::cout << "[Volume] prism-first\n";
    std::cout << "[Volume] " << std::left << std::setw(10) << "sizing" << std::right
              << " : hMax=" << brief(ps.hMax)
              << " expansion=" << brief(ps.layers.expansionRatio) << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "layers" << std::right
              << " : req=" << r.layersRequested
              << " sched=" << r.layersScheduled
              << " built=" << r.layers
              << " min=" << r.minLayers
              << " first=" << brief(r.firstLayer)
              << " minFirst=" << brief(r.minFirstLayer)
              << " total=" << brief(r.achievedTotalThickness)
              << " totalReq=" << brief(r.requestedTotalThickness) << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "guards" << std::right
              << " : collapsed=" << r.collapsedLayers
              << " zeroVerts=" << r.zeroLayerVertices
              << " zeroArea=" << brief(r.zeroLayerAreaFraction)
              << " minSupported=" << brief(r.minSupportedThickness)
              << (r.prismsSkipped ? " prismsSkipped=1" : "") << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "prisms" << std::right
              << " : true=" << r.truePrismCells
              << " mixed=" << r.mixedPrismCells
              << " front=" << r.frontTriangles << " tris"
              << " fillPoints=" << r.points
              << " tets=" << r.tetCells << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "front" << std::right
              << " : recovered=" << r.frontRecovered << "/" << r.frontTriangles
              << (r.warning.empty() ? "" : " warning=" + r.warning) << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "cells" << std::right
              << " : " << cellTypes
              << " total=" << mesh.nCells()
              << " faces=" << r.faces
              << " verts=" << r.vertices
              << " nonManifold=" << r.nonManifoldFaces << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "volumes" << std::right
              << " : fluid=" << brief(r.fluidVolume)
              << " prism=" << brief(r.prismVolume)
              << " conservation=" << (r.error.empty() ? "ok" : "failed") << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "quality" << std::right
              << " : minVol=" << brief(q.minVolume)
              << " maxAspect=" << brief(q.maxAspectRatio)
              << " maxNonOrtho=" << brief(q.maxNonOrthogonality)
              << " maxSkewness=" << brief(q.maxSkewness) << '\n';
    if (!r.patches.empty())
        std::cout << "[Volume] " << std::left << std::setw(10) << "patches" << std::right
                  << " : " << patchesText(r.patches) << '\n';
}

static void logVolumeOctree(const meshgen::VolumeMeshSettings& s,
                           const meshgen::VolumeMeshReport& r,
                           const fvm::Mesh<3>& mesh, const cfd::MeshQualityReport& q,
                           const std::string& cellTypes) {
    std::cout << "[Volume] octree\n";
    std::cout << "[Volume] " << std::left << std::setw(10) << "sizing" << std::right
              << " : hMin=" << brief(s.hMin)
              << " hMax=" << (s.hMax > 0.0 ? brief(s.hMax) : std::string("auto"))
              << " surfaceBand="
              << (s.levelSurfaceMin < 0 ? std::string("auto")
                                       : std::to_string(s.levelSurfaceMin))
              << "/" << (s.levelSurfaceMax < 0 ? std::string("auto")
                                               : std::to_string(s.levelSurfaceMax))
              << " feature=" << brief(s.featureAngleDeg)
              << " distBand=" << brief(s.distanceBand)
              << " layers=" << s.layerCount
              << " regions=" << s.regions.size()
              << " transition=" << s.transitionCells << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "octree" << std::right
              << " : leaves=" << (r.fluidLeaves + r.solidLeaves + r.cutLeaves)
              << " byLevel=" << leavesByLevelText(r) << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "classify" << std::right
              << " : fluid=" << r.fluidLeaves
              << " solid=" << r.solidLeaves
              << " cut=" << r.cutLeaves << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "cut cells" << std::right
              << " : clipped=" << r.cutCellsClipped
              << " approximated=" << r.cutCellsApproximated
              << " dropped=" << r.cutCellsDropped << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "cells" << std::right
              << " : " << cellTypes
              << " total=" << mesh.nCells()
              << " faces=" << r.faces
              << " verts=" << r.vertices
              << " nonManifold=" << r.nonManifoldFaces << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "volumes" << std::right
              << " : fluid=" << brief(r.fluidVolume)
              << " conservation=" << (r.error.empty() ? "ok" : "failed") << '\n';
    std::cout << "[Volume] " << std::left << std::setw(10) << "quality" << std::right
              << " : minVol=" << brief(q.minVolume)
              << " maxAspect=" << brief(q.maxAspectRatio)
              << " maxNonOrtho=" << brief(q.maxNonOrthogonality)
              << " maxSkewness=" << brief(q.maxSkewness) << '\n';
    if (!r.patches.empty())
        std::cout << "[Volume] " << std::left << std::setw(10) << "patches" << std::right
                  << " : " << patchesText(r.patches) << '\n';
}

static void logVolumeFailure(const char* mode, const std::string& error) {
    std::cout << "[Volume] " << mode << " failed: "
              << (error.empty() ? "no cells" : error) << '\n';
}

std::shared_ptr<const RenderMesh> surfaceMeshToRenderMesh(const meshgen::SurfaceMesh& s) {
    auto rm = std::make_shared<RenderMesh>();
    rm->vertices.reserve(s.verts.size() * 3);
    for (const auto& v : s.verts) {
        rm->vertices.push_back(static_cast<float>(v[0]));
        rm->vertices.push_back(static_cast<float>(v[1]));
        rm->vertices.push_back(static_cast<float>(v[2]));
    }
    rm->indices.reserve(s.tris.size() * 3);
    for (const auto& t : s.tris) {
        rm->indices.push_back(t[0]);
        rm->indices.push_back(t[1]);
        rm->indices.push_back(t[2]);
    }
    mesh_utils::finalizeSurfaceMesh(*rm, "MESHER", "MESHER", "", false);
    return rm;
}

MesherOutcome generateMeshFromStl(const MesherRequest& req, const MesherProgress& progress) {
    MesherOutcome out;
    auto stage = [&](int pct, const char* name) {
        if (progress) progress(pct, name);
    };

    // The surface remesher feeds both the preview and the prism/octree volume paths.
    const MesherMode requestedMode =
        req.volumeMesh ? MesherMode::Volume : MesherMode::RemeshPreview;
    out.requestedMode = requestedMode;

    auto earlyFail = [&](const std::string& msg) {
        out.mode = MesherMode::Refused;
        out.result.error = msg;
        std::ostringstream ss;
        ss << "requested=" << mesherModeName(requestedMode)
           << "; mode=refused; fallback=0; reason=" << msg;
        out.report = ss.str();
        stage(100, "refused");
        return out;
    };

    // Parameter validation first: UI-reachable extremes must fail with
    // a clear error, never an unbounded allocation.
    if (!std::isfinite(req.hMin) || req.hMin < 0.0) {
        return earlyFail("Base size must be zero (auto) or a positive finite number.");
    }

    if (const std::string err = validateRemeshSettings(req.remesh); !err.empty())
        return earlyFail("remesh settings: " + err);

    std::string error;
    auto surf = req.preloadedSurface ? *req.preloadedSurface
                                     : surfaceFromStl(req.stlPath, error);
    if (!error.empty() || surf.tris.empty()) {
        return earlyFail(error.empty() ? "Could not load STL" : error);
    }

    // Repair the soup before judging it: a weldable/closed-up surface should
    // mesh, and only a surface that stays broken is refused.
    const auto repair = meshgen::repairSurface(surf);
    out.repairSummary = repair.summary;
    if (repair.selfIntersectingPairs > 0) {
        return earlyFail("STL self-intersects: " + std::to_string(repair.selfIntersectingPairs)
                       + " triangle pairs");
    }

    const auto rep = meshgen::watertightReport(surf);
    if (!rep.watertight) {
        return earlyFail(gateError(rep));
    }
    stage(10, "watertight gate");

    // Normalize shell roles/winding before any fill/remesh: local flips,
    // containment tree (solid/cavity/nested solid), per-shell orientation,
    // and touching/overlap refusal. Open/non-manifold input refuses.
    meshgen::NormalizationReport norm;
    if (!meshgen::normalizeShells(surf, meshgen::RepairLimits{}, norm)) {
        return earlyFail("solid normalization: " + norm.error);
    }
    out.repairSummary += "; normalized shells=" + std::to_string(norm.shells) +
                         " localFlipped=" + std::to_string(norm.localFlipped) +
                         " componentsFlipped=" + std::to_string(norm.componentsFlipped) +
                         " cavities=" + std::to_string(norm.cavities) +
                         " nestedSolids=" + std::to_string(norm.nestedSolids) +
                         " materialVolume=" + std::to_string(norm.materialVolume);
    stage(12, "solid normalization");

    // Domain for the size field: padded automatically from the surface bounds
    // (the volume mesher and its manual domain controls are gone).
    const auto [surfMn, surfMx] = surfaceBounds(surf);
    const auto dom = autoDomain(surf, meshgen::FlowDir::PosX);
    const std::array<double, 3> domMn = dom.first;
    const std::array<double, 3> domMx = dom.second;
    const double surfaceDiag = std::sqrt(
        (surfMx[0] - surfMn[0]) * (surfMx[0] - surfMn[0]) +
        (surfMx[1] - surfMn[1]) * (surfMx[1] - surfMn[1]) +
        (surfMx[2] - surfMn[2]) * (surfMx[2] - surfMn[2]));
    // Base Size is the model's characteristic dimension (inlet diameter,
    // fluid-volume length, or any convenient scaling reference). All
    // absolute sizes derive from it via the percentage controls
    // (Target Surface Size %, Minimum Surface Size %, Maximum Tet Size %).
    // 0 = auto: about 100 cells across the model diagonal
    // (surfaceDiag/100).
    const double autoBase = surfaceDiag / 100.0;
    const double baseSize = req.hMin > 0.0 ? req.hMin : autoBase;

    // Remesh preview: remesh the surface at body-fit resolution and
    // return it for display only (no volume mesh, no session).
    // The volume pipeline tolerates a little area drift from the remesh
        // (remeshSurface defaults to the stricter 1% standalone gate);
        // refuse gross drift only.
        const meshgen::RemeshLimits remLim = remeshLimitsFrom(req.remesh);
        if (req.remeshPreview || req.volumeMesh) {
        const double effHMinP = baseSize * req.remesh.targetSurfaceSizePct / 100.0;
        auto work = surf;
        meshgen::SizeFieldLimits slimP;
        slimP.hMin = effHMinP;
        applyRemeshSizeField(req.remesh, slimP, 0.0, baseSize); // preview default LFS = 0
        const meshgen::SizeField sizesP(work, domMn, domMx, slimP);
        stage(80, "surface remesh");
        const std::size_t trisBefore = work.tris.size();
        const RemeshRun run = runRemesh(work, sizesP, remLim, req.remesh);
        work = std::move(run.mesh);
        const auto& rem = run.report;
        if (work.tris.empty()) {
            return earlyFail("Remesh produced an empty surface");
        }
        logRemeshSummary("preview", rem, trisBefore, work.tris.size(), work.verts.size(), effHMinP,
                         meshgen::watertightReport(work).watertight);
        logStagedStages("preview", run.staged);
        if (req.volumeMesh) {
            // Volume mesh of the fluid domain from the remeshed surface. The
            // finest cells match the surface target; the coarsest follow the
            // Max Tet Size setting. The seed sits in a box corner, always
            // outside the surface for the auto domain.
            meshgen::VolumeMeshSettings vs;
            const double D = std::max({domMx[0] - domMn[0], domMx[1] - domMn[1],
                                       domMx[2] - domMn[2]});
            // One sizing for both stages: the volume mesh samples the same
            // SizeField as the surface remesh, so Base Size, curvature,
            // proximity, floor and growth drive both.
            vs.sizeField = &sizesP;
            vs.hMin = effHMinP; // fallback only; the field is authoritative
            // Max Size % caps both stages: the surface remesh gets it through
            // the SizeField, the fill through hMax (the same number).
            vs.hMax = req.remesh.maxSizePct > 0.0 ? baseSize * req.remesh.maxSizePct / 100.0
                                                 : 0.25 * D;
            // Boundary layers at the wall: the exposed prism settings (count,
            // expansion, total thickness % of Base Size), or none when the
            // Prisms switch is off (then the wall itself is the constrained
            // surface).
            vs.layerCount = req.remesh.prismLayers ? req.remesh.prismLayerCount : 0;
            vs.layerExpansion = req.remesh.prismExpansion;
            vs.layerTotalThickness = req.remesh.prismThicknessPct / 100.0 * baseSize;
            vs.seed = std::array<double, 3>{domMn[0] + 1e-3 * D, domMn[1] + 1e-3 * D,
                                           domMn[2] + 1e-3 * D};
            vs.useOctreeBackground = (req.volumeMesher == VolumeMesher::Octree);
            fvm::Mesh<3> vmesh;
            std::string vError;
            std::vector<std::pair<std::string, std::size_t>> vPatches;
            std::size_t vCells = 0, vFaces = 0, vVerts = 0, vNonManifold = 0;
            double vFluidVolume = 0.0;
            std::string volumeExtra;
            meshgen::PrismVolumeSettings ps;
            meshgen::PrismVolumeReport prep;
            meshgen::VolumeMeshReport vrep;
            if (!vs.useOctreeBackground) {
                ps.layers.nLayers = vs.layerCount;
                ps.layers.expansionRatio = vs.layerExpansion;
                ps.layers.totalThickness = vs.layerTotalThickness;
                ps.layers.minThicknessPct = req.remesh.prismMinThicknessPct;
                ps.layers.gapFillPct = req.remesh.prismGapFillPct;
                ps.layers.maxFaceThicknessRatio = req.remesh.prismMaxLayerEdge;
                ps.layers.extrudeInward = false; // into the fluid
                ps.sizeField = vs.sizeField;
                ps.hMax = vs.hMax;
                ps.seed = vs.seed;
                stage(85, "creating prisms");
                vmesh = meshgen::generatePrismVolumeMesh(work, domMn, domMx, ps, prep);
                vError = prep.error;
                vPatches = prep.patches;
                vCells = prep.prismCells + prep.tetCells;
                vFaces = prep.faces;
                vVerts = prep.vertices;
                vNonManifold = prep.nonManifoldFaces;
                vFluidVolume = prep.fluidVolume;
                {
                    std::ostringstream es;
                    es << "; prismCells=" << prep.prismCells << "; tetCells=" << prep.tetCells
                       << "; layers=" << prep.layers << "/" << prep.layersRequested
                       << "; scheduled=" << prep.layersScheduled
                       << "; minLayers=" << prep.minLayers
                       << "; firstLayer=" << prep.firstLayer
                       << "; minFirstLayer=" << prep.minFirstLayer
                       << "; firstLayerRequested=" << prep.firstLayerRequested
                       << "; truePrisms=" << prep.truePrismCells
                       << "/mixedPrisms=" << prep.mixedPrismCells
                       << "; zeroLayerVertices=" << prep.zeroLayerVertices
                       << "/zeroAreaFrac=" << prep.zeroLayerAreaFraction
                       << "; requestedTotal=" << prep.requestedTotalThickness
                       << "; achievedTotal=" << prep.achievedTotalThickness
                       << (prep.prismsSkipped ? "; prismsSkipped=1" : "")
                       << "; frontRecovered=" << prep.frontRecovered << "/" << prep.frontTriangles
                       << "; fillPoints=" << prep.points;
                    if (!prep.warning.empty()) es << "; warning=" << prep.warning;
                    volumeExtra = es.str();
                }
            } else {
                stage(85, "filling volume");
                vmesh = meshgen::generateVolumeMesh(work, domMn, domMx, vs, vrep);
                vError = vrep.error;
                vPatches = vrep.patches;
                vCells = vrep.cells;
                vFaces = vrep.faces;
                vVerts = vrep.vertices;
                vNonManifold = vrep.nonManifoldFaces;
                vFluidVolume = vrep.fluidVolume;
                {
                    std::ostringstream es;
                    es << "; cutCells=" << vrep.cutLeaves << " (clipped " << vrep.cutCellsClipped
                       << ", whole " << vrep.cutCellsApproximated << ", dropped "
                       << vrep.cutCellsDropped << ")";
                    volumeExtra = es.str();
                }
            }
            if (vmesh.nCells() == 0) {
                logVolumeFailure(vs.useOctreeBackground ? "octree"
                                 : (vs.layerCount > 0 && !prep.prismsSkipped
                                        ? "prism-first"
                                        : "volume fill (no prisms)"),
                                 vError.empty() ? std::string("no cells") : vError);
                return earlyFail("volume mesh: " +
                                 (vError.empty() ? std::string("no cells") : vError));
            }
            const std::string cellTypes = cellTypeSummary(vmesh);
            auto shared = std::make_shared<const fvm::Mesh<3>>(std::move(vmesh));
            out.result = adoptMesh(shared);
            if (!out.result.error.empty()) return earlyFail(out.result.error);
            out.previewSurface = work; // remeshed surface used for the volume
            out.mode = MesherMode::Volume;
            stage(95, "finalizing volume");
            const auto quality = analyzeMesh(*shared);
            if (vs.useOctreeBackground)
                logVolumeOctree(vs, vrep, *shared, quality, cellTypes);
            else
                logVolumePrism(ps, prep, *shared, quality, cellTypes);
            // Same report the CFD page's "Report Mesh Quality" action prints.
            std::cout << quality.format() << std::endl;
            std::ostringstream vss;
            vss << std::setprecision(6);
            vss << "requested=volume-mesh; mode=volume-mesh; cells=" << vCells
               << "; cellTypes=" << cellTypes
               << "; faces=" << vFaces << "; verts=" << vVerts
               << "; fluidVolume=" << vFluidVolume << volumeExtra
               << "; nonManifoldFaces=" << vNonManifold
               << "; maxNonOrtho=" << quality.maxNonOrthogonality
               << "; maxSkewness=" << quality.maxSkewness
               << "; minVolume=" << quality.minVolume
               << "; maxAspectRatio=" << quality.maxAspectRatio
               << "; hMin=" << vs.hMin << "; hMax=" << vs.hMax;
            for (const auto& [name, n] : vPatches) vss << "; patch " << name << '=' << n;
            out.report = vss.str();
            stage(100, "done");
            return out;
        }
        stage(90, "finalizing surface");
        auto rm = std::make_shared<RenderMesh>();
        rm->vertices.reserve(work.verts.size() * 3);
        for (const auto& pv : work.verts) {
            rm->vertices.push_back(static_cast<float>(pv[0]));
            rm->vertices.push_back(static_cast<float>(pv[1]));
            rm->vertices.push_back(static_cast<float>(pv[2]));
        }
        rm->indices.reserve(work.tris.size() * 3);
        for (const auto& t : work.tris) {
            rm->indices.push_back(t[0]);
            rm->indices.push_back(t[1]);
            rm->indices.push_back(t[2]);
        }
        {
            std::vector<std::array<double, 3>> nrm(work.verts.size(), {0.0, 0.0, 0.0});
            for (const auto& t : work.tris) {
                const auto& A = work.verts[t[0]];
                const auto& B = work.verts[t[1]];
                const auto& C = work.verts[t[2]];
                const double ux = B[0] - A[0], uy = B[1] - A[1], uz = B[2] - A[2];
                const double vx = C[0] - A[0], vy = C[1] - A[1], vz = C[2] - A[2];
                const double fn[3] = {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
                for (const auto w : t)
                    for (int k = 0; k < 3; ++k) nrm[w][static_cast<std::size_t>(k)] += fn[k];
            }
            rm->normals.reserve(work.verts.size() * 3);
            for (const auto& nv : nrm) {
                const double l = std::sqrt(nv[0] * nv[0] + nv[1] * nv[1] + nv[2] * nv[2]);
                if (l > 0.0) {
                    rm->normals.push_back(static_cast<float>(nv[0] / l));
                    rm->normals.push_back(static_cast<float>(nv[1] / l));
                    rm->normals.push_back(static_cast<float>(nv[2] / l));
                } else {
                    rm->normals.push_back(0.0f);
                    rm->normals.push_back(0.0f);
                    rm->normals.push_back(1.0f);
                }
            }
        }
        rm->patchNames = {"wall"};
        rm->scalars.assign(work.verts.size(), 0.0f);
        rm->scalarName = "Patch";
        rm->availableScalarNames = {"Patch"};
        // Finalize the preview mesh before publishing it: the viewer and the
        // camera fit read bounds, and a zero-bounds mesh frames the origin at
        // distance 1 (Reset shows only part of the surface).
        mesh_utils::finalizeSurfaceMesh(*rm, "MESHER", "MESHER", "Remesh preview: ");
        out.result.dim = 3;
        out.result.renderMesh = rm;
        out.result.patches = {{"wall", work.tris.size()}};
        out.previewSurface = work;
        out.mode = MesherMode::RemeshPreview;
        std::ostringstream ss;
        ss << std::setprecision(6);
        ss << "requested=" << mesherModeName(requestedMode)
           << "; mode=remesh-preview; tris=" << trisBefore << " -> " << work.tris.size()
           << "; verts=" << work.verts.size()
           << "; hmin=" << effHMinP;
        if (req.remesh.targetSurfaceSizePct != 100.0)
            ss << " (target surface size " << req.remesh.targetSurfaceSizePct << "% of base)";
        else if (req.hMin <= 0.0) ss << " (auto from model diagonal)";
        const double floorP = baseSize * req.remesh.minSurfaceSizeFraction / 100.0;
        ss << "; minSizeFloor="
           << ((req.remesh.minSurfaceSizeFraction > 0.0 &&
                req.remesh.minSurfaceSizeFraction < 100.0)
                   ? floorP
                   : 0.0);
        ss << "; splits=" << rem.splits << "; collapses=" << rem.collapses << "; flips=" << rem.flips
           << "; area=" << rem.areaBefore << " -> " << rem.areaAfter
           << "; maxDeviation=" << rem.maxDeviation
           << "; watertight=" << (meshgen::watertightReport(work).watertight ? "yes" : "no")
           << "; repairs=" << out.repairSummary;
        if (!rem.ok) ss << "; note=remesh failed (" << rem.error << ")";
        ss << "; remeshQuality=subFloor:" << rem.subFloorTriangles
           << ",sub10:" << rem.sub10Triangles
           << ",worstQ:" << rem.worstFaceQuality
           << ",subQ:" << rem.subQualityTriangles
           << ",intersections:" << rem.selfIntersectingPairs;
        ss << remeshSettingsSummary(req.remesh);
        ss << "\n[Remesh:staged] keptStage=" << run.staged.keptStage
               << " keptFromInput=" << (run.staged.keptFromInput ? 1 : 0)
               << " reason=" << run.staged.keepReason
               << " growth=" << req.remesh.surfaceGrowthRate
               << " minQuality=" << req.remesh.minFaceQuality
               << " strict=" << (req.remesh.strictMinFaceQuality ? 1 : 0)
               << " worstQ=" << rem.worstFaceQuality
               << " subQ=" << rem.subQualityTriangles
               << " intersections=" << rem.selfIntersectingPairs;
            const auto& kept = run.staged.stages[run.staged.keptStage];
            if (!kept.stoppedReason.empty())
                ss << " iterationsUsed=" << kept.iterationsUsed
                   << " bestIteration=" << kept.bestIteration
                   << " stop=" << kept.stoppedReason;
            ss << ";";
            for (const auto& st : run.staged.stages) {
                const double drift = st.areaBefore > 0.0
                                         ? std::abs(st.areaAfter - st.areaBefore) / st.areaBefore
                                         : 0.0;
                ss << "\n[Remesh:stage:" << st.name << "] faces=" << st.facesAfter
                   << " verts=" << st.vertsAfter
                   << " worstQ=" << st.worstFaceQuality
                   << " subQ=" << st.subQualityTriangles
                   << " gradingSplits=" << st.gradingSplits
                   << " maxNeighborRatio=" << st.maxNeighborEdgeRatio
                   << " sizeViolations=" << st.sizeViolations
                   << " maxSizeRatio=" << st.maxSizeRatio
                   << " splits=" << st.splits
                   << " collapses=" << st.collapses
                   << " flips=" << st.flips
                   << " areaDrift=" << drift
                   << " intersections=" << st.selfIntersectingPairs
                   << " watertight=" << (st.watertight ? 1 : 0)
                   << " ok=" << (st.ok ? 1 : 0);
                 if (!st.stoppedReason.empty())
                     ss << " iterationsUsed=" << st.iterationsUsed
                        << " bestIteration=" << st.bestIteration
                        << " stop=" << st.stoppedReason;
                 ss << ";";
            }
            const auto& h = run.staged.stages[run.staged.keptStage].qualityHistogram;
            ss << "\n[Remesh:histogram]";
            for (int i = 0; i < meshgen::QualityHistogram::kBins; ++i)
                ss << " " << kQualityBinLabels[i] << "="
                   << h.counts[static_cast<std::size_t>(i)];
            ss << " total=" << h.total << ";";
        out.report = ss.str();
        stage(100, "done");
        return out;
    }

    // Neither a remesh preview nor a volume mesh was requested.
    return earlyFail(
        "No meshing output requested; enable the remesh preview or volume mesh.");
}

} // namespace cfd





