#include "meshgen/size_field.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <unordered_map>
#include <utility>

namespace meshgen {

SizeField::SizeField(const SurfaceMesh& s, const std::array<double, 3>& domMn,
          const std::array<double, 3>& domMx, const SizeFieldLimits& lim)
    : surf_(s), index_(surf_),
      hMin_(lim.hMin > 0.0 ? lim.hMin : 0.05), growth_(std::isfinite(lim.growth) ? lim.growth : 0.0),
      volumeGrowthRate_(std::isfinite(lim.volumeGrowthRate) && lim.volumeGrowthRate >= 1.0
                            ? lim.volumeGrowthRate
                            : 0.0),
      lfsScale_(lim.lfsScale > 0.0 ? lim.lfsScale : 0.0),
      // # Pts/circle (reference) maps to the max normal-angle change per edge:
      // theta = 360/N degrees. It overrides curvatureAngleDeg when > 0.
      curvatureAngle_(lim.curvaturePtsPerCircle > 1.0 && std::isfinite(lim.curvaturePtsPerCircle)
                          ? 360.0 / lim.curvaturePtsPerCircle
                          : (lim.curvatureAngleDeg > 0.0 && std::isfinite(lim.curvatureAngleDeg)
                                 ? lim.curvatureAngleDeg
                                 : 0.0)),
      maxPtsPerCircle_(lim.maxCurvaturePtsPerCircle > 1.0 &&
                               std::isfinite(lim.maxCurvaturePtsPerCircle)
                           ? lim.maxCurvaturePtsPerCircle
                           : 0.0),
      proxOn_(lim.proximityRefinement),
      proxN_(lim.proximityPointsInGap > 0.0 ? lim.proximityPointsInGap : 1.0),
      proxFloor_(lim.proximitySearchFloor > 0.0 ? lim.proximitySearchFloor : 0.0),
      proxCeil_(lim.proximitySearchCeiling > 0.0 ? lim.proximitySearchCeiling : 0.0),
      proxDir_(lim.proximitySearchDirection),
      maxChordal_(lim.maxChordalError > 0.0 && std::isfinite(lim.maxChordalError)
                      ? lim.maxChordalError : 0.0),
      gradationRate_(std::isfinite(lim.gradationRate) && lim.gradationRate > 1.0
                         ? lim.gradationRate : 0.0) {
    double hMax = lim.hMax;
    if (!(hMax > 0.0)) {
        const double dx = domMx[0] - domMn[0], dy = domMx[1] - domMn[1], dz = domMx[2] - domMn[2];
        hMax = 0.08 * std::sqrt(dx * dx + dy * dy + dz * dz);
    }
    hMax_ = std::max(hMax, hMin_);
    hFloor_ = (lim.hFloor > 0.0) ? std::min(lim.hFloor, hMin_) : hMin_;
    // Distance beyond which sizeAt saturates at hMax: capped queries
    // stop there instead of searching the whole surface.
    dCap_ = volumeGrowthRate_ > 1.0
                ? hMin_ * std::log(hMax_ / hMin_) / std::log(volumeGrowthRate_)
                : (volumeGrowthRate_ == 1.0
                       ? std::numeric_limits<double>::infinity()
                       : (growth_ > 0.0 ? hMin_ * (hMax_ / hMin_ - 1.0) / growth_
                                        : std::numeric_limits<double>::infinity()));
    // Local feature size per vertex: the gap to the nearest triangle
    // that does not touch the vertex. This is the quantity that matters
    // for a thin feature (the opposite sheet is close) and it ignores
    // needle-triangle short edges, which are meshing artifacts, not
    // geometry. Capped at hMax: a feature farther away than the largest
    // target size can never bind.
    lfs_.assign(surf_.verts.size(), std::numeric_limits<double>::infinity());
    if (lfsScale_ > 0.0) {
        std::vector<std::vector<std::uint32_t>> vertTris(surf_.verts.size());
        for (std::size_t ti = 0; ti < surf_.tris.size(); ++ti) {
            const auto& t = surf_.tris[ti];
            // Malformed triangle: HalfEdgeIndex and TriBvh skip these,
            // and indexing verts with them would be out of bounds.
            if (t[0] >= surf_.verts.size() || t[1] >= surf_.verts.size() ||
                t[2] >= surf_.verts.size())
                continue;
            for (const auto v : t) vertTris[v].push_back(static_cast<std::uint32_t>(ti));
        }
        for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
            auto& inc = vertTris[v];
            if (inc.empty()) continue;
            std::sort(inc.begin(), inc.end());
            inc.erase(std::unique(inc.begin(), inc.end()), inc.end());
            lfs_[v] = index_.closestNonIncident(surf_.verts[v], inc, hMax_);
        }
    }
    // Curvature-aware sizing: per-vertex kappa = min(edgeLen/dihedral) over
    // SMOOTH interior edges only (dihedral in (flatTol, featureTol)). Flat
    // edges (dihedral ~0, kappa 0 -> locally flat) and sharp feature edges
    // (dihedral >= featureTol, e.g. the 90-degree cylinder rim) are
    // excluded so real curvature is captured without false spikes across
    // rims. kappa == 0 -> curvLimit == inf (no curvature cap; pure base).
    const bool curvOn = (curvatureAngle_ > 0.0) || (maxChordal_ > 0.0);
    kappa_.assign(surf_.verts.size(), 0.0);
    curvLimit_.assign(surf_.verts.size(), std::numeric_limits<double>::infinity());
    if (curvOn && !surf_.tris.empty()) {
        constexpr double kPi = 3.14159265358979323846;
        // Local vector helpers (size_field.h has no remesh_detail aliases).
        using P3 = std::array<double, 3>;
        auto vsub = [](const P3& a, const P3& b) { return P3{a[0]-b[0], a[1]-b[1], a[2]-b[2]}; };
        auto vdot = [](const P3& a, const P3& b) { return a[0]*b[0]+a[1]*b[1]+a[2]*b[2]; };
        auto vcross = [](const P3& a, const P3& b) { return P3{a[1]*b[2]-a[2]*b[1], a[2]*b[0]-a[0]*b[2], a[0]*b[1]-a[1]*b[0]}; };
        auto vlen = [](const P3& a) { return std::sqrt(a[0]*a[0]+a[1]*a[1]+a[2]*a[2]); };
        // Sharp features excluded from curvature. 60 deg (not 40): on a
        // coarse STL a smooth curved surface can have facet dihedrals of
        // 30-45 deg, and treating those as creases would report a smooth
        // cylinder as flat. True rims (>60 deg, e.g. 90) are still excluded.
        const double featureTol = 89.0 * kPi / 180.0;
        // Edge -> incident triangles (O(E)); malformed tris skipped.
        // Hash map for the build (key -> index into a flat edge array), then
        // accumulate by iterating the flat array sequentially: the build stays
        // O(E) with one entry per edge, and the curvature pass is cache-friendly
        // (no unordered_map iteration order / per-edge vector nodes).
        struct EdgeRec {
            std::uint64_t key = 0;
            std::uint32_t t[2] = {0, 0};
            std::uint32_t count = 0;
        };
        std::unordered_map<std::uint64_t, std::size_t> e2tIndex;
        std::vector<EdgeRec> edges;
        e2tIndex.reserve(surf_.tris.size() * 2);
        edges.reserve(surf_.tris.size() * 2);
        for (std::uint32_t ti = 0; ti < surf_.tris.size(); ++ti) {
            const auto& t = surf_.tris[ti];
            if (t[0] >= surf_.verts.size() || t[1] >= surf_.verts.size() ||
                t[2] >= surf_.verts.size())
                continue;
            for (int e = 0; e < 3; ++e) {
                std::uint32_t a = t[e], b = t[(e + 1) % 3];
                if (a > b) std::swap(a, b);
                const std::uint64_t key = (static_cast<std::uint64_t>(a) << 32) | b;
                auto it = e2tIndex.find(key);
                if (it == e2tIndex.end()) {
                    e2tIndex.emplace(key, edges.size());
                    EdgeRec e{};
                    e.key = key;
                    e.t[0] = ti;
                    e.count = 1;
                    edges.push_back(e);
                } else {
                    EdgeRec& e = edges[it->second];
                    if (e.count < 2) e.t[e.count] = ti;
                    ++e.count;
                }
            }
        }
        const double thetaRad = curvatureAngle_ * kPi / 180.0;
        // Vertex normals (area-weighted, deterministic). Curvature estimate:
        // kappa_v = median over smooth interior edges of angle(nrm_v,nrm_u)/dist.
        std::vector<P3> nrm(surf_.verts.size(), P3{0.0, 0.0, 0.0});
        for (const auto& t : surf_.tris) {
            if (t[0] >= surf_.verts.size() || t[1] >= surf_.verts.size() ||
                t[2] >= surf_.verts.size())
                continue;
            const P3 crs = vcross(vsub(surf_.verts[t[1]], surf_.verts[t[0]]),
                                 vsub(surf_.verts[t[2]], surf_.verts[t[0]]));
            for (int e = 0; e < 3; ++e) {
                const auto v = static_cast<std::size_t>(t[e]);
                nrm[v][0] += crs[0]; nrm[v][1] += crs[1]; nrm[v][2] += crs[2];
            }
        }
        for (auto& n : nrm) {
            const double nl = std::sqrt(n[0]*n[0]+n[1]*n[1]+n[2]*n[2]);
            if (nl > 0.0) { n[0]/=nl; n[1]/=nl; n[2]/=nl; } else n = P3{0.0, 0.0, 0.0};
        }
        // Robust curvature: median of turn/L over the vertex's manifold
        // incident edges. No hard feature-vertex exclusion: on STL input a
        // dihedral cutoff cannot tell a faceted tessellation from a true
        // crease, and on a coarse cylinder every vertex touches a rim, which
        // zeroed curvature entirely. Edges sharper than featureTol are still
        // skipped by the per-edge check below, and the size floor bounds
        // crease-driven refinement.
        std::vector<std::vector<double>> kEdge(surf_.verts.size());
        for (const auto& e : edges) {
            if (e.count != 2) continue; // boundary/non-manifold
            const auto& t0 = surf_.tris[e.t[0]], t1 = surf_.tris[e.t[1]];
            const auto a0 = surf_.verts[t0[0]], b0 = surf_.verts[t0[1]], c0 = surf_.verts[t0[2]];
            const auto a1 = surf_.verts[t1[0]], b1 = surf_.verts[t1[1]], c1 = surf_.verts[t1[2]];
            const P3 n1 = vcross(vsub(b0, a0), vsub(c0, a0));
            const P3 n2 = vcross(vsub(b1, a1), vsub(c1, a1));
            const double l1 = vlen(n1), l2 = vlen(n2);
            if (l1 <= 0.0 || l2 <= 0.0) continue; // degenerate tri
            const double dih = std::acos(std::clamp(vdot(n1, n2) / (l1 * l2), -1.0, 1.0));
            if (!(dih < featureTol)) continue; // sharp feature edge (e.g. 90 rim)
            const std::uint32_t ia = static_cast<std::uint32_t>(e.key >> 32);
            const std::uint32_t ib = static_cast<std::uint32_t>(e.key & 0xffffffffu);
            const auto& va = surf_.verts[ia];
            const auto& vb = surf_.verts[ib];
            const double dx = vb[0]-va[0], dy = vb[1]-va[1], dz = vb[2]-va[2];
            const double L = std::sqrt(dx*dx+dy*dy+dz*dz);
            if (!(L > 0.0) || !std::isfinite(L)) continue; // zero-length edge
            const double turn = std::acos(std::clamp(
                vdot(nrm[ia], nrm[ib]), -1.0, 1.0));
            if (!(turn > 0.0)) continue;
            const double k = turn / L;
            if (!std::isfinite(k)) continue;
            kEdge[ia].push_back(k);
            kEdge[ib].push_back(k);
        }
        for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
            auto& ks = kEdge[v];
            if (ks.empty()) continue;
            const std::size_t mid = ks.size() / 2;
            std::nth_element(ks.begin(), ks.begin() + mid, ks.end());
            const double k = ks[mid];
            if (k > 0.0 && std::isfinite(k)) kappa_[v] = k;
        }
        for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
            const double kv = kappa_[v];
            if (!(kv > 0.0) || !std::isfinite(kv)) continue; // flat -> inf cap
            double lim = std::numeric_limits<double>::infinity();
            if (curvatureAngle_ > 0.0)
                lim = std::min(lim, thetaRad / kv); // h_angle
            if (maxChordal_ > 0.0)
                lim = std::min(lim, std::sqrt(8.0 * maxChordal_ / kv)); // h_chord
            // Max # Pts/circle: never refine below the size a circle
            // of Nmax points would imply (circumference 2*pi*r = 2*pi/k).
            if (maxPtsPerCircle_ > 1.0 && std::isfinite(lim))
                lim = std::max(lim, 2.0 * kPi / (kv * maxPtsPerCircle_));
            curvLimit_[v] = lim;
        }
    }
    if (lim.vertexBaseSizes.size() == surf_.verts.size()) {
        vbase_.assign(surf_.verts.size(), hMin_);
        for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
            const double b = lim.vertexBaseSizes[v];
            if (b > 0.0 && std::isfinite(b)) vbase_[v] = b;
        }
    }
    // Per-vertex surface size with curvature (floored to [hMin,hMax]) and a
    // deterministic neighbor-gradation pass (h_i <= g*h_j) when enabled.
    vsize_.assign(surf_.verts.size(), hMax_);
    for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
        if (!vbase_.empty() && vbase_[v] > hMin_) {
            // Explicit farfield base (e.g. union box shell): the curvature
            // estimator invents curvature at sharp box edges from averaged
            // vertex normals, which would drag the shell target down and
            // gradation would spread it across the faces. Honor the base.
            vsize_[v] = std::clamp(vbase_[v], hFloor_, hMax_);
            continue;
        }
        double limV = curvLimit_[v];
        if (!vbase_.empty()) limV = std::min(limV, vbase_[v]);
        vsize_[v] = std::isfinite(limV)
                        ? std::clamp(limV, hFloor_, hMax_)
                        : hMax_; // flat (infinite curvLimit) -> coarse hMax
    }
    if (gradationRate_ > 1.0 && !surf_.tris.empty())
        gradationPass(vsize_, gradationRate_, hFloor_, hMax_, surf_);
    // Proximity refinement (reference Surface Proximity Properties): target
    // size from the gap to the nearest non-incident sheet, gated by the
    // search floor/ceiling. The mesh-only engine measures unsigned
    // distance, so Inside/Outside/Both share one behavior.
    if (proxOn_ && !surf_.tris.empty()) {
        const double ceilCap = proxCeil_ > 0.0 ? proxCeil_ : hMax_;
        std::vector<std::vector<std::uint32_t>> vertTris(surf_.verts.size());
        for (std::size_t ti = 0; ti < surf_.tris.size(); ++ti) {
            const auto& t = surf_.tris[ti];
            if (t[0] >= surf_.verts.size() || t[1] >= surf_.verts.size() ||
                t[2] >= surf_.verts.size())
                continue;
            for (const auto v : t) vertTris[v].push_back(static_cast<std::uint32_t>(ti));
        }
        for (std::size_t v = 0; v < surf_.verts.size(); ++v) {
            auto& inc = vertTris[v];
            if (inc.empty()) continue;
            std::sort(inc.begin(), inc.end());
            inc.erase(std::unique(inc.begin(), inc.end()), inc.end());
            const double gap = index_.closestNonIncident(surf_.verts[v], inc, ceilCap);
            if (!std::isfinite(gap) || gap < proxFloor_ || gap > ceilCap) continue;
            const double hp = std::max(hFloor_, gap / proxN_);
            vsize_[v] = std::min(vsize_[v], hp);
        }
    }
}


