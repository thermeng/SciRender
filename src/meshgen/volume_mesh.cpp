#include "meshgen/volume_mesh.h"

#include "meshgen/classify3d.h"
#include "meshgen/surface_halfedge.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <optional>
#include <unordered_map>

namespace meshgen {

std::array<std::string, 6> resolveBoxPatchNames(
    const std::array<std::string, 6>& requested) {
    std::array<std::string, 6> out;
    for (std::size_t i = 0; i < 6; ++i) {
        std::string name = requested[i];
        const auto b = name.find_first_not_of(" \t\r\n");
        const auto e = name.find_last_not_of(" \t\r\n");
        if (b == std::string::npos) name.clear();
        else name = name.substr(b, e - b + 1);
        if (name.empty()) name = "surface_" + std::to_string(i + 1);
        out[i] = name;
    }
    for (std::size_t i = 0; i < 6; ++i) {
        if (out[i] == "wall" || out[i] == "stray") out[i] += "_box";
        for (std::size_t j = 0; j < i; ++j) {
            if (out[j] != out[i]) continue;
            const std::string base = out[i];
            int suffix = 2;
            std::string candidate;
            do {
                candidate = base + "_" + std::to_string(suffix++);
            } while (candidate == "wall" || candidate == "stray" ||
                     [&] {
                         for (std::size_t k = 0; k < i; ++k)
                             if (out[k] == candidate) return true;
                         return false;
                     }());
            out[i] = candidate;
            break;
        }
    }
    return out;
}

namespace {

using Pt = std::array<double, 3>;
using Loop = std::vector<std::size_t>;

constexpr int kQuantBits = 20;
constexpr std::uint32_t kCoordLimit = 1u << kQuantBits;

std::uint64_t vertexKey(std::uint32_t x, std::uint32_t y, std::uint32_t z) {
    return (static_cast<std::uint64_t>(x) << 40) |
           (static_cast<std::uint64_t>(y) << 20) | static_cast<std::uint64_t>(z);
}

// Corner offsets (i,j,k) of one leaf face in cyclic order.
std::array<std::array<std::uint32_t, 3>, 4> faceCorners(int axis, int side) {
    const int a1 = (axis + 1) % 3;
    const int a2 = (axis + 2) % 3;
    constexpr int us[4] = {0, 1, 1, 0};
    constexpr int vs[4] = {0, 0, 1, 1};
    std::array<std::array<std::uint32_t, 3>, 4> out{};
    for (int i = 0; i < 4; ++i) {
        std::array<std::uint32_t, 3> p{};
        p[static_cast<std::size_t>(axis)] = static_cast<std::uint32_t>(side);
        p[static_cast<std::size_t>(a1)] = static_cast<std::uint32_t>(us[i]);
        p[static_cast<std::size_t>(a2)] = static_cast<std::uint32_t>(vs[i]);
        out[static_cast<std::size_t>(i)] = p;
    }
    return out;
}

struct Plane {
    Pt n{};        // unit normal, pointing out of the solid (into the fluid)
    double d = 0.0; // dot(n, p) == d on the plane
};

double planeDist(const Plane& p, const Pt& x) {
    return p.n[0] * x[0] + p.n[1] * x[1] + p.n[2] * x[2] - p.d;
}

// Keeps the part of a polygon with planeDist >= 0.
std::vector<Pt> clipPositive(const std::vector<Pt>& poly, const Plane& pl, double eps) {
    std::vector<Pt> out;
    const std::size_t n = poly.size();
    for (std::size_t i = 0; i < n; ++i) {
        const Pt& a = poly[i];
        const Pt& b = poly[(i + 1) % n];
        const double da = planeDist(pl, a);
        const double db = planeDist(pl, b);
        if (da >= -eps) out.push_back(a);
        if ((da > eps && db < -eps) || (da < -eps && db > eps)) {
            const double t = da / (da - db);
            out.push_back({a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]),
                           a[2] + t * (b[2] - a[2])});
        }
    }
    return out.size() >= 3 ? out : std::vector<Pt>{};
}

// Splits a polygon by a plane, appending both sides (one side when the
// polygon lies wholly on it).
void splitPoly(const std::vector<Pt>& poly, const Plane& pl, double eps,
               std::vector<std::vector<Pt>>& out) {
    bool straddles = false;
    for (const auto& p : poly) {
        if (planeDist(pl, p) > eps) straddles = true;
    }
    bool below = false;
    for (const auto& p : poly) {
        if (planeDist(pl, p) < -eps) below = true;
    }
    if (!straddles || !below) {
        out.push_back(poly);
        return;
    }
    if (auto pos = clipPositive(poly, pl, eps); !pos.empty()) out.push_back(std::move(pos));
    if (auto neg = clipPositive(poly, Plane{{-pl.n[0], -pl.n[1], -pl.n[2]}, -pl.d}, eps); !neg.empty())
        out.push_back(std::move(neg));
}

