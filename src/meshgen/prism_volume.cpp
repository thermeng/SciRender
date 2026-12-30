#include "meshgen/prism_volume.h"

#include "meshgen/classify3d.h"
#include "meshgen/delaunay.h"
#include "meshgen/front_recovery.h"
#include "meshgen/geometry_common.h"
#include "meshgen/size_field.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <bit>
#include <limits>
#include <optional>
#include <map>
#include <set>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace meshgen {
namespace {

using Pt = std::array<double, 3>;

// Welds positions from the prism block and the tetrahedral fill onto one
// vertex table so shared front vertices resolve to the same id.
using Key = std::array<std::int64_t, 3>;

struct KeyHash {
    std::size_t operator()(const Key& k) const {
        std::size_t h = 1469598103934665603ull;
        auto mix = [&h](std::int64_t v) {
            const auto u = std::bit_cast<std::uint64_t>(v);
            h ^= u;
            h *= 1099511628211ull;
        };
        mix(k[0]);
        mix(k[1]);
        mix(k[2]);
        return h;
    }
};

struct PtHash {
    std::size_t operator()(const Pt& p) const {
        std::size_t h = 1469598103934665603ull;
        auto mix = [&h](double v) {
            const auto u = std::bit_cast<std::uint64_t>(v);
            h ^= u;
            h *= 1099511628211ull;
        };
        mix(p[0]);
        mix(p[1]);
        mix(p[2]);
        return h;
    }
};

// Welds positions from the prism block and the tetrahedral fill onto one
// vertex table so shared front vertices resolve to the same id. The same key
// is the deduplication grid of the fill point set: a point the weld would
// merge must never enter the point list twice, or a tet collapses to zero
// volume.
struct VertexTable {
    double quantum = 1.0;
    std::array<double, 3> origin{};
    std::unordered_map<Key, std::uint32_t, KeyHash> ids;
    std::vector<Pt> verts;

    Key key(const Pt& p) const {
        Key k{};
        for (int d = 0; d < 3; ++d)
            k[static_cast<std::size_t>(d)] = static_cast<std::int64_t>(std::llround(
                (p[static_cast<std::size_t>(d)] - origin[static_cast<std::size_t>(d)]) / quantum));
        return k;
    }

    std::uint32_t at(const Pt& p) {
        const Key k = key(p);
        const auto it = ids.find(k);
        if (it != ids.end()) return it->second;
        const auto id = static_cast<std::uint32_t>(verts.size());
        verts.push_back(p);
        ids.emplace(k, id);
        return id;
    }
};

// Closed prism-block boundary used as the recovery front (bottom included,
// so the surface has no open wall-rim degeneracy). Fill point/tet exclusion
// uses prismContains (solid-angle winding) instead, which is robust where
// the boundary ray-parity hits flat cap/rim degeneracies.
SurfaceMesh prismOuterBoundary(const fvm::Mesh<3>& prisms, const SurfaceMesh& wall,
                                  bool includeBottom,
                                  std::vector<std::uint32_t>* vertexMapOut = nullptr) {
    double extent = 0.0;
    for (const auto& v : wall.verts)
        for (int d = 0; d < 3; ++d)
            extent = std::max(extent, std::abs(v[d]));
    const double quantum = std::max(extent, 1e-12) * 1e-9;
    auto keyOf = [&](const Pt& p) {
        Key k{};
        for (int d = 0; d < 3; ++d)
            k[static_cast<std::size_t>(d)] =
                static_cast<std::int64_t>(std::llround(p[static_cast<std::size_t>(d)] / quantum));
        return k;
    };
    std::set<Key> wallKeys;
    for (const auto& v : wall.verts) wallKeys.insert(keyOf(v));
    auto isWallVert = [&](std::size_t vid) {
        return wallKeys.count(keyOf(prisms.vertices()[vid])) > 0;
    };
    std::map<std::vector<std::size_t>, std::vector<std::vector<std::size_t>>> use;
    for (std::size_t c = 0; c < prisms.nCells(); ++c)
        for (const auto& loop : prisms.cellFaceLoops(c)) {
            auto k = loop;
            std::sort(k.begin(), k.end());
            use[k].push_back(loop);
        }

    SurfaceMesh out;
    std::map<std::uint32_t, std::uint32_t> compact;
    auto emit = [&](std::size_t v0, std::size_t v1, std::size_t v2) {
        std::array<std::uint32_t, 3> t{};
        const std::size_t vv[3] = {v0, v1, v2};
        for (std::size_t j = 0; j < 3; ++j) {
            const auto it = compact.find(static_cast<std::uint32_t>(vv[j]));
            if (it == compact.end()) {
                const auto id = static_cast<std::uint32_t>(out.verts.size());
                compact.emplace(static_cast<std::uint32_t>(vv[j]), id);
                out.verts.push_back(prisms.vertices()[vv[j]]);
                t[j] = id;
            } else {
                t[j] = it->second;
            }
        }
        out.tris.push_back(t);
    };
    for (const auto& [k, loops] : use) {
        if (loops.size() != 1) continue;
        const auto& loop = loops.front();
        bool allWall = true;
        for (const auto v : loop) {
            if (!isWallVert(v)) {
                allWall = false;
                break;
            }
        }
        if (allWall && !includeBottom) continue; // wall-facing bottom
        if (loop.size() == 3) {
            emit(loop[0], loop[1], loop[2]);
        } else if (loop.size() == 4) {
            emit(loop[0], loop[1], loop[2]);
            emit(loop[0], loop[2], loop[3]);
        } else {
            for (std::size_t j = 1; j + 1 < loop.size(); ++j)
                emit(loop[0], loop[j], loop[j + 1]);
        }
    }
    if (vertexMapOut) {
        vertexMapOut->assign(out.verts.size(), 0);
        for (const auto& [prismVid, frontId] : compact)
            if (frontId < vertexMapOut->size())
                (*vertexMapOut)[frontId] = prismVid;
    }
    return out;
}

// Signed solid angle of triangle (a,b,c) as seen from p.
double triSolidAngle(const Pt& p, const Pt& a, const Pt& b, const Pt& c) {
    const Pt ap{a[0] - p[0], a[1] - p[1], a[2] - p[2]};
    const Pt bp{b[0] - p[0], b[1] - p[1], b[2] - p[2]};
    const Pt cp{c[0] - p[0], c[1] - p[1], c[2] - p[2]};
    const double la = std::sqrt(ap[0] * ap[0] + ap[1] * ap[1] + ap[2] * ap[2]);
    const double lb = std::sqrt(bp[0] * bp[0] + bp[1] * bp[1] + bp[2] * bp[2]);
    const double lc = std::sqrt(cp[0] * cp[0] + cp[1] * cp[1] + cp[2] * cp[2]);
    if (la < 1e-300 || lb < 1e-300 || lc < 1e-300) return 0.0;
    const double cx = bp[1] * cp[2] - bp[2] * cp[1];
    const double cy = bp[2] * cp[0] - bp[0] * cp[2];
    const double cz = bp[0] * cp[1] - bp[1] * cp[0];
    const double num = ap[0] * cx + ap[1] * cy + ap[2] * cz;
    const double den = la * lb * lc +
                       (ap[0] * bp[0] + ap[1] * bp[1] + ap[2] * bp[2]) * lc +
                       (bp[0] * cp[0] + bp[1] * cp[1] + bp[2] * cp[2]) * la +
                       (cp[0] * ap[0] + cp[1] * ap[1] + cp[2] * ap[2]) * lb;
    return 2.0 * std::atan2(num, den);
}

constexpr double kTwoPi = 6.283185307179586;

// Exact point-in-prism test via the solid-angle winding of one closed cell.
// Robust for convex and wedge/mixed cells and for flat cap rims, unlike ray
// parity or a per-face half-space test. The sum over a closed cell is +/-4*pi
// inside and ~0 outside.
bool prismContains(const fvm::Mesh<3>& prisms, std::size_t c, const Pt& p) {
    double omega = 0.0;
    for (const auto& loop : prisms.cellFaceLoops(c)) {
        for (std::size_t j = 1; j + 1 < loop.size(); ++j)
            omega += triSolidAngle(p, prisms.vertices()[loop[0]],
                                  prisms.vertices()[loop[j]],
                                  prisms.vertices()[loop[j + 1]]);
    }
    return std::abs(omega) > kTwoPi;
}

struct PrismAABB {
    Pt mn, mx;
};

struct PrismBvhNode {
    PrismAABB aabb;
    int start = 0;
    int count = 0;
    int left = -1;
    int right = -1;
};

// Broad-phase acceleration for fill point/tet classification. The prisms are
// a thin layer, but their AABBs can cover a large bbox; a uniform grid would
// waste cells. A median-split AABB tree prunes the O(P) scan to O(log P + k)
// candidates, where k is the number of prisms whose AABB contains the query.
class PrismAcceleration {
public:
    void build(const fvm::Mesh<3>& mesh) {
        mesh_ = &mesh;
        const std::size_t n = mesh.nCells();
        prisms_.resize(n);
        order_.resize(n);
        for (std::size_t c = 0; c < n; ++c) {
            Pt mn{std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity(),
                  std::numeric_limits<double>::infinity()};
            Pt mx{-std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity(),
                  -std::numeric_limits<double>::infinity()};
            for (const auto vid : mesh.cellVertices(c)) {
                const Pt& p = mesh.vertices()[vid];
                for (int d = 0; d < 3; ++d) {
                    mn[d] = std::min(mn[d], p[d]);
                    mx[d] = std::max(mx[d], p[d]);
                }
            }
            prisms_[c] = {mn, mx};
            order_[c] = static_cast<std::uint32_t>(c);
        }
        nodes_.clear();
        if (n == 0) return;
        buildRange(0, n, 0);
    }

