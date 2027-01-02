#include "meshgen/mesh_pipeline.h"

#include "meshgen/solid_normalization.h"
#include "meshgen/surface_repair.h"

#include <algorithm>
#include <sstream>
#include <string>

namespace meshgen {
namespace {

std::string gateError(const WatertightReport& rep) {
    std::ostringstream ss;
    ss << "STL is not watertight: " << rep.openEdges << " open edges, "
       << rep.nonManifoldEdges << " non-manifold edges, " << rep.degenerate
       << " degenerate triangles";
    if (rep.nonManifoldVerts > 0)
        ss << ", " << rep.nonManifoldVerts << " non-manifold vertices";
    return ss.str();
}

} // namespace

MeshPipelineResult runMeshPipeline(SurfaceMesh& input, const MeshPipelineOptions& opts) {
    MeshPipelineResult res;
    res.trisInput = input.tris.size();

    // 1. Repair the soup before judging it; a surface that stays broken or
    //    self-intersects is refused (never partially meshed).
    const auto repair = repairSurface(input);
    res.repairSummary = repair.summary;
    if (repair.selfIntersectingPairs > 0) {
        res.error = "STL self-intersects: " + std::to_string(repair.selfIntersectingPairs) +
                    " triangle pairs";
        return res;
    }

    // 2. Watertight gate.
    const auto rep = watertightReport(input);
    if (!rep.watertight) {
        res.error = gateError(rep);
        return res;
    }

    // 3. Normalize shell roles/winding before any fill/remesh: local flips,
    //    containment tree (solid/cavity/nested solid), per-shell orientation,
    //    and touching/overlap refusal.
    NormalizationReport norm;
    if (!normalizeShells(input, RepairLimits{}, norm)) {
        res.error = "solid normalization: " + norm.error;
        return res;
    }
    res.repairSummary += "; normalized shells=" + std::to_string(norm.shells) +
                         " localFlipped=" + std::to_string(norm.localFlipped) +
                         " componentsFlipped=" + std::to_string(norm.componentsFlipped) +
                         " cavities=" + std::to_string(norm.cavities) +
                         " nestedSolids=" + std::to_string(norm.nestedSolids) +
                         " materialVolume=" + std::to_string(norm.materialVolume);

    // 4. Surface remesh. The wall is remeshed on its own - the exact
    //    same staged remesh the Remesh Preview shows - so the preview
    //    surface IS the volume mesh's wall patch (workflow: the
    //    surface mesh becomes the boundary verbatim). The domain box
    //    shell is remeshed separately at the farfield size and passed
    //    to the fill as seed points. (Previously wall+box were remeshed
    //    as one union surface with per-vertex base sizes and split back
    //    by on-plane vertex classification; the union size field capped
    //    wall vertices at Base Size, sizing flat wall regions
    //    differently from the preview - measured 2668 preview triangles
    //    vs a 2424-triangle wall patch at identical settings - and the
    //    split could misassign triangles near box planes.)
    SurfaceMesh work = input;
    const SizeField sizes(work, opts.domainMin, opts.domainMax, opts.sizeField);
    SurfaceMesh boxPart;
    bool haveBoxPart = false;
    RemeshStagedReport staged;
    staged = remeshSurfaceStaged(work, sizes, opts.remesh, opts.remeshStages);
    if (opts.volumeMesh && opts.prismFront && opts.remeshBoxFaces) {
        const double domDx = opts.domainMax[0] - opts.domainMin[0];
        const double domDy = opts.domainMax[1] - opts.domainMin[1];
        const double domDz = opts.domainMax[2] - opts.domainMin[2];
        const double domExtent = std::max({domDx, domDy, domDz});
        const double domDiag = std::sqrt(domDx * domDx + domDy * domDy + domDz * domDz);
        const double cfgHMax = opts.sizeField.hMax > 0.0 ? opts.sizeField.hMax : 0.08 * domDiag;
        const double boxTarget = std::max(cfgHMax, domExtent / 100.0);
        SurfaceMesh shell = makeBoxShellSurface(opts.domainMin, opts.domainMax, boxTarget);
        SizeFieldLimits blim;
        blim.hMin = boxTarget;
        blim.hMax = boxTarget;
        const SizeField boxSizes(shell, opts.domainMin, opts.domainMax, blim);
        remeshSurfaceStaged(shell, boxSizes, opts.remesh, opts.remeshStages);
        if (!shell.tris.empty()) {
            boxPart = std::move(shell);
            haveBoxPart = true;
        }
    }
    res.surface = std::move(work);
    res.staged = staged;
    res.remesh = staged.final;
    res.remeshOk = res.remesh.ok;
    res.surfaceWatertight = watertightReport(res.surface).watertight;
    res.trisRemeshed = res.surface.tris.size();
    res.vertsRemeshed = res.surface.verts.size();
    res.effHMin = opts.sizeField.hMin;
    res.domainMin = opts.domainMin;
    res.domainMax = opts.domainMax;
    res.baseSize = opts.baseSize;

    if (res.surface.tris.empty()) {
        res.error = "Remesh produced an empty surface";
        return res;
    }

    if (!opts.volumeMesh)
        return res;

    // 5. Volume fill through the unified volume module (backend choice
    //    inside: prism-first vs octree, one report shape).
    const double D = std::max({opts.domainMax[0] - opts.domainMin[0],
                              opts.domainMax[1] - opts.domainMin[1],
                              opts.domainMax[2] - opts.domainMin[2]});
    const std::array<double, 3> fallbackSeed{opts.domainMin[0] + 1e-3 * D,
                                            opts.domainMin[1] + 1e-3 * D,
                                            opts.domainMin[2] + 1e-3 * D};
    const std::array<double, 3> seed = opts.hasSeed ? opts.seed : fallbackSeed;
    VolumeMeshConfig vcfg;
    vcfg.domainMin = opts.domainMin;
    vcfg.domainMax = opts.domainMax;
    vcfg.hMin = opts.sizeField.hMin;
    vcfg.hMax = opts.sizeField.hMax;
    vcfg.seed = seed;
    vcfg.prismFront = opts.prismFront;
    vcfg.coreFill = opts.coreFill;
    vcfg.remeshBoxFaces = opts.remeshBoxFaces;
    vcfg.boxSurface = haveBoxPart ? &boxPart : nullptr;
    vcfg.prismLayerCount = opts.prismLayerCount;
    vcfg.prismExpansion = opts.prismExpansion;
    vcfg.prismThicknessTotal = opts.prismThicknessTotal;
    vcfg.prismFirstLayerThickness = opts.prismFirstLayerThickness;
    vcfg.prismFirstAspectRatio = opts.prismFirstAspectRatio;
    vcfg.prismMinThicknessPct = opts.prismMinThicknessPct;
    vcfg.prismGapFillPct = opts.prismGapFillPct;
    vcfg.prismMaxLayerEdge = opts.prismMaxLayerEdge;
    vcfg.boxPatchNames = opts.boxPatchNames;

    auto vres = generateVolumeMesh(res.surface, sizes, vcfg);
    res.volume = std::move(vres);
    res.volumeConfig = vcfg;
    if (res.volume.mesh.nCells() == 0) {
        res.error = "volume mesh: " + (res.volume.report.error.empty()
                                           ? std::string("no cells")
                                           : res.volume.report.error);
        return res;
    }
    res.volumeOk = true;
    return res;
}

} // namespace meshgen
