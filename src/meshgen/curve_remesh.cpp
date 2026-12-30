#include "meshgen/curve_remesh.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
RemeshStageResult runCurveRemeshStage(const RemeshStageInput& in) {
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
    const bool inWt = watertightReport(s).watertight;
    if (!inWt) {
        r.ok = false;
        r.error = "input surface is not watertight";
        return r;
    }

    const auto chains = findCurvedFeatureChains(s, lim.featureAngleDeg);
    r.curveChainsProcessed = chains.size();

    if (chains.empty()) {
        r.ok = true;
        r.watertight = true;
        r.areaDrift = 0.0;
        r.mesh = s;
        return r;
    }

    const double areaBefore = remesh_detail::totalArea(s);
    SurfaceMesh subdivided = subdivideCurveChains(s, sizes, origIndex, chains);

    const double areaAfter = remesh_detail::totalArea(subdivided);
    r.areaDrift = areaBefore > 0.0
                      ? std::abs(areaAfter - areaBefore) / areaBefore
                      : std::numeric_limits<double>::infinity();
    r.watertight = watertightReport(subdivided).watertight;

    if (!r.watertight) {
        r.ok = false;
        r.error = "stage broke watertightness";
        r.mesh = s;
        return r;
    }

    // Count vertices added.
    r.vertsAdded = subdivided.verts.size() - s.verts.size();
    r.ok = true;
    r.mesh = std::move(subdivided);
    return r;
}
SurfaceMesh subdivideCurveChains(
    const SurfaceMesh& s, const SizeField& sizes, const TriIndex& orig,
    const std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>>& chains) {
    // Collect chain edge keys that are longer than the local target h.
    std::unordered_set<std::uint64_t> chainKeys;
    for (const auto& chain : chains)
        for (const auto& e : chain) {
            const auto& pa = s.verts[e.first];
            const auto& pb = s.verts[e.second];
            const Pt mid{(pa[0] + pb[0]) * 0.5, (pa[1] + pb[1]) * 0.5,
                         (pa[2] + pb[2]) * 0.5};
            if (remesh_detail::len3(remesh_detail::sub(pb, pa)) <= sizes.sizeAt(mid)) continue; // already fine
            const auto k = (e.first < e.second)
                ? (static_cast<std::uint64_t>(e.first) << 32) | e.second
                : (static_cast<std::uint64_t>(e.second) << 32) | e.first;
            chainKeys.insert(k);
        }

    // For each chain edge, compute midpoint. Build vertex remap: original
    // vertices stay, midpoints get new indices.
    std::vector<Pt> newVerts = s.verts;
    std::unordered_map<std::uint64_t, std::uint32_t> midpointIdx;

    for (const auto& k : chainKeys) {
        const std::uint32_t a = static_cast<std::uint32_t>(k >> 32);
        const std::uint32_t b = static_cast<std::uint32_t>(k & 0xffffffffu);
        // Project the raw midpoint back to the original surface: a long rim
        // chord's midpoint would otherwise sit inside the curved surface by
        // the sagitta (0.26 for a 1.34 chord on radius 1).
        const Pt raw{(s.verts[a][0] + s.verts[b][0]) * 0.5,
                     (s.verts[a][1] + s.verts[b][1]) * 0.5,
                     (s.verts[a][2] + s.verts[b][2]) * 0.5};
        const Pt mid = orig.closestPoint(raw);
        midpointIdx[k] = static_cast<std::uint32_t>(newVerts.size());
        newVerts.push_back(mid);
    }

    // Rebuild triangles: for each triangle, if an edge is a chain edge,
    // split it into two triangles using the midpoint.
    SurfaceMesh out;
    out.verts = std::move(newVerts);
    for (const auto& t : s.tris) {
        const std::uint32_t a = t[0], b = t[1], c = t[2];
        const auto kab = (a < b)
            ? (static_cast<std::uint64_t>(a) << 32) | b
            : (static_cast<std::uint64_t>(b) << 32) | a;
        const auto kbc = (b < c)
            ? (static_cast<std::uint64_t>(b) << 32) | c
            : (static_cast<std::uint64_t>(c) << 32) | b;
        const auto kca = (c < a)
            ? (static_cast<std::uint64_t>(c) << 32) | a
            : (static_cast<std::uint64_t>(a) << 32) | c;

        const auto itAB = midpointIdx.find(kab);
        const auto itBC = midpointIdx.find(kbc);
        const auto itCA = midpointIdx.find(kca);

        // Count how many edges of this triangle are chain edges.
        int chainCount = (itAB != midpointIdx.end()) + (itBC != midpointIdx.end()) +
                         (itCA != midpointIdx.end());

        if (chainCount == 0) {
            out.tris.push_back(t);
        } else if (chainCount == 1) {
            // One split edge: split triangle into 2, preserving winding.
            if (itAB != midpointIdx.end()) {
                const std::uint32_t m = itAB->second;
                out.tris.push_back({a, m, c});
                out.tris.push_back({m, b, c});
            } else if (itBC != midpointIdx.end()) {
                const std::uint32_t m = itBC->second;
                out.tris.push_back({b, m, a});
                out.tris.push_back({m, c, a});
            } else { // kca
                const std::uint32_t m = itCA->second;
                out.tris.push_back({c, m, b});
                out.tris.push_back({m, a, b});
            }
        } else if (chainCount == 2) {
            // Two split edges: fan from the midpoint shared by the two split
            // edges' common vertex side, covering the 5-gon boundary.
            if (itAB != midpointIdx.end() && itBC != midpointIdx.end()) {
                // split edges ab, bc (shared vertex b)
                const std::uint32_t mab = itAB->second, mbc = itBC->second;
                out.tris.push_back({mab, b, mbc});
                out.tris.push_back({mab, mbc, c});
                out.tris.push_back({mab, c, a});
            } else if (itBC != midpointIdx.end() && itCA != midpointIdx.end()) {
                // split edges bc, ca (shared vertex c)
                const std::uint32_t mbc = itBC->second, mca = itCA->second;
                out.tris.push_back({mbc, c, mca});
                out.tris.push_back({mbc, mca, a});
                out.tris.push_back({mbc, a, b});
            } else { // kca, kab (shared vertex a)
                const std::uint32_t mca = itCA->second, mab = itAB->second;
                out.tris.push_back({mca, a, mab});
                out.tris.push_back({mca, mab, b});
                out.tris.push_back({mca, b, c});
            }
        } else {
            // chainCount == 3: all edges split into 4 triangles around center.
            const std::uint32_t mab = itAB->second, mbc = itBC->second,
                               mca = itCA->second;
            out.tris.push_back({a, mab, mca});
            out.tris.push_back({mab, b, mbc});
            out.tris.push_back({mca, mbc, c});
            out.tris.push_back({mab, mbc, mca});
        }
    }
    return out;
}
} // namespace meshgen