double SizeField::gradedSizeAt(double distance) const {
    const double d = std::max(distance, 0.0);
    const double base =
        volumeGrowthRate_ > 0.0
            ? hMin_ * std::pow(volumeGrowthRate_, d / hMin_)
            : hMin_ * (1.0 + growth_ * d / hMin_);
    return std::clamp(base, hFloor_, hMax_);
}

double SizeField::sizeAt(const std::array<double, 3>& p) const {
    // The distance and the closest triangle come from one BVH walk; the
    // curvature cap and the LFS cap both need the triangle, and the old code
    // re-queried it (twice when both ran).
    const bool needTri =
        (curvatureAngle_ > 0.0 || maxChordal_ > 0.0 || gradationRate_ > 1.0 || proxOn_ ||
         lfsScale_ > 0.0 || !vbase_.empty()) &&
        !surf_.tris.empty();
    std::uint32_t tid = UINT32_MAX;
    const double d = needTri ? index_.distanceCappedWithTriangle(p, dCap_, &tid)
                             : index_.distanceCapped(p, dCap_);
    if (!std::isfinite(d)) return hMax_;
    const double base = gradedSizeAt(d);
    // Curvature/chordal cap: fold min(h_angle, h_chord) from the closest
    // triangle's vertices into the graded base (never below the hMin floor
    // via the clamp). Flat regions (curvLimit inf) leave the base untouched.
    double s = base;
    if (!vbase_.empty() && tid != UINT32_MAX) {
        // Union field: grow from the closest triangle's minimum per-vertex
        // base along the distance instead of the global hMin law.
        double bLoc = std::numeric_limits<double>::infinity();
        for (const auto v : surf_.tris[tid]) bLoc = std::min(bLoc, vbase_[v]);
        if (bLoc > 0.0 && bLoc < std::numeric_limits<double>::infinity()) {
            const double g = volumeGrowthRate_ > 0.0
                                 ? bLoc * std::pow(volumeGrowthRate_, d / bLoc)
                                 : bLoc * (1.0 + growth_ * d / bLoc);
            s = std::clamp(g, hFloor_, hMax_);
        }
    }
    if ((curvatureAngle_ > 0.0 || maxChordal_ > 0.0 || gradationRate_ > 1.0 || proxOn_) &&
        tid != UINT32_MAX) {
        double cl = std::numeric_limits<double>::infinity();
        for (const auto v : surf_.tris[tid]) cl = std::min(cl, vsize_[v]);
        if (std::isfinite(cl)) s = std::min(s, cl);
    }
    s = std::clamp(s, hFloor_, hMax_);
    if (lfsScale_ <= 0.0 || surf_.tris.empty()) return s;
    if (tid == UINT32_MAX) return s;
    const auto& t = surf_.tris[tid];
    const double vl = std::min({lfs_[static_cast<std::size_t>(t[0])],
                               lfs_[static_cast<std::size_t>(t[1])],
                               lfs_[static_cast<std::size_t>(t[2])]});
    if (!std::isfinite(vl)) return s;
    // The LFS cap is a thin-feature refinement: it must not shrink the
    // whole domain to the closest surface patch's mesh spacing (a densely
    // tessellated smooth surface has adjacent triangles closer than any
    // true feature). Apply it only within vl of the surface; far field
    // uses the graded base so dense inputs don't over-refine globally.
    if (d > vl) return s;
    const double local = vl * lfsScale_;
    // Backstop: never let the thin-feature cap push the target below a
    // fraction of hMin. Without it, a tiny local feature size (e.g. from a
    // coarse/sliver input patch, where vl is a sliver's short gap rather
    // than a true feature) drives splitPhase to subdivide down to micron
    // targets and emit near-degenerate triangles. Still allows genuine
    // thin-feature refinement down to 2x below hMin.
    return std::min(s, std::max(local, hFloor_ * 0.5));
}


