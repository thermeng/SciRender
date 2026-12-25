#include "meshgen/solid_normalization.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
bool normalizeShells(SurfaceMesh& s, const RepairLimits& limits,
                           NormalizationReport& report) {
    using namespace normalization_detail;
    report = NormalizationReport{};
    if (s.tris.empty()) {
        report.error = "empty surface";
        return false;
    }

    double bmin0 = std::numeric_limits<double>::infinity();
    double bmin1 = bmin0, bmin2 = bmin0;
    double bmax0 = -bmin0, bmax1 = -bmin0, bmax2 = -bmin0;
    for (const auto& v : s.verts) {
        for (int d = 0; d < 3; ++d) {
            const double x = v[d];
            if (d == 0) bmin0 = std::min(bmin0, x), bmax0 = std::max(bmax0, x);
            if (d == 1) bmin1 = std::min(bmin1, x), bmax1 = std::max(bmax1, x);
            if (d == 2) bmin2 = std::min(bmin2, x), bmax2 = std::max(bmax2, x);
        }
    }
    const double diag = std::sqrt((bmax0 - bmin0) * (bmax0 - bmin0) +
                                 (bmax1 - bmin1) * (bmax1 - bmin1) +
                                 (bmax2 - bmin2) * (bmax2 - bmin2));
    const double tol = (limits.weldRelTol > 0.0 ? limits.weldRelTol : 1e-6) * diag;

    // Edge -> incident triangles. A closed manifold shell has exactly two
    // triangles per edge; open/non-manifold edges mark the component invalid.
    std::unordered_map<EdgeKey, std::vector<int>> edgeTris;
    edgeTris.reserve(s.tris.size() * 3);
    for (std::size_t ti = 0; ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        for (int e = 0; e < 3; ++e) {
            const EdgeKey k = edgeKey(t[static_cast<std::size_t>(e)],
                                         t[static_cast<std::size_t>((e + 1) % 3)]);
            auto& v = edgeTris[k];
            if (std::find(v.begin(), v.end(), static_cast<int>(ti)) == v.end())
                v.push_back(static_cast<int>(ti));
        }
    }

    std::vector<char> seen(s.tris.size(), 0);
    std::vector<Comp> comps;
    comps.reserve(s.tris.size());
    std::vector<std::unordered_map<std::uint32_t, std::uint32_t>> remaps;
    for (std::size_t start = 0; start < s.tris.size(); ++start) {
        if (seen[start]) continue;
        Comp c;
        std::vector<std::size_t> stack{start};
        seen[start] = 1;
        while (!stack.empty()) {
            const std::size_t ti = stack.back();
            stack.pop_back();
            c.tris.push_back(static_cast<std::uint32_t>(ti));
            const auto& t = s.tris[ti];
            for (int e = 0; e < 3; ++e) {
                const auto it = edgeTris.find(edgeKey(
                    t[static_cast<std::size_t>(e)], t[static_cast<std::size_t>((e + 1) % 3)]));
                if (it == edgeTris.end()) continue;
                for (const int other : it->second) {
                    if (static_cast<std::size_t>(other) == ti || seen[static_cast<std::size_t>(other)])
                        continue;
                    seen[static_cast<std::size_t>(other)] = 1;
                    stack.push_back(static_cast<std::size_t>(other));
                }
            }
        }
        c.open = false;
        for (const auto ti : c.tris) {
            const auto& t = s.tris[ti];
            for (int e = 0; e < 3; ++e) {
                const auto it = edgeTris.find(edgeKey(
                    t[static_cast<std::size_t>(e)], t[static_cast<std::size_t>((e + 1) % 3)]));
                if (it == edgeTris.end() || it->second.size() != 2) {
                    c.open = true;
                    break;
                }
            }
            if (c.open) break;
        }
        // Unique vertices and proximity samples (verts, edge midpoints,
        // triangle centroids). Samples are used only for parent/sibling checks.
        std::unordered_map<std::uint32_t, std::uint32_t> remap;
        remap.reserve(c.tris.size() * 3);
        for (const auto ti : c.tris)
            for (int k = 0; k < 3; ++k) {
                const auto v = s.tris[ti][static_cast<std::size_t>(k)];
                if (remap.find(v) == remap.end()) {
                    const auto id = static_cast<std::uint32_t>(c.verts.size());
                    remap[v] = id;
                    c.verts.push_back(s.verts[v]);
                }
            }
        c.samples.reserve(c.verts.size() + 4 * c.tris.size());
        for (const auto& v : c.verts) c.samples.push_back(v);
        for (const auto ti : c.tris) {
            const auto& t = s.tris[ti];
            for (int e = 0; e < 3; ++e) {
                const auto& a = s.verts[t[static_cast<std::size_t>(e)]];
                const auto& b = s.verts[t[static_cast<std::size_t>((e + 1) % 3)]];
                c.samples.push_back({(a[0] + b[0]) * 0.5, (a[1] + b[1]) * 0.5,
                                     (a[2] + b[2]) * 0.5});
            }
            c.samples.push_back(centroid(s, ti));
        }
        remaps.push_back(remap);
        comps.push_back(std::move(c));
    }
    report.shells = comps.size();
    if (comps.empty()) {
        report.error = "no shells";
        return false;
    }

    // Local orientation BFS per closed component: shared edges must wind
    // in opposite directions. Open components are left untouched.
    for (auto& c : comps) {
        if (c.open) {
            ++report.openComponents;
            continue;
        }
        std::unordered_map<std::uint32_t, int> pos;
        pos.reserve(c.tris.size());
        for (std::size_t i = 0; i < c.tris.size(); ++i) pos[c.tris[i]] = static_cast<int>(i);
        std::vector<char> done(c.tris.size(), 0);
        std::vector<int> queue{0};
        done[0] = 1;
        while (!queue.empty()) {
            const int ci = queue.back();
            queue.pop_back();
            const auto& t = s.tris[c.tris[static_cast<std::size_t>(ci)]];
            for (int e = 0; e < 3; ++e) {
                const auto it = edgeTris.find(edgeKey(
                    t[static_cast<std::size_t>(e)], t[static_cast<std::size_t>((e + 1) % 3)]));
                if (it == edgeTris.end()) continue;
                for (const int other : it->second) {
                    if (other == c.tris[static_cast<std::size_t>(ci)]) continue;
                    const auto oit = pos.find(static_cast<std::uint32_t>(other));
                    if (oit == pos.end()) continue;
                    const int oi = oit->second;
                    if (done[static_cast<std::size_t>(oi)]) continue;
                    const auto& ot = s.tris[static_cast<std::uint32_t>(other)];
                    bool sameDir = false;
                    for (int e2 = 0; e2 < 3; ++e2)
                        if (ot[e2] == t[e] && ot[(e2 + 1) % 3] == t[(e + 1) % 3]) {
                            sameDir = true;
                            break;
                        }
                    if (sameDir) {
                        std::reverse(s.tris[static_cast<std::uint32_t>(other)].begin(),
                                     s.tris[static_cast<std::uint32_t>(other)].end());
                        ++report.localFlipped;
                    }
                    done[static_cast<std::size_t>(oi)] = 1;
                    queue.push_back(oi);
                }
            }
        }
        c.signedVolume = signedVolume(s, c.tris);
        if (!(c.signedVolume != 0.0) || !std::isfinite(c.signedVolume)) {
            report.error = "degenerate/near-zero shell volume";
            return false;
        }
        // Interior point: largest-area triangle, offset along the normal
        // opposite the winding for outward orientation, with it for inward.
        std::uint32_t bestTri = c.tris[0];
        double bestArea = -1.0;
        std::array<double, 3> bestN{0.0, 0.0, 0.0};
        for (const auto ti : c.tris) {
            std::array<double, 3> n;
            double area = 0.0;
            triNormalArea(s, ti, n, area);
            if (area > bestArea) {
                bestArea = area;
                bestTri = ti;
                bestN = n;
            }
        }
        const auto cen = centroid(s, bestTri);
        const double eps = 1e-9 * diag;
        for (int d = 0; d < 3; ++d)
            c.interiorPoint[d] = cen[d] + (c.signedVolume > 0.0 ? -1.0 : 1.0) * bestN[d] * eps;
    }

    // Per-shell BVH classifiers for containment/proximity queries.
    std::vector<SurfaceMesh> compSurfs;
    std::vector<std::unique_ptr<SurfaceClassifier>> classifiers;
    compSurfs.reserve(comps.size());
    classifiers.reserve(comps.size());
    for (std::size_t i = 0; i < comps.size(); ++i) {
        const auto& c = comps[i];
        if (c.open) {
            compSurfs.emplace_back();
            classifiers.push_back(nullptr);
            continue;
        }
        SurfaceMesh cs;
        cs.verts = c.verts;
        auto& remap = remaps[i];
        for (const auto ti : c.tris) {
            const auto& t = s.tris[ti];
            cs.tris.push_back({remap[t[0]], remap[t[1]], remap[t[2]]});
        }
        compSurfs.push_back(std::move(cs));
        classifiers.push_back(std::make_unique<SurfaceClassifier>(compSurfs.back()));
    }

    // Containment: each closed component's interior point is tested against
    // every other shell; the smallest containing shell is the immediate
    // parent. This handles disjoint solids, cavities, and nested solids.
    std::vector<std::size_t> parent(comps.size(), std::numeric_limits<std::size_t>::max());
    for (std::size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].open) continue;
        std::size_t best = std::numeric_limits<std::size_t>::max();
        double bestVol = std::numeric_limits<double>::infinity();
        for (std::size_t j = 0; j < comps.size(); ++j) {
            if (i == j || comps[j].open) continue;
            if (classifiers[j]->inside(comps[i].interiorPoint)) {
                const double vol = std::abs(comps[j].signedVolume);
                if (vol < bestVol) {
                    bestVol = vol;
                    best = j;
                }
            }
        }
        parent[i] = best;
    }

    // Depths from the containment tree; a cycle means mutual containment
    // (overlap) and is refused.
    std::vector<int> depth(comps.size(), -1);
    for (std::size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].open) continue;
        if (depth[i] >= 0) continue;
        std::vector<std::size_t> path;
        std::size_t cur = i;
        while (cur != std::numeric_limits<std::size_t>::max() && depth[cur] < 0) {
            if (std::find(path.begin(), path.end(), cur) != path.end()) {
                report.error = "solid containment cycle (touching/overlap?)";
                return false;
            }
            path.push_back(cur);
            cur = parent[cur];
        }
        const int base = (cur == std::numeric_limits<std::size_t>::max()) ? 0 : depth[cur];
        const int shift = (cur == std::numeric_limits<std::size_t>::max()) ? 1 : 0;
        for (std::size_t k = 0; k < path.size(); ++k)
            depth[path[k]] = base + static_cast<int>(path.size() - k) - shift;
    }

    // Orient each closed shell: even depth = solid material inside (normals
    // outward, positive signed volume), odd depth = cavity (normals inward,
    // negative signed volume). Flip whole shells as needed.
    for (std::size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].open) continue;
        const bool wantPositive = (depth[i] % 2 == 0);
        if ((wantPositive && comps[i].signedVolume < 0.0) ||
            (!wantPositive && comps[i].signedVolume > 0.0)) {
            for (const auto ti : comps[i].tris)
                std::reverse(s.tris[ti].begin(), s.tris[ti].end());
            comps[i].signedVolume = -comps[i].signedVolume;
            ++report.componentsFlipped;
        }
        if (depth[i] % 2 == 1) ++report.cavities;
        else if (depth[i] > 0) ++report.nestedSolids;
    }

    double material = 0.0;
    double signedSum = 0.0;
    for (std::size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].open) continue;
        const double sign = (depth[i] % 2 == 0) ? 1.0 : -1.0;
        material += sign * std::abs(comps[i].signedVolume);
        signedSum += comps[i].signedVolume;
    }
    report.materialVolume = material;
    report.signedVolumeSum = signedSum;
    if (std::abs(material - signedSum) > 1e-9 * std::max({1.0, material})) {
        report.error = "normalization volume mismatch: material " + std::to_string(material) +
                       " vs signed " + std::to_string(signedSum);
        return false;
    }

    // Parent/sibling proximity: a child must be strictly inside its parent
    // and away from its surface; siblings must not contain/intersect/come
    // within tol. Queries are BVH-based over samples, not all triangle pairs.
    auto nearOrInside = [&](const Comp& a, std::size_t j) {
        const auto& cb = *classifiers[j];
        for (const auto& p : a.samples)
            if (cb.inside(p) || cb.distanceCapped(p, tol) <= tol) return true;
        return false;
    };
    for (std::size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].open) continue;
        if (parent[i] != std::numeric_limits<std::size_t>::max()) {
            const auto& cb = *classifiers[parent[i]];
            for (const auto& p : comps[i].samples) {
                if (!cb.inside(p)) {
                    report.error = "nested component is not contained in its parent";
                    return false;
                }
                if (cb.distanceCapped(p, tol) <= tol) {
                    report.error = "nested component touches its parent shell; merge/repair in CAD";
                    return false;
                }
            }
        }
        for (std::size_t j = 0; j < comps.size(); ++j) {
            if (i == j || comps[j].open) continue;
            if (parent[j] != parent[i]) continue;
            if (nearOrInside(comps[i], j) || nearOrInside(comps[j], i)) {
                report.error = "solids touch or overlap; merge/repair in CAD";
                return false;
            }
        }
    }

    if (report.openComponents > 0) {
        report.ok = false;
        report.error = "open/non-manifold component(s) present; watertight/manifold input required";
        return false;
    }
    report.ok = true;
    return true;
}
} // namespace meshgen

namespace meshgen {
namespace normalization_detail {
void triNormalArea(const SurfaceMesh& s, std::uint32_t ti,
                         std::array<double, 3>& n, double& area) {
    const auto& t = s.tris[ti];
    n = geom::triNormal(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
    area = 0.5 * geom::len3(n);
}
} // namespace normalization_detail
} // namespace meshgen
