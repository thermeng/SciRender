#include "meshgen/volume_meshing.h"

#include <algorithm>
#include <sstream>

namespace meshgen {

namespace {

template <typename BackendReport>
void fillCommon(UnifiedVolumeReport& out, const fvm::Mesh<3>& mesh,
                const BackendReport& backend) {
    out.cells = mesh.nCells();
    out.faces = backend.faces;
    out.vertices = backend.vertices;
    out.nonManifoldFaces = backend.nonManifoldFaces;
    out.fluidVolume = backend.fluidVolume;
    out.patches = backend.patches;
    out.error = backend.error;
}

} // namespace

VolumeMeshResult generateVolumeMesh(const SurfaceMesh& surface, const SizeField& sizes,
                                    const VolumeMeshConfig& cfg) {
    VolumeMeshResult out;

    if (cfg.prismFront) {
        PrismVolumeSettings ps;
        ps.layers.nLayers = cfg.prismLayerCount;
        ps.layers.expansionRatio = cfg.prismExpansion;
        ps.layers.totalThickness = cfg.prismThicknessTotal;
        ps.layers.firstLayerThickness = cfg.prismFirstLayerThickness;
        ps.layers.firstAspectRatio = cfg.prismFirstAspectRatio;
        ps.layers.minThicknessPct = cfg.prismMinThicknessPct;
        ps.layers.gapFillPct = cfg.prismGapFillPct;
        ps.layers.maxFaceThicknessRatio = cfg.prismMaxLayerEdge;
        ps.layers.extrudeInward = false; // into the fluid
        ps.sizeField = &sizes;
        ps.coreFill = cfg.coreFill;
        ps.remeshBoxFaces = cfg.remeshBoxFaces;
        ps.boxSurface = cfg.boxSurface;
        ps.hMax = cfg.hMax;
        ps.seed = cfg.seed;
        ps.boxPatchNames = cfg.boxPatchNames;

        PrismVolumeReport r;
        out.mesh = generatePrismVolumeMesh(surface, cfg.domainMin, cfg.domainMax, ps, r);
        out.report.prismFront = true;
        out.report.prismSettings = ps;
        out.report.prismSettings.sizeField = nullptr; // the caller owns the field
        fillCommon(out.report, out.mesh, r);
        out.report.prismCells = r.prismCells;
        out.report.tetCells = r.tetCells;
        out.report.polyhedraCells = r.polyhedraCells;
        out.report.boxFillPoints = r.boxFillPoints;
        out.report.refinedPoints = r.refinedPoints;
        out.report.smoothedPoints = r.smoothedPoints;
        out.report.advFrontPoints = r.advFrontPoints;
        out.report.improvedFlips = r.improvedFlips;
        out.report.layers = r.layers;
        out.report.layersRequested = r.layersRequested;
        out.report.layersScheduled = r.layersScheduled;
        out.report.minLayers = r.minLayers;
        out.report.firstLayer = r.firstLayer;
        out.report.minFirstLayer = r.minFirstLayer;
        out.report.firstLayerRequested = r.firstLayerRequested;
        out.report.truePrismCells = r.truePrismCells;
        out.report.mixedPrismCells = r.mixedPrismCells;
        out.report.zeroLayerVertices = r.zeroLayerVertices;
        out.report.zeroLayerAreaFraction = r.zeroLayerAreaFraction;
        out.report.requestedTotalThickness = r.requestedTotalThickness;
        out.report.achievedTotalThickness = r.achievedTotalThickness;
        out.report.minSupportedThickness = r.minSupportedThickness;
        out.report.prismVolume = r.prismVolume;
        out.report.collapsedLayers = r.collapsedLayers;
        out.report.frontRecovered = r.frontRecovered;
        out.report.frontTriangles = r.frontTriangles;
        out.report.frontConstrainedKept = r.frontConstrainedKept;
        out.report.frontConstrainedTotal = r.frontConstrainedTotal;
        out.report.points = r.points;
        out.report.prismsSkipped = r.prismsSkipped;
        out.report.warning = r.warning;
        return out;
    }

    VolumeMeshSettings vs;
    vs.sizeField = &sizes;
    vs.hMin = cfg.hMin; // fallback only; the field is authoritative
    vs.hMax = cfg.hMax;
    vs.seed = cfg.seed;
    vs.boxPatchNames = cfg.boxPatchNames;
    vs.useOctreeBackground = true;
    vs.layerCount = cfg.prismLayerCount;
    vs.layerExpansion = cfg.prismExpansion;
    vs.layerTotalThickness = cfg.prismThicknessTotal;

    VolumeMeshReport r;
    out.mesh = generateVolumeMesh(surface, cfg.domainMin, cfg.domainMax, vs, r);
    out.report.octreeSettings = vs;
    out.report.octreeSettings.sizeField = nullptr; // the caller owns the field
    fillCommon(out.report, out.mesh, r);
    out.report.cutLeaves = r.cutLeaves;
    out.report.cutCellsClipped = r.cutCellsClipped;
    out.report.cutCellsApproximated = r.cutCellsApproximated;
    out.report.cutCellsDropped = r.cutCellsDropped;
    out.report.fluidLeaves = r.fluidLeaves;
    out.report.solidLeaves = r.solidLeaves;
    out.report.leavesByLevel = r.leavesByLevel;
    return out;
}

std::string formatVolumeDetail(const UnifiedVolumeReport& report) {
    if (report.prismFront) {
        std::ostringstream es;
        es << "; prismCells=" << report.prismCells << "; tetCells=" << report.tetCells
           << "; layers=" << report.layers << "/" << report.layersRequested
           << "; scheduled=" << report.layersScheduled
           << "; minLayers=" << report.minLayers
           << "; firstLayer=" << report.firstLayer
           << "; minFirstLayer=" << report.minFirstLayer
           << "; firstLayerRequested=" << report.firstLayerRequested
           << "; truePrisms=" << report.truePrismCells
           << "/mixedPrisms=" << report.mixedPrismCells
           << "; zeroLayerVertices=" << report.zeroLayerVertices
           << "/zeroAreaFrac=" << report.zeroLayerAreaFraction
           << "; requestedTotal=" << report.requestedTotalThickness
           << "; achievedTotal=" << report.achievedTotalThickness
           << (report.prismsSkipped ? "; prismsSkipped=1" : "")
           << "; frontConstrained=" << report.frontConstrainedKept << "/"
           << report.frontConstrainedTotal
           << "; frontRecovered=" << report.frontRecovered << "/" << report.frontTriangles
           << "; fillPoints=" << report.points;
        if (report.boxFillPoints > 0) es << "; boxPts=" << report.boxFillPoints;
        if (report.refinedPoints > 0) es << "; refinedPts=" << report.refinedPoints;
        if (report.smoothedPoints > 0) es << "; smoothedPts=" << report.smoothedPoints;
        if (report.advFrontPoints > 0) es << "; advPts=" << report.advFrontPoints;
        if (report.improvedFlips > 0) es << "; improvedFlips=" << report.improvedFlips;
        if (!report.warning.empty()) es << "; warning=" << report.warning;
        return es.str();
    }
    std::ostringstream es;
    es << "; cutCells=" << report.cutLeaves << " (clipped " << report.cutCellsClipped
       << ", whole " << report.cutCellsApproximated << ", dropped "
       << report.cutCellsDropped << ")";
    return es.str();
}

} // namespace meshgen