Pt polygonCentroid(const std::vector<Pt>& poly) {
    Pt c{0.0, 0.0, 0.0};
    for (const auto& p : poly)
        for (int d = 0; d < 3; ++d) c[static_cast<std::size_t>(d)] += p[static_cast<std::size_t>(d)];
    for (double& x : c) x /= static_cast<double>(poly.size());
    return c;
}

// Global vertex table. Lattice points and arbitrary cut points share one map
// keyed on a 1/64-cell quantisation, so a point computed from either side of a
// shared face resolves to the same id.
struct VertexTable {
    const Octree* tree = nullptr;
    int maxLevel = 0;
    std::unordered_map<std::uint64_t, std::uint32_t> ids;
    std::vector<Pt> verts;
    std::vector<std::array<std::int32_t, 3>> coords;

    std::uint32_t atQuantized(std::int64_t x, std::int64_t y, std::int64_t z) {
        auto clamp = [](std::int64_t v) -> std::uint32_t {
            if (v < 0) return 0;
            if (v >= static_cast<std::int64_t>(kCoordLimit)) return kCoordLimit - 1;
            return static_cast<std::uint32_t>(v);
        };
        const std::uint64_t k = vertexKey(clamp(x), clamp(y), clamp(z));
        const auto it = ids.find(k);
        if (it != ids.end()) return it->second;
        const auto id = static_cast<std::uint32_t>(verts.size());
        const double n = static_cast<double>(std::uint32_t{1} << (maxLevel + 6));
        const auto& mn = tree->box().mn;
        const auto ext = tree->box().extent();
        coords.push_back({static_cast<std::int32_t>(x), static_cast<std::int32_t>(y),
                           static_cast<std::int32_t>(z)});
        verts.push_back({mn[0] + ext[0] * static_cast<double>(x) / n,
                         mn[1] + ext[1] * static_cast<double>(y) / n,
                         mn[2] + ext[2] * static_cast<double>(z) / n});
        ids.emplace(k, id);
        return id;
    }
    // Lattice point at `shift` levels below maxLevel.
    std::uint32_t atLattice(std::uint32_t x, std::uint32_t y, std::uint32_t z, int shift) {
        const std::int64_t s = std::int64_t{1} << shift;
        return atQuantized(static_cast<std::int64_t>(x) * s * 64,
                           static_cast<std::int64_t>(y) * s * 64,
                           static_cast<std::int64_t>(z) * s * 64);
    }
    std::uint32_t atPoint(const Pt& p) {
        const auto ext = tree->box().extent();
        const auto& mn = tree->box().mn;
        const double n = static_cast<double>(std::uint32_t{1} << (maxLevel + 6));
        std::int64_t c[3];
        for (int d = 0; d < 3; ++d) {
            const double scale = ext[static_cast<std::size_t>(d)] > 0.0
                                     ? n / ext[static_cast<std::size_t>(d)]
                                     : 0.0;
            c[d] = static_cast<std::int64_t>(
                std::llround((p[static_cast<std::size_t>(d)] - mn[static_cast<std::size_t>(d)]) * scale));
        }
        return atQuantized(c[0], c[1], c[2]);
    }
    const Pt& pos(std::uint32_t id) const { return verts[id]; }
    // Exact midpoint of two table entries (integer average of the stored
    // quantized coordinates, so shared midpoints agree bit for bit).
    std::uint32_t mid(std::uint32_t a, std::uint32_t b) {
        return atQuantized((coords[a][0] + coords[b][0]) / 2,
                           (coords[a][1] + coords[b][1]) / 2,
                           (coords[a][2] + coords[b][2]) / 2);
    }
};

} // namespace