    bool contains(const Pt& p) const {
        return mesh_ != nullptr && !nodes_.empty() && query(0, p);
    }

private:
    const fvm::Mesh<3>* mesh_ = nullptr;
    std::vector<PrismAABB> prisms_;
    std::vector<PrismBvhNode> nodes_;
    std::vector<std::uint32_t> order_;

    static Pt center(const PrismAABB& b) {
        return {(b.mn[0] + b.mx[0]) * 0.5, (b.mn[1] + b.mx[1]) * 0.5,
                (b.mn[2] + b.mx[2]) * 0.5};
    }

    void buildRange(std::size_t start, std::size_t count, int depth) {
        const int idx = static_cast<int>(nodes_.size());
        nodes_.emplace_back();
        nodes_[idx].start = static_cast<int>(start);
        nodes_[idx].count = static_cast<int>(count);
        nodes_[idx].left = nodes_[idx].right = -1;
        nodes_[idx].aabb = prisms_[order_[start]];
        for (std::size_t i = start + 1; i < start + count; ++i) {
            const auto& b = prisms_[order_[i]];
            for (int d = 0; d < 3; ++d) {
                nodes_[idx].aabb.mn[d] = std::min(nodes_[idx].aabb.mn[d], b.mn[d]);
                nodes_[idx].aabb.mx[d] = std::max(nodes_[idx].aabb.mx[d], b.mx[d]);
            }
        }
        if (count <= 4 || depth >= 32) return;

        int axis = 0;
        double best = -1.0;
        for (int d = 0; d < 3; ++d) {
            const double ext = nodes_[idx].aabb.mx[d] - nodes_[idx].aabb.mn[d];
            if (ext > best) {
                best = ext;
                axis = d;
            }
        }
        const std::size_t mid = start + count / 2;
        std::nth_element(order_.begin() + static_cast<std::ptrdiff_t>(start),
                         order_.begin() + static_cast<std::ptrdiff_t>(mid),
                         order_.begin() + static_cast<std::ptrdiff_t>(start + count),
                         [&](std::uint32_t a, std::uint32_t b) {
                             return center(prisms_[a])[axis] < center(prisms_[b])[axis];
                         });
        nodes_[idx].left = static_cast<int>(nodes_.size());
        buildRange(start, mid - start, depth + 1);
        nodes_[idx].right = static_cast<int>(nodes_.size());
        buildRange(mid, count - (mid - start), depth + 1);
    }

    bool query(int nodeIdx, const Pt& p) const {
        const auto& node = nodes_[static_cast<std::size_t>(nodeIdx)];
        if (p[0] < node.aabb.mn[0] || p[0] > node.aabb.mx[0] ||
            p[1] < node.aabb.mn[1] || p[1] > node.aabb.mx[1] ||
            p[2] < node.aabb.mn[2] || p[2] > node.aabb.mx[2])
            return false;
        if (node.left < 0) {
            for (int i = node.start; i < node.start + node.count; ++i)
                if (prismContains(*mesh_, order_[static_cast<std::size_t>(i)], p))
                    return true;
            return false;
        }
        return query(node.left, p) || query(node.right, p);
    }
};

} // namespace

std::string validatePrismVolumeMesh(const fvm::Mesh<3>& mesh) {
    if (mesh.nonManifoldFaces() > 0)
        return "prism volume: " + std::to_string(mesh.nonManifoldFaces()) +
               " non-manifold faces in the assembled mesh";
    std::set<std::vector<std::size_t>> seenCells;
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        const double v = mesh.cellVolume(c);
        if (!std::isfinite(v) || !(v > 0.0))
            return "prism volume: cell " + std::to_string(c) +
                   " has non-positive volume";
        auto key = mesh.cellVertices(c);
        std::sort(key.begin(), key.end());
        if (!seenCells.insert(key).second)
            return "prism volume: duplicate cell " + std::to_string(c);
        const auto& cellVerts = mesh.cellVertices(c);
        const std::set<std::size_t> cellSet(cellVerts.begin(), cellVerts.end());
        for (const auto& f : mesh.cellFaces(c))
            for (const auto vert : mesh.faceVertices(f))
                if (!cellSet.count(vert))
                    return "prism volume: cell " + std::to_string(c) +
                           " has a face vertex missing from its vertex list";
    }
    return {};
}

