#include "cfd/mesher_service.h"
#include "cfd/mesh_quality.h"

#include "io/mesh_loader.h"
#include "meshgen/mesh_pipeline.h"
#include "meshgen/size_field.h"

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
    // Same 3/6/3 Standard Auto box as before, via the shared resolver so the
    // default path and the new contract cannot drift.
    DomainSettings ds;
    ds.mode = DomainMode::Auto;
    ds.flow = flow;
    ds.preset = DomainPreset::Standard;
    const DomainResolution r = resolveDomain(s, ds);
    return {r.min, r.max};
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

} // namespace

meshgen::RemeshLimits remeshLimitsFrom(const RemeshSettings& s) {
    meshgen::RemeshLimits lim;
    lim.splitFactor = s.splitFactor;
    lim.collapseFactor = s.collapseFactor;
    // The size-field gradation and the post-size-field grading pass share one
    // limit: the single configured value fans out to both.
    lim.gradationRate = s.gradationRate;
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

double resolvedMaxChordalError(const RemeshSettings& s, double baseSize) {
    if (s.maxChordalError > 0.0 && std::isfinite(s.maxChordalError))
        return s.maxChordalError; // explicit absolute: verbatim, never reinterpreted
    if (s.maxChordalErrorPct > 0.0 && std::isfinite(s.maxChordalErrorPct) &&
        baseSize > 0.0 && std::isfinite(baseSize))
        return baseSize * s.maxChordalErrorPct / 100.0;
    return 0.0;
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
    slim.maxChordalError = resolvedMaxChordalError(s, baseSize);
    // One configured value fans out to the size-field smoothing and the
    // remesh grading pass; <=1 is off in both.
    slim.gradationRate = s.gradationRate;
    const double target = slim.hMin > 0.0 ? slim.hMin : 0.05;
    const double frac = (s.minSurfaceSizeFraction > 0.0 && s.minSurfaceSizeFraction < 100.0)
                            ? s.minSurfaceSizeFraction
                            : 100.0;
    slim.hFloor = frac >= 100.0 ? 0.0 : std::min(target, baseSize * frac / 100.0);
}

namespace {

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
    if (!std::isfinite(s.maxChordalErrorPct) || s.maxChordalErrorPct < 0.0 ||
        s.maxChordalErrorPct > 1000.0)
        return "maxChordalErrorPct must be in [0, 1000] (% of Base Size, 0 = off)";
    if (!std::isfinite(s.gradationRate) || s.gradationRate < 0.0)
        return "gradationRate must be finite and >= 0 (1.0 or less = off)";
    if (s.prismLayers && (s.prismLayerCount < 1 || s.prismLayerCount > 255))
        return "prismLayerCount must be in [1, 255]";
    if (!std::isfinite(s.prismExpansion) || s.prismExpansion < 1.0 || s.prismExpansion > 2.0)
        return "prismExpansion must be in [1, 2]";
    if (!std::isfinite(s.prismThicknessPct) || s.prismThicknessPct <= 0.0 ||
        s.prismThicknessPct > 1000.0)
        return "prismThicknessPct must be in (0, 1000]";
    if (!std::isfinite(s.prismFirstLayerPct) || s.prismFirstLayerPct < 0.0 ||
        s.prismFirstLayerPct > 1000.0)
        return "prismFirstLayerPct must be in [0, 1000] (% of Base Size, 0 = derive)";
    if (!std::isfinite(s.prismFirstAspectRatio) || s.prismFirstAspectRatio < 0.0 ||
        s.prismFirstAspectRatio > 1000.0)
        return "prismFirstAspectRatio must be in [0, 1000] (0 = off)";
    if (!std::isfinite(s.prismMinThicknessPct) || s.prismMinThicknessPct < 0.0 ||
        s.prismMinThicknessPct > 100.0)
        return "prismMinThicknessPct must be in [0, 100]";
    if (!std::isfinite(s.prismGapFillPct) || s.prismGapFillPct <= 0.0 ||
        s.prismGapFillPct > 100.0)
        return "prismGapFillPct must be in (0, 100]";
    if (!std::isfinite(s.prismMaxLayerEdge) || s.prismMaxLayerEdge < 0.0)
        return "prismMaxLayerEdge must be finite and >= 0 (0 = no cap)";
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
       << " chordPct=" << s.maxChordalErrorPct
       << " chordAbs=" << s.maxChordalError
       << " gradation=" << s.gradationRate
       << " (applied to size field + remesh grading)"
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
       << " pFirst=" << s.prismFirstLayerPct
       << " pAspect=" << s.prismFirstAspectRatio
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

static std::string commas(std::size_t v) {
    std::string out = std::to_string(v);
    for (int i = static_cast<int>(out.size()) - 3; i > 0; i -= 3)
        out.insert(static_cast<std::size_t>(i), ",");
    return out;
}
static void logRemeshSummary(const char* stage, const meshgen::RemeshReport& rem,
                             std::size_t trisBefore, std::size_t trisAfter,
                             std::size_t verts, double hmin, bool watertight) {
    std::cout << "[Remesh] " << stage << "\n"
              << "  mesh        " << commas(trisBefore) << " -> " << commas(trisAfter)
              << " tris (" << commas(verts) << " verts)\n"
              << "  quality     worst " << brief(rem.worstFaceQuality)
              << " | min angle " << brief(rem.minAngleBeforeDeg) << " -> "
              << brief(rem.minAngleAfterDeg) << " deg"
              << " | sub5 " << rem.subFloorTriangles
              << " | sub10 " << rem.sub10Triangles << "\n"
              << "  operations  splits " << rem.splits << " | collapses " << rem.collapses
              << " | flips " << rem.flips << " | final swaps " << rem.flipFinalBatchSwaps << "\n"
              << "  area        " << brief(rem.areaBefore) << " -> " << brief(rem.areaAfter)
              << " | deviation " << brief(rem.maxDeviation) << " | h " << brief(hmin) << "\n"
              << "  result      watertight " << (watertight ? "yes" : "no");
    if (!rem.ok) std::cout << " | FAILED: " << rem.error;
    std::cout << std::endl;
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
    std::cout << "[Remesh] stages\n"
              << "  stage          faces            worstQ    subQ  split  collapse  flip  sizeViol  drift      status\n";
    for (const auto& st : staged.stages) {
        const double drift = st.areaBefore > 0.0
                                 ? std::fabs(st.areaAfter - st.areaBefore) / st.areaBefore
                                 : 0.0;
        std::cout << "  " << std::left << std::setw(14) << st.name << std::right
                  << std::setw(7) << commas(st.facesBefore) << " -> " << std::setw(6) << commas(st.facesAfter)
                  << "  " << std::setw(8) << brief(st.worstFaceQuality)
                  << "  " << std::setw(4) << st.subQualityTriangles
                  << "  " << std::setw(5) << st.splits
                  << "  " << std::setw(8) << st.collapses
                  << "  " << std::setw(4) << st.flips
                  << "  " << std::setw(8) << st.sizeViolations
                  << "  " << std::setw(9) << brief(drift)
                  << "  " << (st.ok ? "ok" : "FAILED");
        if (!st.stoppedReason.empty())
            std::cout << " (iters " << st.iterationsUsed << ", best " << st.bestIteration
                      << ", " << st.stoppedReason << ")";
        std::cout << "\n";
        if (st.flipBatches > 0)
            std::cout << "                 flip batches " << st.flipBatches
                      << " | final swaps " << st.flipFinalBatchSwaps << "\n";
        if (st.smoothIters > 0)
            std::cout << "                 smoothing " << st.smoothIters << " iters ("
                      << st.smoothStopReason << ") | dWorstQ " << brief(st.smoothDeltaWorstQ)
                      << " | dMinAngle " << brief(st.smoothDeltaMinAngleDeg) << " deg\n";
        if (st.gradingSplits)
            std::cout << "                 grading splits " << st.gradingSplits << "\n";
        if (st.sizeViolations)
            std::cout << "                 size violations " << st.sizeViolations
                      << " (max ratio " << brief(st.maxSizeRatio) << ")\n";
        if (!st.error.empty())
            std::cout << "                 error: " << st.error << "\n";
    }
    if (staged.expectedTriangles > 0.0) {
        const std::size_t actual = staged.stages[staged.keptStage].facesAfter;
        std::cout << "[Remesh] sizing\n"
                  << "  chordal resolved " << brief(staged.resolvedChordalError)
                  << " | expected ~" << commas(static_cast<std::size_t>(staged.expectedTriangles))
                  << " tris | actual " << commas(actual)
                  << " | ratio " << brief(static_cast<double>(actual) / staged.expectedTriangles)
                  << "\n";
    }
    const auto& h = staged.stages[staged.keptStage].qualityHistogram;
    std::cout << "[Remesh] quality distribution\n  ";
    bool first = true;
    for (int i = 0; i < meshgen::QualityHistogram::kBins; ++i) {
        if (h.counts[static_cast<std::size_t>(i)] == 0) continue;
        if (!first) std::cout << " | ";
        first = false;
        std::cout << kQualityBinLabels[i] << " " << commas(h.counts[static_cast<std::size_t>(i)]);
    }
    std::cout << " | total " << commas(h.total) << "\n";
}
// MW-P1-1: one resolved-sizing line (base/target/floor/max/chordal as an
// absolute value and % of base, expected vs actual) so "why so many
// triangles?" is answerable from the log alone.
static void logResolvedSizing(double baseSize, const meshgen::RemeshStagedReport& staged,
                              std::size_t actualTris) {
    const double chordal = staged.resolvedChordalError;
    const double pctOfBase = baseSize > 0.0 ? chordal / baseSize * 100.0 : 0.0;
    std::cout << "[Remesh] sizing resolved\n"
              << "  base " << brief(baseSize) << " | target " << brief(staged.resolvedHMin)
              << " | floor " << brief(staged.resolvedHFloor)
              << " | hMax " << brief(staged.resolvedHMax) << "\n"
              << "  chordal " << brief(chordal) << " (" << brief(pctOfBase) << "% of base)";
    if (staged.expectedTriangles > 0.0)
        std::cout << " | expected ~" << commas(static_cast<std::size_t>(staged.expectedTriangles))
                  << " tris | actual " << commas(actualTris) << " | ratio "
                  << brief(static_cast<double>(actualTris) / staged.expectedTriangles);
    std::cout << "\n";
}
static std::string leavesByLevelText(const meshgen::UnifiedVolumeReport& r) {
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

// "hexes=69906,polyhedra=8511" -> "hexes 69906 · polyhedra 8511" for the
// human-readable summary lines.
static std::string prettyList(const std::string& tokenList) {
    std::string out;
    for (const char c : tokenList) {
        if (c == '=') out += ' ';
        else if (c == ',') out += " · ";
        else out += c;
    }
    return out;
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

static void logVolumeMesh(const meshgen::UnifiedVolumeReport& r,
                          const fvm::Mesh<3>& mesh, const cfd::MeshQualityReport& q,
                          const std::string& cellTypes) {
    if (r.prismFront) {
        const auto& ps = r.prismSettings;
        std::cout << "[Volume] prism-first\n"
                  << "  sizing      hMax " << brief(ps.hMax)
                  << " | expansion " << brief(ps.layers.expansionRatio) << "\n"
                  << "  layers      requested " << r.layersRequested
                  << " | scheduled " << r.layersScheduled
                  << " | built " << r.layers << " | min " << r.minLayers << "\n"
                  << "              first " << brief(r.firstLayer)
                  << " | min first " << brief(r.minFirstLayer)
                  << " | total " << brief(r.achievedTotalThickness)
                  << " | requested " << brief(r.requestedTotalThickness) << "\n"
                  << "  guards      collapsed " << r.collapsedLayers
                  << " | zero verts " << r.zeroLayerVertices
                  << " | zero area " << brief(r.zeroLayerAreaFraction)
                  << " | min supported " << brief(r.minSupportedThickness)
                  << (r.prismsSkipped ? " | skipped" : "") << "\n"
                  << "  prisms      true " << commas(r.truePrismCells)
                  << " | mixed " << commas(r.mixedPrismCells)
                  << " | front " << commas(r.frontTriangles) << " tris"
                  << " | fill points " << commas(r.points)
                  << " | tets " << commas(r.tetCells) << "\n"
                  << "  front       recovered " << commas(r.frontRecovered) << " / "
                  << commas(r.frontTriangles)
                  << (r.warning.empty() ? "" : (" | warning " + r.warning)) << "\n"
                  << "  cells       " << cellTypes
                  << " | total " << commas(mesh.nCells())
                  << " | faces " << commas(r.faces)
                  << " | verts " << commas(r.vertices)
                  << " | non-manifold " << r.nonManifoldFaces << "\n"
                  << "  volumes     fluid " << brief(r.fluidVolume)
                  << " | prism " << brief(r.prismVolume)
                  << " | conservation " << (r.error.empty() ? "ok" : "failed") << "\n"
                  << "  quality     min vol " << brief(q.minVolume)
                  << " | max aspect " << brief(q.maxAspectRatio)
                  << " | max non-orth " << brief(q.maxNonOrthogonality)
                  << " | max skewness " << brief(q.maxSkewness) << "\n";
        for (std::size_t i = 0; i < r.patches.size(); ++i)
            std::cout << (i == 0 ? "  patches     " : "              ")
                      << r.patches[i].first << " " << r.patches[i].second << "\n";
        return;
    }

    const auto& s = r.octreeSettings;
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

    const MesherMode requestedMode =
        req.volumeMesh ? MesherMode::Volume : MesherMode::RemeshPreview;
    out.requestedMode = requestedMode;

    std::string domainReport; // set once the domain is resolved (FD-P0-1)
    auto earlyFail = [&](const std::string& msg) {
        out.mode = MesherMode::Refused;
        out.result.error = msg;
        std::ostringstream ss;
        if (!domainReport.empty()) ss << domainReport << "; ";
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

    // Resolve the domain/base size and translate the app settings into the
    // pipeline options; the pipeline owns the step order and the volume
    // dispatch (prism-first vs octree) and returns one structured result.
    const auto [surfMn, surfMx] = surfaceBounds(surf);
    const DomainResolution dom = resolveDomain(surfMn, surfMx, req.domain);
    out.domain = dom;
    domainReport = domainRecipe(dom);
    if (!dom.valid)
        return earlyFail("Domain: " + joinErrors(dom.errors));
    const double surfaceDiag = std::sqrt(
        (surfMx[0] - surfMn[0]) * (surfMx[0] - surfMn[0]) +
        (surfMx[1] - surfMn[1]) * (surfMx[1] - surfMn[1]) +
        (surfMx[2] - surfMn[2]) * (surfMx[2] - surfMn[2]));
    const double autoBase = surfaceDiag / 100.0;
    const double baseSize = req.hMin > 0.0 ? req.hMin : autoBase;

    meshgen::RemeshLimits lim = remeshLimitsFrom(req.remesh);
    meshgen::RemeshStageOptions opts;
    opts.useGrading = req.remesh.useGrading;
    opts.useQualityCleanup = req.remesh.useQualityCleanup;
    opts.gradingPasses = req.remesh.gradingPasses;
    opts.cleanupPasses = req.remesh.cleanupPasses;
    meshgen::SizeFieldLimits slimP;
    slimP.hMin = baseSize * req.remesh.targetSurfaceSizePct / 100.0;
    applyRemeshSizeField(req.remesh, slimP, 0.0, baseSize); // preview default LFS = 0

    meshgen::MeshPipelineOptions po;
    po.remesh = lim;
    po.remeshStages = opts;
    po.sizeField = slimP;
    po.domainMin = dom.min;
    po.domainMax = dom.max;
    // P0: pass the resolver's seed through the pipeline contract. For the
    // default Auto/+X/Standard case this is the same domainMin + 1e-3*D the
    // pipeline derived before, so default volume meshes are unchanged.
    po.seed = dom.seed;
    po.hasSeed = true;
    po.baseSize = baseSize;
    po.volumeMesh = req.volumeMesh;
    po.prismFront = req.volumeMesher == VolumeMesher::PrismFront;
    po.coreFill = req.coreFill;
    po.remeshBoxFaces = req.remeshBoxFaces;
    po.prismLayerCount = req.remesh.prismLayers ? req.remesh.prismLayerCount : 0;
    po.prismExpansion = req.remesh.prismExpansion;
    po.prismThicknessTotal = req.remesh.prismThicknessPct / 100.0 * baseSize;
    po.prismFirstLayerThickness = req.remesh.prismFirstLayerPct / 100.0 * baseSize;
    po.prismFirstAspectRatio = req.remesh.prismFirstAspectRatio;
    po.prismMinThicknessPct = req.remesh.prismMinThicknessPct;
    po.prismGapFillPct = req.remesh.prismGapFillPct;
    po.prismMaxLayerEdge = req.remesh.prismMaxLayerEdge;
    po.boxPatchNames = req.domain.patchNames;

    stage(5, "preparing surface");
    meshgen::MeshPipelineResult res = meshgen::runMeshPipeline(surf, po);
    if (!res.ok())
        return earlyFail(res.error);
    out.repairSummary = res.repairSummary;

    if (req.volumeMesh) {
        stage(80, "surface remesh");
        logRemeshSummary("preview", res.remesh, res.trisInput, res.trisRemeshed,
                         res.vertsRemeshed, res.effHMin,
                         res.surfaceWatertight);
        logStagedStages("preview", res.staged);
        logResolvedSizing(baseSize, res.staged, res.trisRemeshed);
        stage(85, res.volume.report.prismFront ? "creating prisms" : "filling volume");

        const auto& cfg = res.volumeConfig;
        const auto& rep = res.volume.report;
        fvm::Mesh<3>& vmesh = res.volume.mesh;
        const std::string vError = rep.error;
        std::size_t vCells = rep.cells;
        std::size_t vFaces = rep.faces;
        std::size_t vVerts = rep.vertices;
        std::size_t vNonManifold = rep.nonManifoldFaces;
        double vFluidVolume = rep.fluidVolume;
        const auto& vPatches = rep.patches;
        std::string volumeExtra = meshgen::formatVolumeDetail(rep);
        if (vmesh.nCells() == 0) {
            const char* failureMode = !rep.prismFront
                ? "octree"
                : (cfg.prismLayerCount > 0 && !rep.prismsSkipped ? "prism-first"
                                                               : "volume fill (no prisms)");
            logVolumeFailure(failureMode, vError.empty() ? std::string("no cells") : vError);
            return earlyFail("volume mesh: " + (vError.empty() ? std::string("no cells") : vError));
        }
        const std::string cellTypes = cellTypeSummary(vmesh);
        auto shared = std::make_shared<const fvm::Mesh<3>>(std::move(vmesh));
        out.result = adoptMesh(shared);
        if (!out.result.error.empty()) return earlyFail(out.result.error);
        out.previewSurface = res.surface; // remeshed surface used for the volume
        out.mode = MesherMode::Volume;
        stage(95, "finalizing volume");
        const auto quality = analyzeMesh(*shared);
        logVolumeMesh(rep, *shared, quality, cellTypes);
        // Same report the CFD page's "Report Mesh Quality" action prints.
        std::cout << quality.format() << std::endl;
        std::ostringstream vss;
        vss << std::setprecision(6) << domainRecipe(dom) << "; ";
        vss << "requested=volume-mesh; mode=volume-mesh; cells=" << vCells
           << "; cellTypes=" << cellTypes
           << "; faces=" << vFaces << "; verts=" << vVerts
           << "; fluidVolume=" << vFluidVolume << volumeExtra
           << "; nonManifoldFaces=" << vNonManifold
           << "; maxNonOrtho=" << quality.maxNonOrthogonality
           << "; maxSkewness=" << quality.maxSkewness
           << "; minVolume=" << quality.minVolume
           << "; maxAspectRatio=" << quality.maxAspectRatio
           << "; hMin=" << cfg.hMin << "; hMax=" << cfg.hMax
           << "; chordalResolved=" << res.staged.resolvedChordalError
           << "; expected~" << res.staged.expectedTriangles
           << " actualTris=" << res.trisRemeshed
           << " ratio=" << (res.staged.expectedTriangles > 0.0
                                ? static_cast<double>(res.trisRemeshed) /
                                      res.staged.expectedTriangles
                                : 0.0)
           << ";";
        for (const auto& [name, n] : vPatches) vss << "; patch " << name << '=' << n;
        out.report = vss.str();
        {
            // Human-readable companion to the token report above (the status
            // line shows this; the token string stays machine-readable).
            std::ostringstream sum;
            sum << (rep.prismFront ? "Prism-front volume" : "Octree volume") << ": "
                << commas(vCells) << " cells (" << prettyList(cellTypes) << ")\n";
            sum << "Fluid volume " << brief(vFluidVolume) << " | faces " << commas(vFaces)
                << " | verts " << commas(vVerts) << " | non-manifold " << vNonManifold << "\n";
            if (rep.prismFront) {
                if (rep.polyhedraCells > 0 && rep.prismCells == 0) {
                    sum << "Dual polyhedra " << commas(rep.polyhedraCells) << " cells | layers "
                        << rep.layersScheduled << "/" << rep.layersRequested
                        << " | first layer " << brief(rep.firstLayer) << " | front recovered "
                        << commas(rep.frontRecovered) << "/" << commas(rep.frontTriangles) << "\n";
                } else {
                    sum << "Prisms " << commas(rep.truePrismCells) << " true | "
                        << commas(rep.mixedPrismCells) << " mixed | layers "
                        << rep.layersScheduled << "/" << rep.layersRequested
                        << " | first layer " << brief(rep.firstLayer) << " | front recovered "
                        << commas(rep.frontRecovered) << "/" << commas(rep.frontTriangles) << "\n";
                    if (rep.polyhedraCells > 0)
                        sum << "Core polyhedra " << commas(rep.polyhedraCells)
                            << " (tets " << commas(rep.tetCells) << ")\n";
                }
                if (rep.boxFillPoints > 0 || rep.refinedPoints > 0 || rep.smoothedPoints > 0 ||
                    rep.advFrontPoints > 0 || rep.improvedFlips > 0) {
                    sum << "Fill:";
                    if (rep.boxFillPoints > 0) sum << " box pts " << commas(rep.boxFillPoints);
                    if (rep.refinedPoints > 0) sum << " | refined " << commas(rep.refinedPoints);
                    if (rep.smoothedPoints > 0) sum << " | smoothed " << commas(rep.smoothedPoints);
                    if (rep.advFrontPoints > 0) sum << " | adv-front " << commas(rep.advFrontPoints);
                    if (rep.improvedFlips > 0) sum << " | improved " << commas(rep.improvedFlips);
                    sum << "\n";
                }
            } else {
                const std::size_t leaves = rep.fluidLeaves + rep.solidLeaves + rep.cutLeaves;
                sum << "Cut cells " << commas(rep.cutLeaves) << " | clipped " << commas(rep.cutCellsClipped)
                    << " | whole " << commas(rep.cutCellsApproximated) << " | dropped "
                    << commas(rep.cutCellsDropped) << " | leaves " << commas(leaves) << "\n";
            }
            sum << "Quality: max non-orth " << brief(quality.maxNonOrthogonality)
                << " | max skewness " << brief(quality.maxSkewness) << " | min volume "
                << brief(quality.minVolume) << " | max aspect " << brief(quality.maxAspectRatio)
                << "\n";
            sum << "Sizing: hMin " << brief(cfg.hMin) << " | hMax " << brief(cfg.hMax)
                << " | chordal " << brief(res.staged.resolvedChordalError) << " | surface "
                << commas(res.trisRemeshed) << " tris (expected ~"
                << commas(static_cast<std::size_t>(res.staged.expectedTriangles)) << ", ratio "
                << brief(res.staged.expectedTriangles > 0.0
                             ? static_cast<double>(res.trisRemeshed) /
                                   res.staged.expectedTriangles
                             : 0.0)
                << ")\n";
            sum << "Patches:\n";
            for (const auto& [name, count] : vPatches)
                sum << "  " << std::left << std::setw(12) << name << std::right << count << "\n";
            out.summary = sum.str();
        }
        stage(100, "done");
        return out;
    }

    // Remesh preview: return the remeshed surface for display only (no volume
    // mesh, no session).
    logResolvedSizing(baseSize, res.staged, res.trisRemeshed);
    stage(90, "finalizing surface");
    const auto& work = res.surface;
    const auto& rem = res.remesh;
    const auto& staged = res.staged;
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
                for (int k = 0; k < 3; ++k)
                    nrm[w][static_cast<std::size_t>(k)] += fn[k];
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
    ss << std::setprecision(6) << domainRecipe(dom) << "; ";
    ss << "requested=" << mesherModeName(requestedMode)
       << "; mode=remesh-preview; tris=" << res.trisInput << " -> " << res.trisRemeshed
       << "; verts=" << res.vertsRemeshed
       << "; hmin=" << res.effHMin
       << "; baseSize=" << baseSize
       << "; targetSize=" << staged.resolvedHMin
       << "; sizeFloor=" << staged.resolvedHFloor
       << "; hMax=" << staged.resolvedHMax
       << "; chordalResolved=" << staged.resolvedChordalError
       << "; chordalPctOfBase=" << (baseSize > 0.0
                                        ? staged.resolvedChordalError / baseSize * 100.0
                                        : 0.0)
       << "; expected~" << staged.expectedTriangles
       << " actualTris=" << res.trisRemeshed
       << " ratio=" << (staged.expectedTriangles > 0.0
                           ? static_cast<double>(res.trisRemeshed) / staged.expectedTriangles
                           : 0.0);
    if (req.remesh.targetSurfaceSizePct != 100.0)
        ss << " (target surface size " << req.remesh.targetSurfaceSizePct << "% of base)";
    else if (req.hMin <= 0.0) ss << " (auto from model diagonal)";
    const double floorP = baseSize * req.remesh.minSurfaceSizeFraction / 100.0;
    ss << "; minSizeFloor="
       << ((req.remesh.minSurfaceSizeFraction > 0.0 &&
            req.remesh.minSurfaceSizeFraction < 100.0) ? floorP : 0.0);
    ss << "; splits=" << rem.splits << "; collapses=" << rem.collapses << "; flips=" << rem.flips
       << "; area=" << rem.areaBefore << " -> " << rem.areaAfter
       << "; maxDeviation=" << rem.maxDeviation
       << "; watertight=" << (res.surfaceWatertight ? "yes" : "no")
       << "; repairs=" << out.repairSummary;
    if (!rem.ok) ss << "; note=remesh failed (" << rem.error << ")";
    ss << "; remeshQuality=subFloor:" << rem.subFloorTriangles
       << ",sub10:" << rem.sub10Triangles
       << ",worstQ:" << rem.worstFaceQuality
       << ",subQ:" << rem.subQualityTriangles
       << ",intersections:" << rem.selfIntersectingPairs;
    ss << remeshSettingsSummary(req.remesh);
    ss << "\n[Remesh:staged] keptStage=" << staged.keptStage
       << " keptFromInput=" << (staged.keptFromInput ? 1 : 0)
       << " reason=" << staged.keepReason
       << " gradation=" << req.remesh.gradationRate
       << " minQuality=" << req.remesh.minFaceQuality
       << " strict=" << (req.remesh.strictMinFaceQuality ? 1 : 0)
       << " worstQ=" << rem.worstFaceQuality
       << " subQ=" << rem.subQualityTriangles
       << " intersections=" << rem.selfIntersectingPairs;
    const auto& kept = staged.stages[staged.keptStage];
    if (!kept.stoppedReason.empty())
        ss << " iterationsUsed=" << kept.iterationsUsed
           << " bestIteration=" << kept.bestIteration
           << " stop=" << kept.stoppedReason;
    ss << ";";
    for (const auto& st : staged.stages) {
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
           << " flips=" << st.flips;
        if (st.flipBatches > 0)
            ss << " flipBatches=" << st.flipBatches
               << " finalSwaps=" << st.flipFinalBatchSwaps;
        if (st.smoothIters > 0)
            ss << " smoothIters=" << st.smoothIters
               << " smoothStop=" << st.smoothStopReason
               << " dWorstQ=" << st.smoothDeltaWorstQ
               << " dMinAngle=" << st.smoothDeltaMinAngleDeg;
        ss << " areaDrift=" << drift
           << " intersections=" << st.selfIntersectingPairs
           << " watertight=" << (st.watertight ? 1 : 0)
           << " ok=" << (st.ok ? 1 : 0);
        if (!st.stoppedReason.empty())
            ss << " iterationsUsed=" << st.iterationsUsed
               << " bestIteration=" << st.bestIteration
               << " stop=" << st.stoppedReason;
        ss << ";";
    }
    const auto& h = staged.stages[staged.keptStage].qualityHistogram;
    ss << "\n[Remesh:histogram]";
    for (int i = 0; i < meshgen::QualityHistogram::kBins; ++i)
        ss << " " << kQualityBinLabels[i] << "="
           << h.counts[static_cast<std::size_t>(i)];
    ss << " total=" << h.total << ";";
    out.report = ss.str();
    stage(100, "done");
    return out;
}
} // namespace cfd





