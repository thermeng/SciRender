#include "meshgen/thin_surface.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
RemeshStageResult runThinSurfaceStage(const RemeshStageInput& in) {
    const SurfaceMesh& s = in.mesh;
    const SizeField& sizes = in.sizes;
    const double featureAngleDeg = in.lim.featureAngleDeg;
    const double collapseFactor = in.lim.collapseFactor;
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

    const double flatThresholdDeg = 5.0;   // all normals within 5 deg = flat
    const double stepThresholdDeg = 15.0;  // normals within 15 deg = step

    HalfEdgeLimits hl{featureAngleDeg};
    HalfEdgeIndex idx(s, hl);

    // Compute face normals.
    std::vector<remesh_detail::Pt> normals(s.tris.size());
    for (std::size_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        normals[ti] = {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    }
    auto normLen = [](const remesh_detail::Pt& p) {
        return std::sqrt(remesh_detail::dot3(p, p));
    };
    auto normalAngleDeg = [&](std::size_t ti1, std::size_t ti2) -> double {
        const auto& n1 = normals[ti1];
        const auto& n2 = normals[ti2];
        const double l1 = normLen(n1);
        const double l2 = normLen(n2);
        if (l1 <= 1e-12 || l2 <= 1e-12) return 90.0;
        const double cs = std::clamp(remesh_detail::dot3(n1, n2) / (l1 * l2), -1.0, 1.0);
        return std::acos(cs) * 180.0 / 3.14159265358979323846;
    };

    // Flood-fill connected regions across non-feature edges.
    std::vector<bool> visited(s.tris.size(), false);
    std::size_t numFlat = 0, numStep = 0;
    std::vector<std::vector<std::uint32_t>> flatRegions, stepRegions;

    for (std::uint32_t startTi = 0; startTi < s.tris.size(); ++startTi) {
        if (visited[startTi]) continue;

        // BFS to collect all faces in this region.
        std::vector<std::uint32_t> region;
        region.push_back(startTi);
        visited[startTi] = true;
        std::size_t head = 0;
        while (head < region.size()) {
            std::uint32_t ti = region[head++];
            const auto& t = s.tris[ti];
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t a = t[e], b = t[(e + 1) % 3];
                if (idx.isFeatureEdge(a, b)) continue; // feature edge = region boundary
                for (const auto nti : idx.edgeTriangles(a, b)) {
                    if (nti == ti || visited[nti]) continue;
                    visited[nti] = true;
                    region.push_back(static_cast<std::uint32_t>(nti));
                }
            }
        }

        // Classify region by normal variation.
        double maxAngle = 0.0;
        for (const auto ti : region) {
            double a = normalAngleDeg(region[0], ti);
            maxAngle = std::max(maxAngle, a);
        }
        const double normalRange = maxAngle;

        if (normalRange <= flatThresholdDeg) {
            ++numFlat;
            flatRegions.push_back(std::move(region));
        } else if (normalRange <= stepThresholdDeg) {
            ++numStep;
            stepRegions.push_back(std::move(region));
        }
    }

    // Coarsen flat regions: collapse interior short edges with the standard
    // link condition, which keeps the surface manifold and watertight (a
    // triangle-removal shortcut leaves holes). Flat flags are carried through
    // each rebuild so later passes keep operating on the same regions.
    std::vector<bool> triIsFlat(s.tris.size(), false);
    for (const auto& reg : flatRegions)
        for (const auto ti : reg)
            triIsFlat[ti] = true;

    SurfaceMesh out = s;
    std::vector<bool> flatFlags = triIsFlat;

    int passes = 0;
    bool changed = true;
    while (changed && passes < 8) {
        changed = false;
        ++passes;
        HalfEdgeIndex idx2(out, hl);
        std::vector<bool> removed(out.tris.size(), false);
        std::vector<int> mergeTo(out.verts.size(), -1); // b -> a
        // Candidate edges: interior to a flat region (both incident tris flat).
        for (std::size_t ti = 0; ti < out.tris.size(); ++ti) {
            if (!flatFlags[ti]) continue;
            const auto& t = out.tris[ti];
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t a = t[e], b = t[(e + 1) % 3];
                if (mergeTo[a] >= 0 || mergeTo[b] >= 0) continue;
                const auto edgeTris = idx2.edgeTriangles(a, b);
                if (edgeTris.size() != 2) continue; // manifold interior edge only
                bool interior = true;
                std::uint32_t c1 = 0xffffffffu, c2 = 0xffffffffu;
                for (const auto oti : edgeTris) {
                    if (!flatFlags[oti]) { interior = false; break; }
                    const auto& ot = out.tris[oti];
                    for (int i = 0; i < 3; ++i) {
                        const std::uint32_t v = ot[i];
                        if (v != a && v != b) {
                            if (c1 == 0xffffffffu) c1 = v;
                            else c2 = v;
                        }
                    }
                }
                if (!interior || c1 == 0xffffffffu || c2 == 0xffffffffu) continue;
                // Link condition: opposite vertices must not already share an
                // edge, or the collapse creates a non-manifold edge.
                if (!idx2.edgeTriangles(c1, c2).empty()) continue;
                const double elen = remesh_detail::len3(
                    remesh_detail::sub(out.verts[a], out.verts[b]));
                const remesh_detail::Pt mid{(out.verts[a][0] + out.verts[b][0]) * 0.5,
                                            (out.verts[a][1] + out.verts[b][1]) * 0.5,
                                            (out.verts[a][2] + out.verts[b][2]) * 0.5};
                const double h = sizes.sizeAt(mid);
                if (elen >= collapseFactor * h) continue;
                // Collapse b into a. Reject if a resulting triangle would be
                // degenerate (zero area) or inverted.
                bool bad = false;
                const remesh_detail::Pt& pa = out.verts[a];
                for (std::size_t oti = 0; oti < out.tris.size() && !bad; ++oti) {
                    if (removed[oti]) continue;
                    const auto& ot = out.tris[oti];
                    if (ot[0] != b && ot[1] != b && ot[2] != b) continue;
                    remesh_detail::Pt q[3];
                    for (int i = 0; i < 3; ++i) {
                        const std::uint32_t v = ot[i];
                        q[i] = (v == b) ? pa : out.verts[v];
                    }
                    const double ux = q[1][0] - q[0][0], uy = q[1][1] - q[0][1],
                                 uz = q[1][2] - q[0][2];
                    const double vx = q[2][0] - q[0][0], vy = q[2][1] - q[0][1],
                                 vz = q[2][2] - q[0][2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz,
                                 nz = ux * vy - uy * vx;
                    if (std::sqrt(nx * nx + ny * ny + nz * nz) < 1e-12) bad = true;
                }
                if (bad) continue;
                mergeTo[b] = static_cast<int>(a);
                changed = true;
                break; // one collapse per triangle per pass
            }
        }
        if (!changed) break;
        // Rebuild: apply b->a merges, drop degenerate triangles, dedupe.
        SurfaceMesh next;
        std::vector<bool> nextFlags;
        std::vector<int> remap(out.verts.size(), -1);
        std::unordered_set<std::uint64_t> seen;
        for (std::uint32_t ti = 0; ti < out.tris.size(); ++ti) {
            auto t = out.tris[ti];
            for (auto& v : t)
                if (mergeTo[v] >= 0) v = static_cast<std::uint32_t>(mergeTo[v]);
            if (t[0] == t[1] || t[1] == t[2] || t[2] == t[0]) continue; // degenerate
            std::array<std::uint32_t, 3> key = t;
            std::sort(key.begin(), key.end());
            const std::uint64_t kk = (static_cast<std::uint64_t>(key[0]) << 40) ^
                                     (static_cast<std::uint64_t>(key[1]) << 20) ^ key[2];
            if (!seen.insert(kk).second) continue; // duplicate
            std::array<std::uint32_t, 3> nt{};
            for (int i = 0; i < 3; ++i) {
                if (remap[t[i]] < 0) {
                    remap[t[i]] = static_cast<int>(next.verts.size());
                    next.verts.push_back(out.verts[t[i]]);
                }
                nt[i] = static_cast<std::uint32_t>(remap[t[i]]);
            }
            next.tris.push_back(nt);
            nextFlags.push_back(flatFlags[ti]);
        }
        out = std::move(next);
        flatFlags = std::move(nextFlags);
    }

    r.numFlatSurfs = numFlat;
    r.numStepSurfs = numStep;
    r.numFlatSurfsRemoved = flatRegions.size();
    r.numStepSurfsRemoved = stepRegions.size();
    r.ran = true;
    r.watertight = watertightReport(out).watertight;
    // A coarsening that broke the surface is rejected: keep the input and
    // report failure so best-stage retention discards this stage.
    if (!r.watertight) {
        r.ok = false;
        r.error = "stage broke watertightness";
        r.mesh = s;
        return r;
    }
    r.ok = true;
    r.mesh = std::move(out);
    return r;
}
} // namespace meshgen