fvm::Mesh<3> generatePrismVolumeMesh(const SurfaceMesh& surf,
                                    const std::array<double, 3>& boxMn,
                                    const std::array<double, 3>& boxMx,
                                    const PrismVolumeSettings& settings,
                                    PrismVolumeReport& report) {
    report = PrismVolumeReport{};
    // Error prefix follows the path actually taken: peeling can drop the
    // prism block (scheduled -> 0), after which failures are plain volume
    // fill failures, not "prism volume" ones.
    bool prismsActive = settings.layers.nLayers > 0;
    auto modePrefix = [&]() {
        return std::string(prismsActive ? "prism volume: " : "volume fill (no prisms): ");
    };
    auto fail = [&](const std::string& msg) {
        // Call sites spell the "prism volume: " prefix literally; strip it
        // and re-prefix for the path actually taken.
        const std::string body =
            msg.rfind("prism volume: ", 0) == 0 ? msg.substr(14) : msg;
        report.error = modePrefix() + body;
        return fvm::Mesh<3>{};
    };
    for (int d = 0; d < 3; ++d)
        if (!(boxMx[static_cast<std::size_t>(d)] > boxMn[static_cast<std::size_t>(d)]))
            return fail("prism volume: empty background box");
    if (surf.tris.empty()) return fail("prism volume: empty wall surface");
    for (const auto& t : surf.tris)
        if (t[0] >= surf.verts.size() || t[1] >= surf.verts.size() || t[2] >= surf.verts.size())
            return fail("prism volume: wall index out of range");
    for (const auto& p : surf.verts)
        for (const double x : p)
            if (!std::isfinite(x))
                return fail("prism volume: wall coordinates must be finite");
    // A closed wall wound inward would extrude its prisms into the solid:
    // its signed volume is then negative. Open patches are rejected because
    // the fluid side is ambiguous and the front/fill pairing is not closed.
    if (!meshgen::watertightReport(surf).watertight)
        return fail("prism volume: wall surface must be watertight "
                    "(open patches are not supported)");
    {
        double signedVolume = 0.0;
        for (const auto& t : surf.tris)
            signedVolume += tetVolumeSigned(surf.verts[t[0]], surf.verts[t[1]],
                                            surf.verts[t[2]], std::array<double, 3>{0.0, 0.0, 0.0});
        if (signedVolume < 0.0)
            return fail("prism volume: wall surface orientation is inward "
                        "(normals must point out of the solid)");
    }

    const auto ext = std::array<double, 3>{boxMx[0] - boxMn[0], boxMx[1] - boxMn[1],
                                          boxMx[2] - boxMn[2]};
    const double maxExtent = std::max({ext[0], ext[1], ext[2]});
    const double hMax = settings.hMax > 0.0 ? settings.hMax : maxExtent / 4.0;

    // One quantization grid for the fill-point dedupe and the final weld.
    VertexTable vt;
    vt.quantum = std::max(maxExtent, 1e-12) * 1e-9;
    vt.origin = boxMn;

    const TriIndex index(surf);
    const SurfaceClassifier solid(surf);
    std::array<double, 3> seed = settings.seed;
    const bool defaultSeed = seed[0] == 0.0 && seed[1] == 0.0 && seed[2] == 0.0;
    if (defaultSeed) {
        bool originInBox = true;
        for (int d = 0; d < 3; ++d)
            if (seed[d] < boxMn[d] || seed[d] > boxMx[d]) originInBox = false;
        if (!originInBox || solid.inside(seed)) {
            const double D = maxExtent;
            const std::array<std::array<double, 3>, 8> corners{{
                {boxMn[0] + 1e-3 * D, boxMn[1] + 1e-3 * D, boxMn[2] + 1e-3 * D},
                {boxMn[0] + 1e-3 * D, boxMn[1] + 1e-3 * D, boxMx[2] - 1e-3 * D},
                {boxMn[0] + 1e-3 * D, boxMx[1] - 1e-3 * D, boxMn[2] + 1e-3 * D},
                {boxMn[0] + 1e-3 * D, boxMx[1] - 1e-3 * D, boxMx[2] - 1e-3 * D},
                {boxMx[0] - 1e-3 * D, boxMn[1] + 1e-3 * D, boxMn[2] + 1e-3 * D},
                {boxMx[0] - 1e-3 * D, boxMn[1] + 1e-3 * D, boxMx[2] - 1e-3 * D},
                {boxMx[0] - 1e-3 * D, boxMx[1] - 1e-3 * D, boxMn[2] + 1e-3 * D},
                {boxMx[0] - 1e-3 * D, boxMx[1] - 1e-3 * D, boxMx[2] - 1e-3 * D},
            }};
            bool found = false;
            for (const auto& p : corners) {
                if (!solid.inside(p)) {
                    seed = p;
                    found = true;
                    break;
                }
            }
            if (!found)
                return fail("prism volume: could not find a default locationInMesh "
                            "outside the surface");
        }
    }
    for (int d = 0; d < 3; ++d)
        if (seed[static_cast<std::size_t>(d)] < boxMn[static_cast<std::size_t>(d)] ||
            seed[static_cast<std::size_t>(d)] > boxMx[static_cast<std::size_t>(d)])
            return fail("prism volume: locationInMesh is outside the background box");
    if (solid.inside(seed))
        return fail("prism volume: locationInMesh is inside the surface "
                    "(internal flow is not supported)");

    // The solid must lie inside the box: prisms of a wall outside it would
    // extend past the box with no fill to pair with (an open, overlapping
    // mesh), and the fill can only cover the box.
    {
        const double boxTol = 1e-9 * std::max(maxExtent, 1.0);
        for (const auto& p : surf.verts)
            for (int d = 0; d < 3; ++d)
                if (p[static_cast<std::size_t>(d)] < boxMn[static_cast<std::size_t>(d)] - boxTol ||
                    p[static_cast<std::size_t>(d)] > boxMx[static_cast<std::size_t>(d)] + boxTol)
                    return fail("prism volume: wall surface is outside the background box");
    }

    // 1. Boundary-layer prisms at the wall. The driver's prisms sit between the
    //    wall and the fill, so they always extrude into the fluid (the layer
    //    settings' own default is into the solid). Zero layers means no prism
    //    block: the wall itself is the constrained surface the fill recovers.
    //    The requested schedule is the contract: the first layer is never
    //    rescaled. If the fill cannot recover a terraced front, the driver
    //    retries with fewer layers (dropped from the top, first layer kept)
    //    and finally fills without a prism block at all.
    BoundaryLayerSettings layerSettings = settings.layers;
    layerSettings.extrudeInward = false;
    if (layerSettings.totalThickness == 0.0 &&
        layerSettings.firstLayerThickness == 0.0)
        layerSettings.totalThickness = 0.01 * maxExtent;
    SurfaceMesh frontSurf;
    fvm::Mesh<3> prisms;
    BoundaryLayerReport brep;
    int scheduled = std::max(layerSettings.nLayers, 0);
    if (scheduled > 0) {
        const std::string invalid = validateBoundaryLayerSettings(layerSettings);
        if (!invalid.empty()) return fail(invalid);
    }
    report.layersRequested = static_cast<std::size_t>(scheduled);
    {
        double series = 0.0;
        for (int l = 0; l < scheduled; ++l) series += std::pow(layerSettings.expansionRatio, l);
        report.firstLayerRequested = layerSettings.firstLayerThickness > 0.0
                                         ? layerSettings.firstLayerThickness
                                         : (series > 0.0 ? layerSettings.totalThickness / series : 0.0);
        report.firstLayer = report.firstLayerRequested;
    }

    // Outer peel loop: the requested count is the maximum. A failed fill
    // retries with fewer layers, then without prisms, and never with a
    // thinner first layer.
    std::string fillError;
    int peels = 0;
    bool clampedFirst = false;
    double bmin0 = std::numeric_limits<double>::infinity();
    double bmin1 = bmin0, bmin2 = bmin0;
    double bmax0 = -bmin0, bmax1 = bmax0, bmax2 = bmax0;
    const double bboxTol = 1e-9 * maxExtent;
    auto inPrismBBox = [&](const Pt& p) {
        return p[0] >= bmin0 - bboxTol && p[0] <= bmax0 + bboxTol &&
               p[1] >= bmin1 - bboxTol && p[1] <= bmax1 + bboxTol &&
               p[2] >= bmin2 - bboxTol && p[2] <= bmax2 + bboxTol;
    };
    std::vector<std::uint32_t> frontVertexMap;
    for (;;) {
        if (scheduled > 0) {
            layerSettings.nLayers = scheduled;
            BoundaryLayerMesh block = buildBoundaryLayers(surf, layerSettings, brep);
            prisms = std::move(block.prisms);
            frontVertexMap.clear();
            frontSurf = prismOuterBoundary(prisms, surf, false, &frontVertexMap); // recovery: outer interface (no bottom)
            bmin0 = std::numeric_limits<double>::infinity();
            bmin1 = bmin0, bmin2 = bmin0;
            bmax0 = -bmin0, bmax1 = bmax0, bmax2 = bmax0;
            for (std::size_t c = 0; c < prisms.nCells(); ++c)
                for (const auto v : prisms.cellVertices(c)) {
                    const Pt& p = prisms.vertices()[v];
                    bmin0 = std::min(bmin0, p[0]); bmax0 = std::max(bmax0, p[0]);
                    bmin1 = std::min(bmin1, p[1]); bmax1 = std::max(bmax1, p[1]);
                    bmin2 = std::min(bmin2, p[2]); bmax2 = std::max(bmax2, p[2]);
                }
if (!brep.error.empty()) {
                if (brep.error.rfind("E_LAYER_COLLAPSE", 0) != 0) return fail(brep.error);
                // No vertex can hold the first layer. Clamp it once to the
                // room that exists (reported), instead of dropping the prism
                // block: a thick request must still produce prisms.
                if (!clampedFirst && brep.minSupportedThickness > 0.0) {
                    clampedFirst = true;
                    layerSettings.firstLayerThickness = 0.9 * brep.minSupportedThickness;
                    continue;
                }
                // Still impossible: fill without prisms.
                scheduled = 0;
                continue;
            }
            report.layers = brep.layersBuilt;
            report.minLayers = brep.minLayersBuilt;
            report.firstLayer = brep.firstLayer;
            if (!clampedFirst && brep.minSupportedThickness > 0.0 &&
                brep.zeroLayerAreaFraction > 0.25 &&
                brep.firstLayer > 0.9 * brep.minSupportedThickness) {
                // The block is mostly collapsed: the requested first layer is
                // far above the tightest room. Rebuild with a compressed first
                // layer instead of meshing a mostly-empty front and peeling.
                clampedFirst = true;
                layerSettings.firstLayerThickness = 0.9 * brep.minSupportedThickness;
                continue;
            }
        } else {
            frontSurf = surf;
            prisms = fvm::Mesh<3>{};
        }
        report.layersScheduled = static_cast<std::size_t>(scheduled);
        prismsActive = scheduled > 0;
        report.prismsSkipped = report.layersRequested > 0 && scheduled == 0;
        fillError.clear();

    // Bounded retry: fill, recover, and when some front triangles stay
    // unrecovered, refine them (Steiner) and fill again. A retry starts from a
    // fresh point set, so every derived structure (dedupe grid, edge balls,
    // octree grading) is rebuilt.
    constexpr int kMaxFillAttempts = 16;
    std::vector<Pt> pendingSteiner;
    // Lattice/Steiner fill points identified as piercing unrecovered front
    // triangles (their incident complex edges cross a front triangle);
    // excluded from later refills so recovery is not chasing the same
    // crossing points every attempt.
    std::unordered_set<Key, KeyHash> excludedFill;
    for (int attempt = 0; attempt < kMaxFillAttempts; ++attempt) {
        // The prisms may have been rebuilt by the previous attempt's splits.
        // Rebuild the broad phase once per attempt; it is used for both the
        // fill-point rejection and the final tet-centroid classification.
        PrismAcceleration prismAccel;
        prismAccel.build(prisms);
        report.frontTriangles = frontSurf.tris.size();
    vt.ids.clear();
    vt.verts.clear();
    // Sized to what this mesh can actually add (front + prism vertices);
      // the 200k point cap is enforced by the budget check, not by the
      // bucket count, and a fixed 200k reserve cost a ~1.6M-bucket array
      // on every fill attempt even for tiny meshes.
    vt.ids.reserve(frontSurf.verts.size() + prisms.nCells() * 8 + 1024);

    // 2. Fill points: the front first (its ids stay the point ids), then a
    //    lattice over the box, boundary and interior. Points inside the solid
    //    or the prism shell are not part of the fluid and would make fill tets
    //    cross the front, so they are skipped. Interior points also break the
    //    coplanar/cocircular degeneracies of a symmetric front (e.g. torus
    //    rings), which otherwise yield flat Delaunay tets.
    // Every front edge must stay a Delaunay edge so face recovery can flip
    // around it. A point inside the edge's diametral ball would remove the
    // edge from the Delaunay complex, so interior lattice points there are
    // skipped (box-boundary points stay to keep the outer hull).
    struct EdgeBall {
        Pt mid;
        double r2;
    };
    std::vector<EdgeBall> edgeBalls;
    {
        std::set<std::pair<std::uint32_t, std::uint32_t>> seenEdges;
        for (const auto& tri : frontSurf.tris)
            for (int e = 0; e < 3; ++e) {
                std::uint32_t a = tri[static_cast<std::size_t>(e)];
                std::uint32_t b = tri[static_cast<std::size_t>((e + 1) % 3)];
                if (a > b) std::swap(a, b);
                if (!seenEdges.insert({a, b}).second) continue;
                const Pt& pa = frontSurf.verts[a];
                const Pt& pb = frontSurf.verts[b];
                const Pt mid{0.5 * (pa[0] + pb[0]), 0.5 * (pa[1] + pb[1]), 0.5 * (pa[2] + pb[2])};
                const double dx = pa[0] - pb[0], dy = pa[1] - pb[1], dz = pa[2] - pb[2];
                edgeBalls.push_back({mid, 0.25 * (dx * dx + dy * dy + dz * dz)});
            }
    }
    // Grid over the balls, one cell per largest radius: a point inside any
    // ball lies in the 27 cells around that ball's midpoint, so the query is
    // local instead of a scan over every front edge.
    double maxBallR = 0.0;
    for (const auto& eb : edgeBalls) maxBallR = std::max(maxBallR, std::sqrt(eb.r2));
    std::unordered_map<Key, std::vector<std::uint32_t>, KeyHash> ballGrid;
    ballGrid.reserve(edgeBalls.size());
    auto ballCell = [&](const Pt& p) {
        Key k{};
        if (!(maxBallR > 0.0)) return k;
        for (int d = 0; d < 3; ++d)
            k[static_cast<std::size_t>(d)] = static_cast<std::int64_t>(
                std::floor(p[static_cast<std::size_t>(d)] / maxBallR));
        return k;
    };
    for (std::size_t i = 0; i < edgeBalls.size(); ++i)
        ballGrid[ballCell(edgeBalls[i].mid)].push_back(static_cast<std::uint32_t>(i));
    auto insideEdgeBall = [&](const Pt& p) {
        if (!(maxBallR > 0.0)) return false;
        const Key c = ballCell(p);
        for (long long ox = -1; ox <= 1; ++ox)
            for (long long oy = -1; oy <= 1; ++oy)
                for (long long oz = -1; oz <= 1; ++oz) {
                    const auto it = ballGrid.find(Key{c[0] + ox, c[1] + oy, c[2] + oz});
                    if (it == ballGrid.end()) continue;
                    for (const std::uint32_t idx : it->second) {
                        const auto& eb = edgeBalls[idx];
                        const double ex = p[0] - eb.mid[0], ey = p[1] - eb.mid[1],
                                     ez = p[2] - eb.mid[2];
                        if (ex * ex + ey * ey + ez * ez < eb.r2 * (1.0 - 1e-9)) return true;
                    }
                }
        return false;
    };
    const TriIndex frontIndex(frontSurf);
    std::vector<double> frontTriMaxEdge(frontSurf.tris.size(), 0.0);
    for (std::size_t ti = 0; ti < frontSurf.tris.size(); ++ti) {
        const auto& t = frontSurf.tris[ti];
        double mx = 0.0;
        for (int e = 0; e < 3; ++e) {
            const Pt& A = frontSurf.verts[t[static_cast<std::size_t>(e)]];
            const Pt& B = frontSurf.verts[t[static_cast<std::size_t>((e + 1) % 3)]];
            double s = 0.0;
            for (int d = 0; d < 3; ++d) { const double v = A[d] - B[d]; s += v * v; }
            mx = std::max(mx, std::sqrt(s));
        }
        frontTriMaxEdge[ti] = mx;
    }
    std::vector<Pt> pts = frontSurf.verts;
    SurfaceClassifier frontClassifier(frontSurf);
    // Shared lattice/front points must not be duplicated: Delaunay would split
    // them under its tie-breaking jitter and create zero-area tets. The grid is
    // the weld's own, so anything the weld would merge is deduplicated here.
    std::unordered_set<Key, KeyHash> seen;
    seen.reserve(frontSurf.verts.size() + prisms.nCells() * 8 + 1024);
    auto keyOf = [&](const Pt& p) { return vt.key(p); };
    for (const auto& p : frontSurf.verts) seen.insert(keyOf(p));
    constexpr std::size_t kMaxFillPoints = 200000;
    bool budgetExceeded = false;
    const double cornerTol = 1e-12 * std::max(maxExtent, 1.0);
    auto isBoxCorner = [&](const Pt& p) {
        int onFaces = 0;
        for (int d = 0; d < 3; ++d) {
            const auto sd = static_cast<std::size_t>(d);
            if (std::abs(p[sd] - boxMn[sd]) <= cornerTol ||
                std::abs(p[sd] - boxMx[sd]) <= cornerTol)
                ++onFaces;
        }
        return onFaces == 3;
    };
    auto addUnique = [&](const Pt& p) {
        // Keep the box corners so the outer hull stays the full box, but skip
        // every lattice point inside a front edge's diametral ball.
        if (insideEdgeBall(p) && !isBoxCorner(p)) return;
        // Lattice points hugging a front triangle's interior pierce it with
        // tets that flip recovery cannot undo (the diametral-ball test only
        // covers edges). Keep lattice points a fraction of the closest
        // front triangle's size away from the front surface.
        if (!isBoxCorner(p)) {
            // One BVH walk for both the distance and the closest triangle
            // (closestTriangle + distance was two traversals per point).
            const auto [dFront, ct] = frontIndex.distanceAndTriangle(p);
            if (ct < frontTriMaxEdge.size() &&
                dFront < 0.35 * frontTriMaxEdge[ct]) return;
        }
        if (frontClassifier.inside(p)) return;
        if (solid.inside(p) || (inPrismBBox(p) && prismAccel.contains(p)))
            return;
        if (excludedFill.count(keyOf(p))) return;
        if (!seen.insert(keyOf(p)).second) return;
        if (pts.size() >= kMaxFillPoints) {
            budgetExceeded = true;
            return;
        }
        pts.push_back(p);
    };
    // Fill points from an octree over the box: a leaf's corners become points,
    // and a cell splits while it is larger than the spacing wanted at its
    // centre. The wanted spacing follows the size field (or hMax), capped by
    // a front-distance grading law Lf + 0.8*d (Lf = local front edge length),
    // so the spacing grows smoothly away from the front. Without that cap a
    // coarse far field (e.g. the auto domain's) leaves nothing between the
    // fine front and the box corners, and the Delaunay fans needle tets
    // across the gap.
    {
        const double minStep = 1e-12 * std::max(maxExtent, 1.0);
        auto desiredSpacing = [&](const Pt& p) {
            double base = hMax;
            if (settings.sizeField) {
                // Volumetric spacing follows the field's distance-graded base
                // size, not sizeAt: sizeAt also applies the surface curvature
                // cap of the closest triangle at any distance, which would
                // demand surface spacing over the whole far field.
                const double fieldSize = settings.sizeField->gradedSizeAt(index.distance(p));
                if (std::isfinite(fieldSize) && fieldSize > 0.0) base = std::min(base, fieldSize);
            }
            // One BVH walk for the distance and the closest triangle.
            const auto [dist, triId] = frontIndex.distanceAndTriangle(p);
            double lf = base;
            if (triId < frontSurf.tris.size()) {
                const auto& t = frontSurf.tris[triId];
                double sum = 0.0;
                for (int e = 0; e < 3; ++e) {
                    const Pt& a = frontSurf.verts[t[static_cast<std::size_t>(e)]];
                    const Pt& b = frontSurf.verts[t[static_cast<std::size_t>((e + 1) % 3)]];
                    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                    sum += std::sqrt(dx * dx + dy * dy + dz * dz);
                }
                if (sum > 0.0) lf = sum / 3.0;
            }
            const double graded = std::isfinite(dist) ? lf + 0.8 * dist : base;
            return std::max(minStep, std::min(base, graded));
        };
        struct Cell {
            Pt mn, mx;
        };
        std::vector<Cell> stack{Cell{boxMn, boxMx}};
        while (!stack.empty()) {
            const Cell cell = stack.back();
            stack.pop_back();
            const Pt centre{0.5 * (cell.mn[0] + cell.mx[0]), 0.5 * (cell.mn[1] + cell.mx[1]),
                            0.5 * (cell.mn[2] + cell.mx[2])};
            const double size = std::max({cell.mx[0] - cell.mn[0], cell.mx[1] - cell.mn[1],
                                          cell.mx[2] - cell.mn[2]});
            if (size > desiredSpacing(centre) && size > 2.0 * minStep) {
                Pt mid{centre[0], centre[1], centre[2]};
                for (int d = 0; d < 3; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    if (!(cell.mx[sd] - cell.mn[sd] > 2.0 * minStep)) mid[sd] = cell.mn[sd];
                }
                for (int cx = 0; cx < 2; ++cx)
                    for (int cy = 0; cy < 2; ++cy)
                        for (int cz = 0; cz < 2; ++cz) {
                            Cell child;
                            child.mn = {cx ? mid[0] : cell.mn[0], cy ? mid[1] : cell.mn[1],
                                        cz ? mid[2] : cell.mn[2]};
                            child.mx = {cx ? cell.mx[0] : mid[0], cy ? cell.mx[1] : mid[1],
                                        cz ? cell.mx[2] : mid[2]};
                            if (child.mx[0] > child.mn[0] && child.mx[1] > child.mn[1] &&
                                child.mx[2] > child.mn[2])
                                stack.push_back(child);
                        }
            } else {
                for (int cx = 0; cx < 2; ++cx)
                    for (int cy = 0; cy < 2; ++cy)
                        for (int cz = 0; cz < 2; ++cz) {
                            addUnique(Pt{cx ? cell.mx[0] : cell.mn[0], cy ? cell.mx[1] : cell.mn[1],
                                         cz ? cell.mx[2] : cell.mn[2]});
                            if (budgetExceeded)
                                return fail("prism volume: fill point count exceeds " +
                                            std::to_string(kMaxFillPoints));
                        }
            }
        }
    }
    for (const auto& p : pendingSteiner) {
        if (pts.size() >= kMaxFillPoints) {
            budgetExceeded = true;
            break;
        }
        if (insideEdgeBall(p)) continue;
        if (frontClassifier.inside(p)) continue;
        if (solid.inside(p) || (inPrismBBox(p) && prismAccel.contains(p))) continue;
        if (excludedFill.count(keyOf(p))) continue;
        if (!seen.insert(keyOf(p)).second) continue;
        pts.push_back(p);
    }
    if (budgetExceeded)
        return fail("prism volume: fill point count exceeds " + std::to_string(kMaxFillPoints));
    report.points = pts.size();

    // 3. Delaunay fill. Its tie-breaking perturbation is part of the actual
    //    vertex positions, so every fill tet (and the prism top that welds to
    //    the front) is non-degenerate.
const auto dela = delaunay3d(pts);
        if (!dela.ok) return fail(dela.error);
    // A skipped point is not a vertex of the tetrahedralization; count only
    // what was actually inserted.
    report.points = pts.size() - dela.skippedPoints;
    if (dela.points.size() != pts.size()) return fail("prism volume: fill point table mismatch");
    const auto& fillPts = dela.points;
    // Explicit map: prism vertex id -> front-surface vertex index. This avoids
    // all position-based (bit/quantized) lookup misses.
    std::unordered_map<std::uint32_t, std::uint32_t> frontJitterById;
    frontJitterById.reserve(frontVertexMap.size());
    for (std::size_t i = 0; i < frontVertexMap.size(); ++i)
        frontJitterById.emplace(frontVertexMap[i], static_cast<std::uint32_t>(i));

    // 4. Assemble prisms and all fill tets on one welded vertex table.
    std::vector<std::vector<std::size_t>> cells;
    std::vector<std::vector<std::vector<std::size_t>>> cellFaces;
    for (std::size_t c = 0; c < prisms.nCells(); ++c) {
        std::vector<std::vector<std::size_t>> faces;
        std::vector<std::size_t> vs;
        for (const std::size_t f : prisms.cellFaces(c)) {
            std::vector<std::size_t> loop;
            for (const std::size_t vid : prisms.faceVertices(f)) {
                const Pt& p = prisms.vertices()[vid];
                const auto it = frontJitterById.find(static_cast<std::uint32_t>(vid));
                loop.push_back(vt.at(it != frontJitterById.end() ? fillPts[it->second] : p));
            }
            vs.insert(vs.end(), loop.begin(), loop.end());
            faces.push_back(std::move(loop));
        }
        std::sort(vs.begin(), vs.end());
        vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
        cells.push_back(std::move(vs));
        cellFaces.push_back(std::move(faces));
    }

    // 5. Recover the front: every prism-top triangle must be a face of the
    // fill, otherwise tetrahedra cross into the prism block and overlap it.
    // Recovery runs on the full Delaunay tetrahedralization (including tets
    // inside the solid/shell); the constrained front then separates the two
    // sides cleanly, so only the outside tets are kept below.
    std::vector<std::array<std::uint32_t, 4>> fillTets;
    std::set<std::array<std::uint32_t, 3>> front;
    std::vector<char> keepPrism(prisms.nCells(), 0);
    {
        std::vector<std::array<std::uint32_t, 4>> welded;
        welded.reserve(dela.tets.size());
        for (const auto& t : dela.tets)
            welded.push_back({static_cast<std::uint32_t>(vt.at(fillPts[t.v[0]])),
                              static_cast<std::uint32_t>(vt.at(fillPts[t.v[1]])),
                              static_cast<std::uint32_t>(vt.at(fillPts[t.v[2]])),
                              static_cast<std::uint32_t>(vt.at(fillPts[t.v[3]]))});
        // Sort every front triangle first: the set is both the work list and
        // the protection set, so a flip can never delete one already there.
        for (const auto& tri : frontSurf.tris) {
            std::array<std::uint32_t, 3> f{vt.at(fillPts[tri[0]]),
                                          vt.at(fillPts[tri[1]]),
                                          vt.at(fillPts[tri[2]])};
            std::sort(f.begin(), f.end());
            front.insert(f);
        }
        auto adj = buildTetAdjacency(std::move(welded));
        // A flip changes the local configuration for its neighbours too, so
        // retry the still-missing triangles until a round makes no progress.
        std::size_t recoveryRounds = 0;
        const std::size_t recoveryCap = 4 * front.size() + 100;
        while (true) {
            std::size_t recoveredThisRound = 0;
            for (const auto& f : front)
                if (!adj.faceToTets.count(f) && recoverTriangle(adj, f, vt.verts, &front))
                    ++recoveredThisRound;
            if (recoveredThisRound == 0) break;
            if (++recoveryRounds >= recoveryCap) break;
        }
        std::size_t unrecovered = 0;
        for (const auto& f : front) unrecovered += adj.faceToTets.count(f) ? 0 : 1;
        if (unrecovered > 0) {
            // Identify fill points whose complex edges pierce an unrecovered
            // front triangle and exclude them from later refills: flips
            // cannot undo a piercing edge whose endpoint sits close to the
            // front plane, but removing the endpoint lets the next complex
            // form the face directly.
            std::size_t newlyExcluded = 0;
            {
                auto segCrosses = [](const Pt& a, const Pt& b, const Pt& p0, const Pt& p1, const Pt& p2) {
                    const double ux = p1[0] - p0[0], uy = p1[1] - p0[1], uz = p1[2] - p0[2];
                    const double vx = p2[0] - p0[0], vy = p2[1] - p0[1], vz = p2[2] - p0[2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const double da = (a[0] - p0[0]) * nx + (a[1] - p0[1]) * ny + (a[2] - p0[2]) * nz;
                    const double db = (b[0] - p0[0]) * nx + (b[1] - p0[1]) * ny + (b[2] - p0[2]) * nz;
                    if (!(da * db < 0.0)) return false;
                    const double t = da / (da - db);
                    const Pt x{a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), a[2] + t * (b[2] - a[2])};
                    auto sameSide = [&](const Pt& u0, const Pt& u1, const Pt& q) {
                        const double ex = u1[0] - u0[0], ey = u1[1] - u0[1], ez = u1[2] - u0[2];
                        const double ax = x[0] - u0[0], ay = x[1] - u0[1], az = x[2] - u0[2];
                        const double bx = q[0] - u0[0], by = q[1] - u0[1], bz = q[2] - u0[2];
                        const double cx = ey * az - ez * ay, cy = ez * ax - ex * az, cz = ex * ay - ey * ax;
                        const double dx = ey * bz - ez * by, dy = ez * bx - ex * bz, dz = ex * by - ey * bx;
                        return (cx * dx + cy * dy + cz * dz) > 0.0;
                    };
                    return sameSide(p0, p1, p2) && sameSide(p1, p2, p0) && sameSide(p2, p0, p1);
                };
                std::unordered_map<std::uint32_t, std::uint32_t> weldedToPts;
                weldedToPts.reserve(pts.size() * 2);
                for (std::size_t pi = 0; pi < pts.size(); ++pi)
                    weldedToPts.emplace(vt.at(fillPts[pi]), static_cast<std::uint32_t>(pi));
                for (const auto& f : front) {
                    if (adj.faceToTets.count(f)) continue;
                    const Pt& p0 = vt.verts[f[0]];
                    const Pt& p1 = vt.verts[f[1]];
                    const Pt& p2 = vt.verts[f[2]];
                    double mn[3] = {std::min({p0[0], p1[0], p2[0]}), std::min({p0[1], p1[1], p2[1]}), std::min({p0[2], p1[2], p2[2]})};
                    double mx[3] = {std::max({p0[0], p1[0], p2[0]}), std::max({p0[1], p1[1], p2[1]}), std::max({p0[2], p1[2], p2[2]})};
                    for (const auto& [edge, tetIds] : adj.edgeUse) {
                        (void)tetIds;
                        const auto& ea = edge.first;
                        const auto& eb = edge.second;
                        if (ea == f[0] || ea == f[1] || ea == f[2] ||
                            eb == f[0] || eb == f[1] || eb == f[2]) continue;
                        const Pt& A = vt.verts[ea];
                        const Pt& B = vt.verts[eb];
                        bool overlap = true;
                        for (int d = 0; d < 3; ++d) {
                            const double lo = std::min(A[d], B[d]), hi = std::max(A[d], B[d]);
                            if (hi < mn[d] || lo > mx[d]) { overlap = false; break; }
                        }
                        if (!overlap || !segCrosses(A, B, p0, p1, p2)) continue;
                        for (const auto w : {ea, eb}) {
                            const auto pit = weldedToPts.find(w);
                            if (pit == weldedToPts.end()) continue;
                            if (pit->second < frontSurf.verts.size()) continue; // front vertex: keep
                            if (excludedFill.insert(keyOf(pts[pit->second])).second) ++newlyExcluded;
                        }
                    }
                }

            }
            if (attempt + 1 >= kMaxFillAttempts) {
                fillError = modePrefix() + std::to_string(unrecovered) +
                            " front triangles unrecovered";
                break;
            }
            // Steiner fallback: add fill points just outside the unrecovered
            // front triangles. Do not split prisms/front here: refining the
            // front makes the fill point generation unnecessarily fine and can
            // hang or diverge on sliver walls. The prisms stay fixed; the extra
            // fill points give the Delaunay a chance to recover the triangles.
            pendingSteiner.clear();
            std::unordered_set<Key, KeyHash> steinerSeen;
            steinerSeen.reserve(unrecovered * 2 + 16);
            for (const auto& f : front) {
                if (attempt > 0) break; // fill Steiner runs on attempt 0 only
                if (adj.faceToTets.count(f)) continue;
                if (pendingSteiner.size() >= 64) break;
                const Pt p0 = vt.verts[f[0]], p1 = vt.verts[f[1]], p2 = vt.verts[f[2]];
                Pt c{(p0[0] + p1[0] + p2[0]) / 3.0,
                     (p0[1] + p1[1] + p2[1]) / 3.0,
                     (p0[2] + p1[2] + p2[2]) / 3.0};
                const Pt e1{p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
                const Pt e2{p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
                Pt n{e1[1] * e2[2] - e1[2] * e2[1],
                     e1[2] * e2[0] - e1[0] * e2[2],
                     e1[0] * e2[1] - e1[1] * e2[0]};
                const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (!(nl > 0.0)) continue;
                n[0] /= nl;
                n[1] /= nl;
                n[2] /= nl;
                double maxEdge = 0.0;
                for (int e = 0; e < 3; ++e) {
                    const Pt& a = (e == 0 ? p0 : (e == 1 ? p1 : p2));
                    const Pt& b = (e == 0 ? p1 : (e == 1 ? p2 : p0));
                    const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                    maxEdge = std::max(maxEdge, std::sqrt(dx * dx + dy * dy + dz * dz));
                }
                Pt chosen{};
                bool found = false;
                for (double d = 0.25 * maxEdge; d <= 4.0 * maxEdge && !found; d *= 2.0) {
                    for (int sign = -1; sign <= 1 && !found; sign += 2) {
                        const Pt q{c[0] + sign * d * n[0], c[1] + sign * d * n[1],
                                   c[2] + sign * d * n[2]};
                        if (insideEdgeBall(q)) continue;
                        if (frontClassifier.inside(q)) continue;
                        if (solid.inside(q) || (inPrismBBox(q) && prismAccel.contains(q)))
                            continue;
                        const Key k = vt.key(q);
                        if (seen.count(k) || steinerSeen.count(k)) continue;
                        chosen = q;
                        found = true;
                    }
                }
                if (found) {
                    steinerSeen.insert(vt.key(chosen));
                    pendingSteiner.push_back(chosen);
                }
            }
            // Retry while piercer exclusion or attempt-0 Steiner points
            // are still making progress.
            if (newlyExcluded > 0) continue;
            if (attempt == 0 && !pendingSteiner.empty()) continue;
            // Stalled: no new piercers, no Steiner progress. In no-prism
            // mode the front is the whole surface, so centroid-splitting
            // the remaining unrecovered triangles is conforming for free
            // (the centroid becomes a fill point and the sub-triangles
            // recover as ordinary Delaunay faces). With prisms the front
            // faces are prism faces and cannot split here -- report.
            if (prisms.nCells() == 0) {
                std::map<std::array<std::uint32_t, 3>, std::uint32_t> triByWelded;
                for (std::size_t ti = 0; ti < frontSurf.tris.size(); ++ti) {
                    const auto& t = frontSurf.tris[ti];
                    std::array<std::uint32_t, 3> key{vt.at(fillPts[t[0]]), vt.at(fillPts[t[1]]),
                                                     vt.at(fillPts[t[2]])};
                    std::sort(key.begin(), key.end());
                    triByWelded.emplace(key, static_cast<std::uint32_t>(ti));
                }
                std::size_t centroidSplits = 0;
                for (const auto& f : front) {
                    if (adj.faceToTets.count(f)) continue;
                    const auto it = triByWelded.find(f);
                    if (it == triByWelded.end()) continue;
                    const auto t0 = frontSurf.tris[it->second][0];
                    const auto t1 = frontSurf.tris[it->second][1];
                    const auto t2 = frontSurf.tris[it->second][2];
                    Pt cen{0.0, 0.0, 0.0};
                    for (const auto v : {t0, t1, t2})
                        for (int d = 0; d < 3; ++d)
                            cen[d] += frontSurf.verts[v][d] / 3.0;
                    const auto cm = static_cast<std::uint32_t>(frontSurf.verts.size());
                    frontSurf.verts.push_back(cen);
                    frontSurf.tris[it->second] = {t0, t1, cm};
                    frontSurf.tris.push_back({t1, t2, cm});
                    frontSurf.tris.push_back({t2, t0, cm});
                    ++centroidSplits;
                }
                if (centroidSplits > 0) continue;
            }
            fillError = modePrefix() + std::to_string(unrecovered) +
                            " front triangles unrecovered";
            break;
        }
        report.frontRecovered = frontSurf.tris.size();

        // 5b. Classify tets by the side of the constrained front, then keep
        // only the connected fluid component containing the seed. Sealed
        // cavities are separate components and are not meshed as fluid.
        const std::size_t nTets = adj.tets.size();
        std::vector<char> outside(nTets, 0);
        std::vector<Pt> centroids(nTets);
        SurfaceClassifier frontClassifier(frontSurf);
        for (std::size_t ti = 0; ti < nTets; ++ti) {
            Pt c{0.0, 0.0, 0.0};
            for (const auto v : adj.tets[ti])
                for (int d = 0; d < 3; ++d)
                    c[static_cast<std::size_t>(d)] += vt.verts[v][static_cast<std::size_t>(d)] / 4.0;
            centroids[ti] = c;
            outside[ti] = !frontClassifier.inside(c) &&
                          !(solid.inside(c) || (inPrismBBox(c) && prismAccel.contains(c))) &&
                          c[0] >= boxMn[0] && c[0] <= boxMx[0] &&
                          c[1] >= boxMn[1] && c[1] <= boxMx[1] &&
                          c[2] >= boxMn[2] && c[2] <= boxMx[2];
        }
        auto pointInTet = [&](const std::array<std::uint32_t, 4>& t, const Pt& p) {
            const Pt& a = vt.verts[t[0]];
            const Pt& b = vt.verts[t[1]];
            const Pt& c = vt.verts[t[2]];
            const Pt& d = vt.verts[t[3]];
            double v6 = tetVolumeSigned(a, b, c, d);
            double v0 = tetVolumeSigned(p, b, c, d);
            double v1 = tetVolumeSigned(a, p, c, d);
            double v2 = tetVolumeSigned(a, b, p, d);
            double v3 = tetVolumeSigned(a, b, c, p);
            if (v6 < 0.0) {
                v6 = -v6;
                v0 = -v0;
                v1 = -v1;
                v2 = -v2;
                v3 = -v3;
            }
            const double tol = 1e-12 * v6;
            return v0 >= -tol && v1 >= -tol && v2 >= -tol && v3 >= -tol;
        };
        std::size_t seedTet = nTets;
        for (std::size_t ti = 0; ti < nTets; ++ti) {
            if (outside[ti] && pointInTet(adj.tets[ti], seed)) {
                seedTet = ti;
                break;
            }
        }
        if (seedTet == nTets) {
            // Seed not strictly inside a fluid tet (e.g. on a face): fall back
            // to the nearest outside tet centroid.
            double best = std::numeric_limits<double>::infinity();
            for (std::size_t ti = 0; ti < nTets; ++ti) {
                if (!outside[ti]) continue;
                double d2 = 0.0;
                for (int d = 0; d < 3; ++d) {
                    const double diff = centroids[ti][static_cast<std::size_t>(d)] -
                                        seed[static_cast<std::size_t>(d)];
                    d2 += diff * diff;
                }
                if (d2 < best) {
                    best = d2;
                    seedTet = ti;
                }
            }
        }
        if (seedTet == nTets) return fail("prism volume: fill produced no cells");

        std::vector<char> visited(nTets, 0);
        std::vector<std::uint32_t> stack{static_cast<std::uint32_t>(seedTet)};
        visited[seedTet] = 1;
        while (!stack.empty()) {
            const std::uint32_t ti = stack.back();
            stack.pop_back();
            const auto& tet = adj.tets[ti];
            for (int f = 0; f < 4; ++f) {
                std::array<std::uint32_t, 3> key{};
                int k = 0;
                for (int j = 0; j < 4; ++j)
                    if (j != f) key[static_cast<std::size_t>(k++)] = tet[static_cast<std::size_t>(j)];
                std::sort(key.begin(), key.end());
                const auto it = adj.faceToTets.find(key);
                if (it == adj.faceToTets.end()) continue;
                for (const std::uint32_t nb : it->second) {
                    if (nb == ti || !outside[nb] || visited[nb]) continue;
                    visited[nb] = 1;
                    stack.push_back(nb);
                }
            }
        }
        for (std::size_t ti = 0; ti < nTets; ++ti)
            if (visited[ti]) fillTets.push_back(adj.tets[ti]);
        if (fillTets.empty()) return fail("prism volume: fill produced no cells");

        // 5c. Prism cells belong to the fluid only if their wall patch's
        // front faces a visited fluid tet. Seed the top-layer prism cells that
        // way, then flood through prism cell adjacency so lower layers follow.
        // A sealed cavity's wall prisms stay disconnected and are dropped.
        std::vector<std::uint32_t> prismStack;
        for (std::size_t c = 0; c < prisms.nCells(); ++c) {
            bool touchesFluid = false;
            for (const std::size_t f : prisms.cellFaces(c)) {
                const auto& loop = prisms.faceVertices(f);
                if (loop.size() != 3) continue;
                std::array<std::uint32_t, 3> key{};
                for (int k = 0; k < 3; ++k) {
                    const Pt& p = prisms.vertices()[loop[static_cast<std::size_t>(k)]];
                    const auto it = frontJitterById.find(static_cast<std::uint32_t>(loop[static_cast<std::size_t>(k)]));
                    key[static_cast<std::size_t>(k)] =
                        static_cast<std::uint32_t>(vt.at(it != frontJitterById.end() ? fillPts[it->second] : p));
                }
                std::sort(key.begin(), key.end());
                if (!front.count(key)) continue;
                const auto it = adj.faceToTets.find(key);
                if (it == adj.faceToTets.end()) continue;
                for (const std::uint32_t nb : it->second) {
                    if (visited[nb]) {
                        touchesFluid = true;
                        break;
                    }
                }
                if (touchesFluid) break;
            }
            if (touchesFluid) {
                keepPrism[c] = 1;
                prismStack.push_back(static_cast<std::uint32_t>(c));
            }
        }
        while (!prismStack.empty()) {
            const std::uint32_t c = prismStack.back();
            prismStack.pop_back();
            for (const std::size_t nb : prisms.cellNeighbors(c)) {
                if (keepPrism[nb]) continue;
                keepPrism[nb] = 1;
                prismStack.push_back(static_cast<std::uint32_t>(nb));
            }
        }
    }

    // 6. Assemble prisms and tets on one welded vertex table.
    {
        std::vector<std::vector<std::size_t>> keptCells;
        std::vector<std::vector<std::vector<std::size_t>>> keptCellFaces;
        std::size_t keptPrisms = 0;
        std::size_t truePrisms = 0;
        std::size_t mixedPrisms = 0;
        double keptPrismVolume = 0.0;
        for (std::size_t c = 0; c < prisms.nCells(); ++c) {
            if (!keepPrism[c]) continue;
            // Rebuild from the final prism block: the recovery/split step may
            // have replaced `prisms` after the initial weld, so reusing the
            // stale cell/face arrays here would assemble the wrong geometry.
            std::vector<std::vector<std::size_t>> faces;
            std::vector<std::size_t> vs;
            for (const auto& loop : prisms.cellFaceLoops(c)) {
                std::vector<std::size_t> welded;
                for (const auto vid : loop) {
                    const Pt& p = prisms.vertices()[vid];
                    const auto it = frontJitterById.find(static_cast<std::uint32_t>(vid));
                    welded.push_back(vt.at(it != frontJitterById.end() ? fillPts[it->second] : p));
                }
                vs.insert(vs.end(), welded.begin(), welded.end());
                faces.push_back(std::move(welded));
            }
            std::sort(vs.begin(), vs.end());
            vs.erase(std::unique(vs.begin(), vs.end()), vs.end());
            keptCells.push_back(std::move(vs));
            keptCellFaces.push_back(std::move(faces));
            keptPrismVolume += prisms.cellVolume(c);
            ++keptPrisms;
            if (prisms.cellVertices(c).size() == 6 && prisms.cellFaces(c).size() == 5)
                ++truePrisms;
            else
                ++mixedPrisms;
        }
        cells = std::move(keptCells);
        cellFaces = std::move(keptCellFaces);
        report.prismCells = keptPrisms;
        report.truePrismCells = truePrisms;
        report.mixedPrismCells = mixedPrisms;
        report.prismVolume = keptPrismVolume;
    }
    for (const auto& t : fillTets) {
        std::array<std::size_t, 4> v{t[0], t[1], t[2], t[3]};
        std::vector<std::vector<std::size_t>> faces{
            {v[0], v[2], v[1]}, {v[0], v[1], v[3]}, {v[1], v[2], v[3]}, {v[2], v[0], v[3]}};
        std::vector<std::size_t> vs{v[0], v[1], v[2], v[3]};
        cells.push_back(std::move(vs));
        cellFaces.push_back(std::move(faces));
    }
    report.tetCells = fillTets.size();
    report.vertices = vt.verts.size();
    fvm::Mesh<3> mesh(std::move(vt.verts), std::move(cells), std::move(cellFaces));
    // Never hand out a mesh the solver cannot trust: positive volumes and a
    // closed face topology are hard requirements (quality stays ungated). A
    // refused run reports only the error - no stale counts or volume.
    if (const std::string invalid = validatePrismVolumeMesh(mesh); !invalid.empty()) {
        fillError = modePrefix() +
                    (invalid.rfind("prism volume: ", 0) == 0 ? invalid.substr(14) : invalid);
        break;
    }
    report.faces = mesh.nFaces();
    report.nonManifoldFaces = mesh.nonManifoldFaces();
    double prismVolSum = 0.0;
    int prismsInside = 0;
    for (std::size_t c = 0; c < prisms.nCells(); ++c) {
        prismVolSum += prisms.cellVolume(c);
        const auto& cv = prisms.cellVertices(c);
        if (cv.empty()) continue;
        Pt cent{0.0, 0.0, 0.0};
        for (std::size_t v : cv)
            for (int d = 0; d < 3; ++d) cent[d] += prisms.vertices()[v][d];
        for (int d = 0; d < 3; ++d) cent[d] /= static_cast<double>(cv.size());
        if (solid.inside(cent)) ++prismsInside;
    }
    for (std::size_t c = 0; c < mesh.nCells(); ++c) report.fluidVolume += mesh.cellVolume(c);
    if (mesh.nCells() == 0) {
        fillError = modePrefix() + "empty assembled mesh";
        break;
    }

    auto signedVolumeOf = [&](const SurfaceMesh& m) {
        double v = 0.0;
        for (const auto& t : m.tris)
            v += tetVolumeSigned(m.verts[t[0]], m.verts[t[1]], m.verts[t[2]],
                                 std::array<double, 3>{0.0, 0.0, 0.0});
        return v;
    };
    auto surfaceShellCount = [&](const SurfaceMesh& m) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::vector<std::uint32_t>> edgeTris;
        for (std::uint32_t ti = 0; ti < m.tris.size(); ++ti)
            for (int e = 0; e < 3; ++e) {
                const auto a = m.tris[ti][static_cast<std::size_t>(e)];
                const auto b = m.tris[ti][static_cast<std::size_t>((e + 1) % 3)];
                const auto key = std::minmax(a, b);
                edgeTris[{key.first, key.second}].push_back(ti);
            }
        std::vector<std::uint32_t> parent(m.tris.size());
        for (std::size_t i = 0; i < parent.size(); ++i) parent[i] = static_cast<std::uint32_t>(i);
        auto findRoot = [&parent](std::uint32_t x) {
            while (parent[x] != x) {
                parent[x] = parent[parent[x]];
                x = parent[x];
            }
            return x;
        };
        auto unite = [&parent, &findRoot](std::uint32_t a, std::uint32_t b) {
            a = findRoot(a);
            b = findRoot(b);
            if (a != b) parent[b] = a;
        };
        for (const auto& [key, tris] : edgeTris)
            for (std::size_t k = 1; k < tris.size(); ++k) unite(tris[0], tris[k]);
        std::size_t components = 0;
        for (std::uint32_t i = 0; i < parent.size(); ++i)
            if (parent[i] == i) ++components;
        return components;
    };
    const double boxVolume = ext[0] * ext[1] * ext[2];
    if (surfaceShellCount(surf) == 1) {
        const double expected = boxVolume - signedVolumeOf(surf);
        const double tol = 2e-2 * std::max(1.0, expected);
        const double meshVolume = report.fluidVolume;
        if (std::abs(meshVolume - expected) > tol) {
            report = PrismVolumeReport{};
            report.error = modePrefix() + "volume conservation failed: mesh "
                           + std::to_string(meshVolume) + " != expected "
                           + std::to_string(expected);
            return fvm::Mesh<3>{};
        }
    }
    double worstAspect = 0.0;
    const auto& meshVerts = mesh.vertices();
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        const auto& verts = mesh.cellVertices(c);
        if (verts.size() < 2) continue;
        double mn = std::numeric_limits<double>::infinity();
        double mx = 0.0;
        for (std::size_t i = 0; i < verts.size(); ++i)
            for (std::size_t j = i + 1; j < verts.size(); ++j) {
                const auto& a = meshVerts[verts[i]];
                const auto& b = meshVerts[verts[j]];
                const double dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];
                const double d = std::sqrt(dx * dx + dy * dy + dz * dz);
                mn = std::min(mn, d);
                mx = std::max(mx, d);
            }
        if (std::isfinite(mn) && mn > 0.0 && std::isfinite(mx))
            worstAspect = std::max(worstAspect, mx / mn);
    }
    if (worstAspect > 1000.0)
        report.warning = "low volume quality: max cell aspect " + std::to_string(worstAspect);
    if (scheduled > 0) {
        report.zeroLayerVertices = brep.zeroLayerVertices;
        report.zeroLayerAreaFraction = brep.zeroLayerAreaFraction;
        report.collapsedLayers = brep.collapsedLayers;
        report.minSupportedThickness = brep.minSupportedThickness;
        report.minFirstLayer = brep.minFirstLayer;
        report.achievedTotalThickness = brep.totalThickness;
    } else {
        report.zeroLayerVertices = 0;
        report.zeroLayerAreaFraction = 0.0;
        report.collapsedLayers = 0;
        report.minSupportedThickness = 0.0;
        report.minFirstLayer = 0.0;
        report.achievedTotalThickness = 0.0;
    }
    {
        double series = 0.0;
        for (int l = 0; l < static_cast<int>(report.layersRequested); ++l)
            series += std::pow(layerSettings.expansionRatio, l);
        report.requestedTotalThickness = report.firstLayerRequested * series;
    }

    // 6. Patches: box sides by geometry, everything else is the wall. The
    // tolerance covers the deterministic tie-breaking perturbation of the
    // box boundary vertices plus a box-extent epsilon. The Delaunay nudge is
    // scaled to the point-cloud extent (not the largest coordinate), so a
    // model far from the origin is not distorted and its box faces are not
    // grouped as wall by an over-large tolerance.
    // Welded-id keys of the input wall triangles, so a boundary face is only
    // labelled "wall" when it is exactly one of them. The ids must be taken
    // the way the faces themselves were welded: prism bottoms weld the raw
    // wall positions, while without prisms the wall is the recovered front,
    // whose vertices weld at their (jittered) Delaunay positions. Matching
    // by absolute position instead mislabels every no-prism wall face
    // "stray", because the jitter moves it off the input coordinates.
    std::set<std::vector<std::size_t>> wallKeys;
    for (const auto& tri : surf.tris) {
        std::vector<std::size_t> key;
        bool complete = true;
        for (int k = 0; k < 3; ++k) {
            const std::size_t vi = tri[static_cast<std::size_t>(k)];
            const Pt& p = scheduled > 0 ? surf.verts[vi] : fillPts[vi];
            const auto it = vt.ids.find(vt.key(p));
            if (it == vt.ids.end()) { complete = false; break; }
            key.push_back(it->second);
        }
        if (!complete) continue;
        std::sort(key.begin(), key.end());
        wallKeys.insert(std::move(key));
    }
    std::map<std::string, std::vector<std::size_t>> groups;
    const double maxAbs = std::max({std::abs(boxMn[0]), std::abs(boxMn[1]), std::abs(boxMn[2]),
                                   std::abs(boxMx[0]), std::abs(boxMx[1]), std::abs(boxMx[2])});
    const double tol = 1e-6 * maxExtent + 1e-9 * maxAbs;
    double wallTol = 1e-6 * maxExtent;
    if (scheduled > 0 && brep.totalThickness > 0.0)
        wallTol = std::min(wallTol, 0.25 * brep.totalThickness);
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) != std::size_t(-1)) continue;
        const auto& c = mesh.faceCenter(f);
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
        std::string name;
        if (best >= 0) {
            name = "surface_" + std::to_string(best + 1);
        } else {
            std::vector<std::size_t> key = mesh.faceVertices(f);
            std::sort(key.begin(), key.end());
            // Exact wall triangle, or a face lying in the wall surface:
            // recovery flips on planar wall quads can leave a sliver tet
            // whose side faces (the quad cut by the other diagonal) are
            // the boundary instead of the wall triangles themselves. Those
            // faces are still wall patch. The tolerance stays far below
            // any prism thickness, so prism tops never qualify.
            name = (wallKeys.count(key) || index.distance(c) <= wallTol) ? "wall" : "stray";
        }
        groups[name].push_back(f);
    }
    for (const auto& [name, fs] : groups) report.patches.emplace_back(name, fs.size());
    mesh.setBoundaryGroups(std::move(groups));
    return mesh;
    } // fill attempts

        // Peel: drop layers from the top, keeping the first layer, then fill
        // without a prism block at all. A front-recovery failure is not a
        // layer-count problem: peeling away the prisms would only discard a
        // valid block and still leave the same unrecovered triangles, so report
        // it instead of peeling down to zero prisms.
        const bool unrecoveredFailure =
            fillError.find("front triangles unrecovered") != std::string::npos;
        if (unrecoveredFailure) {
            report = PrismVolumeReport{};
            report.error = fillError;
            return fvm::Mesh<3>{};
        }
        if (scheduled > 0 && peels < std::max(layerSettings.layerRetries, 0)) {
            ++peels;
            double c = 0.0;
            int uniform = 0;
            for (int l = 0; l < scheduled; ++l) {
                c += brep.firstLayer * std::pow(layerSettings.expansionRatio, l);
                if (c <= brep.minSupportedThickness + 1e-12) uniform = l + 1;
            }
            if (uniform > 0)
                scheduled = std::max(std::min(scheduled - 1, uniform), 0);
            else if (brep.minFirstLayer > 0.0 && scheduled > 1)
                scheduled = scheduled - 1;
            else
                scheduled = 0;
            continue;
        }
        if (scheduled > 0) {
            scheduled = 0;
            continue;
        }
        // The fill loop returns a mesh on success or sets fillError before
        // breaking. The empty-error branch is a defensive guard, not a path
        // the current loop reaches.
        report = PrismVolumeReport{};
        report.error = fillError.empty() ? "prism volume: front recovery failed" : fillError;
        return fvm::Mesh<3>{};
    } // peel attempts
}

} // namespace meshgen