double expectedTriangleCount(const SurfaceMesh& s, const SizeField& sizes) {
    double total = 0.0;
    const double kEquilateral = std::sqrt(3.0) / 4.0; // A(h) = kEquilateral * h^2
    for (const auto& t : s.tris) {
        if (t[0] >= s.verts.size() || t[1] >= s.verts.size() || t[2] >= s.verts.size())
            continue; // malformed triangle: no area, no estimate
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double area = 0.5 * std::sqrt((uy * vz - uz * vy) * (uy * vz - uz * vy) +
                                            (uz * vx - ux * vz) * (uz * vx - ux * vz) +
                                            (ux * vy - uy * vx) * (ux * vy - uy * vx));
        if (!(area > 0.0)) continue;
        const std::array<double, 3> centroid{(a[0] + b[0] + c[0]) / 3.0,
                                             (a[1] + b[1] + c[1]) / 3.0,
                                             (a[2] + b[2] + c[2]) / 3.0};
        const double h = sizes.sizeAt(centroid);
        if (!(h > 0.0) || !std::isfinite(h)) continue;
        total += area / (kEquilateral * h * h);
    }
    return total;
}


void SizeField::gradationPass(std::vector<double>& vsize, double g, double hMin, double hMax,
                          const SurfaceMesh& s) {
    std::vector<std::pair<std::uint32_t, std::uint32_t>> edges;
    edges.reserve(s.tris.size() * 3);
    for (const auto& t : s.tris)
        for (int e = 0; e < 3; ++e) {
            std::uint32_t a = t[e], b = t[(e + 1) % 3];
            if (a > b) std::swap(a, b);
            edges.emplace_back(a, b);
        }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    const int maxSweeps = 16;
    for (int sweep = 0; sweep < maxSweeps; ++sweep) {
        bool changed = false;
        for (const auto& e : edges) {
            double& hu = vsize[e.first];
            double& hv = vsize[e.second];
            const double lim = g;
            if (hu > lim * hv) { hu = std::max(hMin, lim * hv); changed = true; }
            if (hv > lim * hu) { hv = std::max(hMin, lim * hu); changed = true; }
            hu = std::clamp(hu, hMin, hMax);
            hv = std::clamp(hv, hMin, hMax);
        }
        if (!changed) break;
    }
}


} // namespace meshgen