fvm::Mesh<3> generateVolumeMesh(const SurfaceMesh& surf, const std::array<double, 3>& boxMn,
                               const std::array<double, 3>& boxMx,
                               const VolumeMeshSettings& settings, VolumeMeshReport& report) {
    report = VolumeMeshReport{};
    auto fail = [&](const std::string& msg) {
        report.error = msg;
        return fvm::Mesh<3>{};
    };
    for (int d = 0; d < 3; ++d)
        if (!(boxMx[static_cast<std::size_t>(d)] > boxMn[static_cast<std::size_t>(d)]))
            return fail("volume mesh: empty background box");
    if (!settings.sizeField && !(settings.hMin > 0.0))
        return fail("volume mesh: hMin must be > 0");

    const OctreeBox box{boxMn, boxMx};
    const auto extent = box.extent();
    const double maxExtent = std::max({extent[0], extent[1], extent[2]});
    // Finest level: from hMin, or from the shared field's floor when one is
    // supplied (the field never returns a size below its floor).
    const double finest =
        settings.sizeField ? std::max(settings.sizeField->hFloor(), 1e-12) : settings.hMin;
    int maxLevel = static_cast<int>(std::ceil(std::log2(maxExtent / finest)));
    maxLevel = std::clamp(maxLevel, 0, 14);
    Octree tree(box, maxLevel);
    const double coarsest = settings.sizeField
                                ? std::min(settings.sizeField->hMax(),
                                           settings.hMax > 0.0 ? settings.hMax : maxExtent)
                                : settings.hMax;
    if (coarsest > 0.0 && coarsest < maxExtent) {
        const int baseLevel = std::clamp(
            static_cast<int>(std::ceil(std::log2(maxExtent / coarsest))), 0, maxLevel);
        tree.refineWhere([&](const Octree::Leaf& l) { return l.level < baseLevel; });
    }

    const TriIndex index(surf);
    const SurfaceClassifier classifier(surf);
    const auto insideBox = [&](const Pt& p) {
        for (int d = 0; d < 3; ++d)
            if (p[static_cast<std::size_t>(d)] < boxMn[static_cast<std::size_t>(d)] ||
                p[static_cast<std::size_t>(d)] > boxMx[static_cast<std::size_t>(d)])
                return false;
        return true;
    };
    if (!insideBox(settings.seed))
        return fail("volume mesh: locationInMesh is outside the background box");
    // The surface must lie inside the box too: the vertex table quantises
    // positions into the box lattice, so points beyond it would silently merge
    // with the box faces.
    {
        const double tol = 1e-9 * std::max(maxExtent, 1.0);
        for (const auto& p : surf.verts)
            for (int d = 0; d < 3; ++d)
                if (p[static_cast<std::size_t>(d)] < boxMn[static_cast<std::size_t>(d)] - tol ||
                    p[static_cast<std::size_t>(d)] > boxMx[static_cast<std::size_t>(d)] + tol)
                    return fail("volume mesh: surface is outside the background box");
    }
    if (!surf.tris.empty() && classifier.inside(settings.seed))
        return fail("volume mesh: locationInMesh is inside the surface "
                    "(internal flow is not supported)");

    // Refinement field: the maximum level demanded at a leaf by the surface
    // band, the feature band, the distance band and the arbitrary regions.
    const int levelMin =
        settings.levelSurfaceMin >= 0 ? std::min(settings.levelSurfaceMin, maxLevel) : maxLevel;
    const int levelMax =
        settings.levelSurfaceMax >= 0 ? std::min(settings.levelSurfaceMax, maxLevel) : levelMin;
    const int levelBand =
        settings.distanceBandLevel >= 0 ? std::min(settings.distanceBandLevel, maxLevel) : levelMin;
    std::optional<HalfEdgeIndex> featureIndex;
    if (levelMax > levelMin && !surf.tris.empty())
        featureIndex.emplace(surf, HalfEdgeLimits{settings.featureAngleDeg});
    const double band = settings.distanceBand;
    // A region must be refined whenever it touches the cell box, not only when
    // it contains the centre: a small region inside a coarse cell would never
    // trigger otherwise.
    auto regionTouches = [](const RefinementRegion& r, const Pt& mn, const Pt& mx,
                            const Pt& center, double halfDiag) {
        switch (r.shape) {
        case RefinementRegion::Shape::Box:
            return mn[0] <= r.b[0] && mx[0] >= r.a[0] && mn[1] <= r.b[1] && mx[1] >= r.a[1] &&
                   mn[2] <= r.b[2] && mx[2] >= r.a[2];
        case RefinementRegion::Shape::Sphere: {
            double d2 = 0.0;
            for (int d = 0; d < 3; ++d) {
                const double dd = std::max(
                    {mn[static_cast<std::size_t>(d)] - r.a[static_cast<std::size_t>(d)], 0.0,
                     r.a[static_cast<std::size_t>(d)] - mx[static_cast<std::size_t>(d)]});
                d2 += dd * dd;
            }
            return d2 <= r.radius * r.radius;
        }
        case RefinementRegion::Shape::Cylinder:
            // Conservative: distance from the cell centre to the axis minus
            // the cell half-diagonal.
            return std::sqrt(pointSegmentDistance2(center, r.a, r.b)) - halfDiag <= r.radius;
        }
        return false;
    };
    auto targetLevel = [&](const Octree::Leaf& l) {
        int target = 0;
        const auto mn = tree.cellMin(l);
        const auto mx = tree.cellMax(l);
        const auto center = tree.cellCenter(l);
        // Shared sizing: refine to the local size of the same field the
        // surface remesher used (Base Size, curvature, proximity, floor,
        // growth). The field's curvature cap is distance-independent, so it
        // is applied only in a band around the surface; beyond it the
        // background level (hMax) takes over and the 2:1 balance grades the
        // transition. A distance-proportional relaxation would override the
        // growth law entirely.
        if (settings.sizeField) {
            const double s = settings.sizeField->sizeAt(center);
            if (s > 0.0) {
                const double d = index.distanceCapped(center, maxExtent);
                const double base =
                    settings.sizeField->gradedSizeAt(std::isfinite(d) ? d : 0.0);
                // Hold the distance-independent curvature cap near the surface,
                // relax it with distance, but never coarser than the growth law
                // (otherwise the relaxation would override the growth rate).
                const double eff = std::isfinite(d)
                                       ? std::min(base, std::max(s, d - 2.0 * s))
                                       : base;
                const int lev = static_cast<int>(std::ceil(std::log2(maxExtent / eff)));
                target = std::max(target, std::clamp(lev, 0, maxLevel));
            }
        }
        std::vector<std::uint32_t> hits;
        for (const auto ti : index.candidates(mn, mx)) {
            const auto& t = surf.tris[ti];
            if (triBoxOverlap(surf.verts[t[0]], surf.verts[t[1]], surf.verts[t[2]], mn, mx))
                hits.push_back(ti);
        }
        if (!hits.empty()) {
            target = std::max(target, levelMin);
            if (featureIndex) {
                // Feature band: feature edges of the hit triangles near the cell.
                std::array<double, 3> halfDiag{(mx[0] - mn[0]) * 0.5, (mx[1] - mn[1]) * 0.5,
                                              (mx[2] - mn[2]) * 0.5};
                const double reach2 = halfDiag[0] * halfDiag[0] + halfDiag[1] * halfDiag[1] +
                                      halfDiag[2] * halfDiag[2];
                bool near = false;
                for (const auto ti : hits)
                    for (int e = 0; e < 3 && !near; ++e) {
                        const std::uint32_t u = surf.tris[ti][static_cast<std::size_t>(e)];
                        const std::uint32_t v = surf.tris[ti][static_cast<std::size_t>((e + 1) % 3)];
                        if (!featureIndex->isFeatureEdge(u, v)) continue;
                        if (pointSegmentDistance2(center, surf.verts[u], surf.verts[v]) <=
                            reach2 * (1.0 + 1e-12))
                            near = true;
                    }
                if (near) target = std::max(target, levelMax);
            }
        }
        if (band > 0.0) {
            const std::array<double, 3> eMn{mn[0] - band, mn[1] - band, mn[2] - band};
            const std::array<double, 3> eMx{mx[0] + band, mx[1] + band, mx[2] + band};
            for (const auto ti : index.candidates(eMn, eMx)) {
                const auto& t = surf.tris[ti];
                if (triBoxOverlap(surf.verts[t[0]], surf.verts[t[1]], surf.verts[t[2]], eMn, eMx)) {
                    target = std::max(target, levelBand);
                    break;
                }
            }
        }
        const double halfDiag =
            0.5 * std::sqrt((mx[0] - mn[0]) * (mx[0] - mn[0]) +
                            (mx[1] - mn[1]) * (mx[1] - mn[1]) +
                            (mx[2] - mn[2]) * (mx[2] - mn[2]));
        for (const auto& r : settings.regions)
            if (regionTouches(r, mn, mx, center, halfDiag))
                target = std::max(target, std::min(r.level, maxLevel));
        return target;
    };
    tree.refineWhere([&](const Octree::Leaf& l) { return l.level < targetLevel(l); });
    tree.balance();
    tree.widenTransitions(settings.transitionCells);
    const auto& leaves = tree.sortedLeaves();
    for (const auto& l : leaves) ++report.leavesByLevel[static_cast<std::size_t>(l.level)];

    // Classify and, for cut fluid cells, fit one local surface plane from the
    // triangles inside the cell (area-weighted). Clipping that plane keeps the
    // mesh conforming by construction: every shared face is split by the same
    // plane on both sides.
    std::vector<char> fluid(leaves.size(), 0);
    std::vector<char> hasPlane(leaves.size(), 0);
    std::vector<Plane> plane(leaves.size());
    for (std::size_t i = 0; i < leaves.size(); ++i) {
        const auto center = tree.cellCenter(leaves[i]);
        const auto mn = tree.cellMin(leaves[i]);
        const auto mx = tree.cellMax(leaves[i]);
        std::vector<std::uint32_t> hits;
        for (const auto ti : index.candidates(mn, mx)) {
            const auto& t = surf.tris[ti];
            if (triBoxOverlap(surf.verts[t[0]], surf.verts[t[1]], surf.verts[t[2]], mn, mx))
                hits.push_back(ti);
        }
        if (!hits.empty()) ++report.cutLeaves;
        const bool solid = classifier.inside(center);
        fluid[i] = solid ? 0 : 1;
        if (solid) ++report.solidLeaves;
        else ++report.fluidLeaves;
        if (hits.empty() || solid) continue;
        // Area-weighted plane over the triangle parts inside the box.
        Pt nSum{0.0, 0.0, 0.0};
        Pt cSum{0.0, 0.0, 0.0};
        double areaSum = 0.0;
        for (const auto ti : hits) {
            const auto& t = surf.tris[ti];
            std::vector<Pt> poly{surf.verts[t[0]], surf.verts[t[1]], surf.verts[t[2]]};
            for (int axis = 0; axis < 3 && !poly.empty(); ++axis) {
                const auto ax = static_cast<std::size_t>(axis);
                const Pt unit{axis == 0 ? 1.0 : 0.0, axis == 1 ? 1.0 : 0.0,
                              axis == 2 ? 1.0 : 0.0};
                // Keep the part inside the box: p >= mn and p <= mx.
                poly = clipPositive(poly, Plane{unit, mn[ax]}, 0.0);
                poly = clipPositive(
                    poly, Plane{{-unit[0], -unit[1], -unit[2]}, -mx[ax]}, 0.0);
            }
            if (poly.size() < 3) continue;
            Pt n{0.0, 0.0, 0.0};
            for (std::size_t k = 1; k + 1 < poly.size(); ++k) {
                const Pt u{poly[k][0] - poly[0][0], poly[k][1] - poly[0][1], poly[k][2] - poly[0][2]};
                const Pt w{poly[k + 1][0] - poly[0][0], poly[k + 1][1] - poly[0][1],
                           poly[k + 1][2] - poly[0][2]};
                n[0] += u[1] * w[2] - u[2] * w[1];
                n[1] += u[2] * w[0] - u[0] * w[2];
                n[2] += u[0] * w[1] - u[1] * w[0];
            }
            const double area = 0.5 * std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
            if (!(area > 0.0)) continue;
            const Pt cen = polygonCentroid(poly);
            for (int d = 0; d < 3; ++d) {
                nSum[static_cast<std::size_t>(d)] += n[static_cast<std::size_t>(d)] * 0.5;
                cSum[static_cast<std::size_t>(d)] += area * cen[static_cast<std::size_t>(d)];
            }
            areaSum += area;
        }
        const double nl = std::sqrt(nSum[0] * nSum[0] + nSum[1] * nSum[1] + nSum[2] * nSum[2]);
        if (!(areaSum > 0.0) || !(nl > 1e-12 * areaSum)) {
            ++report.cutCellsApproximated; // opposing sheets: keep the whole cell
            continue;
        }
        plane[i].n = {nSum[0] / nl, nSum[1] / nl, nSum[2] / nl};
        plane[i].d = plane[i].n[0] * (cSum[0] / areaSum) + plane[i].n[1] * (cSum[1] / areaSum) +
                     plane[i].n[2] * (cSum[2] / areaSum);
        hasPlane[i] = 1;
    }

    // Assembly.
    VertexTable vt{&tree, maxLevel};
    std::vector<std::vector<std::size_t>> cells;
    std::vector<std::vector<std::vector<std::size_t>>> cellFaces;
    const double eps = 1e-9 * maxExtent;

    // Boundary-layer schedule inside cut cells: the cap plane plus interface
    // planes at cumulative thicknesses. Each cut cell becomes stacked slabs
    // bounded by those planes, so the layers are part of the conforming mesh
    // instead of a separate block that would need stitching.
    std::vector<double> layerCum;
    {
        const int n = std::max(settings.layerCount, 0);
        if (n > 0 && settings.layerTotalThickness > 0.0 && settings.layerExpansion >= 1.0) {
            double series = 0.0;
            for (int k = 0; k < n; ++k) series += std::pow(settings.layerExpansion, k);
            const double t1 = settings.layerTotalThickness / series;
            double acc = 0.0;
            for (int k = 0; k < n; ++k) {
                acc += t1 * std::pow(settings.layerExpansion, k);
                layerCum.push_back(acc);
            }
        }
    }
    // Per cut cell: only the interfaces that leave a usable slab on both
    // sides. A thin slab next to an interface would be a high-aspect-ratio
    // cell, so it is merged into its neighbour instead. Interface loops are
    // internal to one cell, so this decision is cell-local and safe.
    std::vector<std::vector<double>> leafCuts(leaves.size());
    if (!layerCum.empty()) {
        for (std::size_t i = 0; i < leaves.size(); ++i) {
            if (!hasPlane[i]) continue;
            const auto mn = tree.cellMin(leaves[i]);
            const auto mx = tree.cellMax(leaves[i]);
            double maxDist = 0.0;
            for (int c = 0; c < 8; ++c) {
                const Pt p{(c & 1) ? mx[0] : mn[0], (c & 2) ? mx[1] : mn[1],
                           (c & 4) ? mx[2] : mn[2]};
                maxDist = std::max(maxDist, planeDist(plane[i], p));
            }
            const double minSlab = 0.15 * maxDist;
            for (const double o : layerCum)
                if (o > minSlab && o < maxDist - minSlab) leafCuts[i].push_back(o);
        }
    }

    for (std::size_t li = 0; li < leaves.size(); ++li) {
        if (!fluid[li]) continue;
        const Octree::Leaf& l = leaves[li];
        const std::uint32_t coord[3] = {l.x, l.y, l.z};
        const int span = 1 << l.level;
        const int shift = maxLevel - l.level;
        std::vector<std::vector<Loop>> sliceFaces(
            static_cast<std::size_t>(hasPlane[li] ? leafCuts[li].size() + 1 : 1));
        std::vector<std::vector<std::size_t>> sliceVerts(sliceFaces.size());
        // Plane sections per plane: [0] is the cap, [j] the j-th interface.
        std::vector<std::vector<std::pair<std::uint32_t, std::uint32_t>>> planeSegs(
            sliceFaces.size());
        auto addLoopIds = [&](std::size_t slice, const Loop& loop) {
            if (loop.size() < 3 || slice >= sliceFaces.size()) return;
            sliceFaces[slice].push_back(loop);
            auto& vs = sliceVerts[slice];
            vs.insert(vs.end(), loop.begin(), loop.end());
        };
        auto addLoop = [&](std::size_t slice, const std::vector<Pt>& poly) {
            if (poly.size() < 3) return;
            Loop loop;
            loop.reserve(poly.size());
            for (const auto& p : poly) loop.push_back(vt.atPoint(p));
            addLoopIds(slice, loop);
        };
        // Closes plane-section segments into one loop; empty when the chain
        // does not close.
        auto chainLoop = [](std::vector<std::pair<std::uint32_t, std::uint32_t>> segs) {
            Loop loop;
            if (segs.empty()) return loop;
            std::vector<char> used(segs.size(), 0);
            loop.push_back(segs[0].first);
            loop.push_back(segs[0].second);
            used[0] = 1;
            for (;;) {
                bool extended = false;
                for (std::size_t si = 0; si < segs.size(); ++si) {
                    if (used[si]) continue;
                    if (segs[si].first == loop.back()) loop.push_back(segs[si].second);
                    else if (segs[si].second == loop.back()) loop.push_back(segs[si].first);
                    else if (segs[si].first == loop.front()) loop.insert(loop.begin(), segs[si].second);
                    else if (segs[si].second == loop.front()) loop.insert(loop.begin(), segs[si].first);
                    else continue;
                    used[si] = 1;
                    extended = true;
                    break;
                }
                if (!extended) break;
                if (loop.front() == loop.back() && loop.size() > 3) break;
            }
            if (loop.size() >= 4 && loop.front() == loop.back()) loop.pop_back();
            else loop.clear();
            return loop;
        };
        // Splits one quad by this cell's plane and the neighbour's, keeps the
        // pieces on this cell's fluid side, and records the plane's section
        // through the quad for the cap loop.
        auto emitQuad = [&](const std::array<std::uint32_t, 4>& quadIds,
                            std::uint32_t otherSlot, bool otherFluid) {
            // Canonical plane order: by cell slot, cap first, then offsets.
            std::vector<std::pair<std::uint32_t, std::pair<Plane, char>>> entries;
            auto collect = [&](std::uint32_t slot) {
                if (!hasPlane[slot]) return;
                entries.push_back({slot, {plane[slot], 1}});
                for (const double o : leafCuts[slot])
                    entries.push_back({slot, {Plane{plane[slot].n, plane[slot].d + o}, 0}});
            };
            collect(static_cast<std::uint32_t>(li));
            if (otherFluid && otherSlot != static_cast<std::uint32_t>(li)) collect(otherSlot);
            std::stable_sort(entries.begin(), entries.end(),
                             [](const auto& a, const auto& b) { return a.first < b.first; });
            std::vector<Pt> quad;
            for (const auto id : quadIds) quad.push_back(vt.pos(id));
            std::vector<std::vector<Pt>> pieces{quad};
            for (const auto& e : entries) {
                std::vector<std::vector<Pt>> next;
                for (const auto& p : pieces) splitPoly(p, e.second.first, eps, next);
                pieces = std::move(next);
            }
            for (const auto& piece : pieces) {
                if (piece.size() < 3) continue;
                const Pt cen = polygonCentroid(piece);
                // Only the cap plane constrains this cell; the interface planes
                // just partition the slabs.
                bool keep = true;
                for (const auto& e : entries)
                    if (e.first == li && e.second.second && planeDist(e.second.first, cen) < -eps)
                        keep = false;
                if (!keep) continue;
                std::size_t slice = 0;
                if (hasPlane[li]) {
                    const double dd = planeDist(plane[li], cen);
                    for (std::size_t j = 0; j < leafCuts[li].size(); ++j)
                        if (dd >= leafCuts[li][j] - eps) slice = j + 1;
                }
                addLoop(slice, piece);
            }
            if (hasPlane[li]) {
                // Sections of this cell's planes through the quad.
                auto record = [&](const Plane& pl, std::size_t planeIdx) {
                    std::vector<Pt> onPlane;
                    for (std::size_t k = 0; k < quad.size(); ++k) {
                        const Pt& p0 = quad[k];
                        const Pt& p1 = quad[(k + 1) % quad.size()];
                        const double d0 = planeDist(pl, p0);
                        const double d1 = planeDist(pl, p1);
                        if ((d0 > eps && d1 < -eps) || (d0 < -eps && d1 > eps)) {
                            const double t = d0 / (d0 - d1);
                            onPlane.push_back({p0[0] + t * (p1[0] - p0[0]),
                                               p0[1] + t * (p1[1] - p0[1]),
                                               p0[2] + t * (p1[2] - p0[2])});
                        } else if (std::abs(d0) <= eps) {
                            onPlane.push_back(p0);
                        }
                    }
                    if (onPlane.size() < 2) return;
                    // Keep the two farthest points: the plane's chord through
                    // the quad (vertex-on-plane hits can add extras).
                    std::size_t bi = 0, bj = 1;
                    double best = -1.0;
                    for (std::size_t i = 0; i < onPlane.size(); ++i)
                        for (std::size_t j = i + 1; j < onPlane.size(); ++j) {
                            const double dx = onPlane[i][0] - onPlane[j][0];
                            const double dy = onPlane[i][1] - onPlane[j][1];
                            const double dz = onPlane[i][2] - onPlane[j][2];
                            const double d2 = dx * dx + dy * dy + dz * dz;
                            if (d2 > best) {
                                best = d2;
                                bi = i;
                                bj = j;
                            }
                        }
                    planeSegs[planeIdx].emplace_back(vt.atPoint(onPlane[bi]),
                                                    vt.atPoint(onPlane[bj]));
                };
                record(plane[li], 0);
                for (std::size_t j = 0; j < leafCuts[li].size(); ++j)
                    record(Plane{plane[li].n, plane[li].d + leafCuts[li][j]}, j + 1);
            }
        };

        for (int axis = 0; axis < 3; ++axis) {
            for (int side = 0; side < 2; ++side) {
                const int nc = static_cast<int>(coord[static_cast<std::size_t>(axis)]) +
                               (side == 1 ? 1 : -1);
                enum class Kind { Box, Same, Finer, Coarser } kind = Kind::Box;
                std::uint32_t otherSlot = 0;
                bool neighborFluid = false;
                if (nc >= 0 && nc < span) {
                    std::uint32_t n[3] = {l.x, l.y, l.z};
                    n[static_cast<std::size_t>(axis)] = static_cast<std::uint32_t>(nc);
                    if (const Octree::Leaf* nb = tree.find(n[0], n[1], n[2], l.level)) {
                        kind = Kind::Same;
                        otherSlot = static_cast<std::uint32_t>(nb - leaves.data());
                        neighborFluid = fluid[otherSlot] != 0;
                    } else {
                        std::uint32_t c1[3] = {2 * n[0], 2 * n[1], 2 * n[2]};
                        if (const Octree::Leaf* fine = tree.find(c1[0], c1[1], c1[2], l.level + 1)) {
                            kind = Kind::Finer;
                            otherSlot = static_cast<std::uint32_t>(fine - leaves.data());
                            neighborFluid = fluid[otherSlot] != 0;
                        } else {
                            kind = Kind::Coarser;
                            if (l.level > 0) {
                                if (const Octree::Leaf* coarse =
                                        tree.find(n[0] / 2, n[1] / 2, n[2] / 2, l.level - 1)) {
                                    otherSlot = static_cast<std::uint32_t>(coarse - leaves.data());
                                    neighborFluid = fluid[otherSlot] != 0;
                                }
                            }
                        }
                    }
                }
                const auto corners = faceCorners(axis, side);
                std::array<std::uint32_t, 4> quad{};
                for (int i = 0; i < 4; ++i)
                    quad[static_cast<std::size_t>(i)] = vt.atLattice(
                        coord[0] + corners[static_cast<std::size_t>(i)][0],
                        coord[1] + corners[static_cast<std::size_t>(i)][1],
                        coord[2] + corners[static_cast<std::size_t>(i)][2], shift);
                if (kind == Kind::Finer && l.level < maxLevel) {
                    // Split into quarters; each quarter borders one fine cell.
                    const std::uint32_t mid01 = vt.mid(quad[0], quad[1]);
                    const std::uint32_t mid12 = vt.mid(quad[1], quad[2]);
                    const std::uint32_t mid23 = vt.mid(quad[2], quad[3]);
                    const std::uint32_t mid30 = vt.mid(quad[3], quad[0]);
                    const std::uint32_t center = vt.mid(quad[0], quad[2]);
                    const std::array<std::array<std::uint32_t, 4>, 4> quarters{
                        std::array<std::uint32_t, 4>{quad[0], mid01, center, mid30},
                        std::array<std::uint32_t, 4>{mid01, quad[1], mid12, center},
                        std::array<std::uint32_t, 4>{center, mid12, quad[2], mid23},
                        std::array<std::uint32_t, 4>{mid23, quad[3], mid30, center}};
                    // The fine cell bordering each quarter.
                    for (int qi = 0; qi < 4; ++qi) {
                        const int du = qi & 1 ? 1 : 0;
                        const int dv = qi >> 1;
                        std::uint32_t c1[3] = {2 * coord[0], 2 * coord[1], 2 * coord[2]};
                        c1[axis] = 2 * static_cast<std::uint32_t>(nc);
                        const int a1 = (axis + 1) % 3;
                        const int a2 = (axis + 2) % 3;
                        c1[a1] += static_cast<std::uint32_t>(du);
                        c1[a2] += static_cast<std::uint32_t>(dv);
                        const Octree::Leaf* fine = tree.find(c1[0], c1[1], c1[2], l.level + 1);
                        const std::uint32_t fslot =
                            fine ? static_cast<std::uint32_t>(fine - leaves.data()) : 0;
                        const bool ffluid = fine && fluid[fslot] != 0;
                        emitQuad(quarters[static_cast<std::size_t>(qi)], fslot, ffluid);
                    }
                } else {
                    emitQuad(quad, otherSlot, neighborFluid);
                }
            }
        }

        // Interface loops between slabs: each is the boundary of both slabs
        // touching it, so both emit it and the faces pair. The cap loop is the
        // wall and belongs to the first slab only.
        if (hasPlane[li]) {
            const Loop capLoop = chainLoop(planeSegs[0]);
            if (capLoop.empty()) {
                ++report.cutCellsDropped;
                continue;
            }
            addLoopIds(0, capLoop);
            ++report.cutCellsClipped;
            for (std::size_t j = 0; j < leafCuts[li].size(); ++j) {
                const Loop ifLoop = chainLoop(planeSegs[j + 1]);
                if (ifLoop.empty()) continue;
                addLoopIds(j, ifLoop);
                addLoopIds(j + 1, ifLoop);
            }
        }
        for (std::size_t k = 0; k < sliceFaces.size(); ++k) {
            auto& vs = sliceVerts[k];
            std::sort(vs.begin(), vs.end());
            vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
            auto& fs = sliceFaces[k];
            if (fs.size() < 4 || vs.size() < 4) continue;
            cells.push_back(std::move(vs));
            cellFaces.push_back(std::move(fs));
        }
    }
    if (cells.empty()) return fail("volume mesh: no fluid cells");

    report.vertices = vt.verts.size();
    fvm::Mesh<3> mesh(std::move(vt.verts), std::move(cells), std::move(cellFaces));
    report.cells = mesh.nCells();
    report.faces = mesh.nFaces();
    report.nonManifoldFaces = mesh.nonManifoldFaces();
    for (std::size_t c = 0; c < mesh.nCells(); ++c) report.fluidVolume += mesh.cellVolume(c);
    // Boundary patches by geometry: a face on a box side is surface_N, every
    // other boundary face is the wall.
    std::map<std::string, std::vector<std::size_t>> groups;
    const auto boxPatchNames = resolveBoxPatchNames(settings.boxPatchNames);
    const double tol = 1e-9 * maxExtent;
    for (std::size_t fidx = 0; fidx < mesh.nFaces(); ++fidx) {
        if (mesh.neighbor(fidx) != std::size_t(-1)) continue;
        const auto& c = mesh.faceCenter(fidx);
        int best = -1;
        double bestDist = tol;
        for (int d = 0; d < 3; ++d)
            for (int sd = 0; sd < 2; ++sd) {
                const double target = sd ? boxMx[static_cast<std::size_t>(d)]
                                         : boxMn[static_cast<std::size_t>(d)];
                const double dist = std::abs(c[static_cast<std::size_t>(d)] - target);
                if (dist < bestDist) {
                    bestDist = dist;
                    best = d * 2 + sd;
                }
            }
        groups[best >= 0 ? boxPatchNames[static_cast<std::size_t>(best)] : "wall"].push_back(fidx);
    }
    for (const auto& [name, fs] : groups) report.patches.emplace_back(name, fs.size());
    mesh.setBoundaryGroups(std::move(groups));
    return mesh;
}

} // namespace meshgen







