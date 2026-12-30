#include "meshgen/fix_edge_folds.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
RemeshStageResult runFixEdgeFoldsStage(const RemeshStageInput& in) {
    const SurfaceMesh& s = in.mesh;
    const TriIndex& origIndex = in.origIndex;
    const SizeField& sizes = in.sizes;
    const RemeshLimits& lim = in.lim;
    RemeshStageResult r;
    r.mesh = s;

    if (!triangleIndicesValid(s) || s.tris.empty() || s.verts.empty()) {
        r.ok = false;
        r.error = "invalid or empty surface";
        return r;
    }

    // Detect overlapping faces first — the whole point of this stage is to
    // repair non-watertight (overlapping) input, so we don't reject on
    // watertightness before looking for folds.
    const auto folds = fix_edge_folds_detail::findOverlappingFoldEdges(s, lim.featureAngleDeg);
    r.foldFacesFixed = folds.size();

    if (folds.empty()) {
        // Nothing to fix: input must already be watertight.
        const bool inWt = watertightReport(s).watertight;
        r.ok = inWt;
        r.watertight = inWt;
        r.areaDrift = 0.0;
        r.mesh = s;
        if (!inWt) r.error = "input surface is not watertight";
        return r;
    }

    const double areaBefore = remesh_detail::totalArea(s);
    SurfaceMesh repaired = fix_edge_folds_detail::repairFolds(s, folds);

    const double areaAfter = remesh_detail::totalArea(repaired);
    r.areaDrift = areaBefore > 0.0
                      ? std::abs(areaAfter - areaBefore) / areaBefore
                      : std::numeric_limits<double>::infinity();
    r.watertight = watertightReport(repaired).watertight;

    // Fix Edge Folds removes duplicate area, so area "drift" from the dirty
    // input is expected and acceptable. Only watertightness is a hard gate.
    if (!r.watertight) {
        r.ok = false;
        r.error = "stage broke watertightness";
        r.mesh = s; // roll back
        return r;
    }

    r.ok = true;
    r.mesh = std::move(repaired);
    return r;
}
} // namespace meshgen

namespace meshgen {
namespace fix_edge_folds_detail {
SurfaceMesh repairFolds(const SurfaceMesh& s,
                               const std::vector<std::uint64_t>& foldEdges) {
    // Build edge -> face list map again to identify which faces to remove.
    struct FaceRef { std::uint32_t ti; std::uint32_t thirdV; };
    std::unordered_map<std::uint64_t, std::vector<FaceRef>> edgeFaces;
    edgeFaces.reserve(s.tris.size() * 3);
    for (std::uint32_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t a = t[e], b = t[(e + 1) % 3];
            const auto k = (a < b)
                ? (static_cast<std::uint64_t>(a) << 32) | b
                : (static_cast<std::uint64_t>(b) << 32) | a;
            const std::uint32_t third = t[(e + 2) % 3];
            edgeFaces[k].push_back(FaceRef{ti, third});
        }
    }

    // Collect fold edges into a set for O(1) lookup.
    std::unordered_set<std::uint64_t> foldSet(foldEdges.begin(), foldEdges.end());

    // Mark faces for removal: for each fold edge, remove the second face in
    // each overlapping pair (keep the first).
    std::vector<bool> removeTri(s.tris.size(), false);
    for (const auto& k : foldSet) {
        auto it = edgeFaces.find(k);
        if (it == edgeFaces.end()) continue;
        const auto& refs = it->second;
        const std::uint32_t a = static_cast<std::uint32_t>(k >> 32);
        const std::uint32_t b = static_cast<std::uint32_t>(k & 0xffffffffu);
        const double edgeLen = len3(sub(s.verts[a], s.verts[b]));
        if (edgeLen <= 0.0) continue;
        for (std::size_t i = 0; i < refs.size(); ++i) {
            for (std::size_t j = i + 1; j < refs.size(); ++j) {
                const std::uint32_t c1 = refs[i].thirdV;
                const std::uint32_t c2 = refs[j].thirdV;
                const double sep = len3(sub(s.verts[c1], s.verts[c2]));
                if (sep <= 1e-4 * edgeLen && !removeTri[refs[j].ti]) {
                    removeTri[refs[j].ti] = true;
                    break; // remove only one face per overlapping pair per edge
                }
            }
        }
    }

    // Build compacted mesh without removed triangles.
    SurfaceMesh out;
    std::vector<int> remap(s.verts.size(), -1);
    for (std::uint32_t ti = 0; ti < s.tris.size(); ++ti) {
        if (removeTri[ti]) continue;
        const auto& t = s.tris[ti];
        if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue;
        std::array<std::uint32_t, 3> nt{};
        for (int i = 0; i < 3; ++i) {
            if (remap[t[i]] < 0) {
                remap[t[i]] = static_cast<int>(out.verts.size());
                out.verts.push_back(s.verts[t[i]]);
            }
            nt[i] = static_cast<std::uint32_t>(remap[t[i]]);
        }
        out.tris.push_back(nt);
    }
    return out;
}
} // namespace fix_edge_folds_detail
} // namespace meshgen
