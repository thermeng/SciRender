#include "meshgen/prism_volume.h"

#include "meshgen/classify3d.h"
#include "meshgen/delaunay.h"
#include "meshgen/front_recovery.h"
#include "meshgen/octree.h"
#include "meshgen/geometry_common.h"
#include "meshgen/size_field.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/volume_mesh.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <bit>
#include <functional>
#include <limits>
#include <memory>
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

// Dualize the assembled primal mesh (prisms + tets) into polyhedral
// cells: one dual vertex per primal cell centroid plus one
// per boundary face centroid; the dual cell around each primal vertex
// has one face per incident primal edge, formed by angularly sorting
// the centroids of cells (and boundary faces) around that edge. The
// dual is a conforming cell complex for any manifold primal, boundary
// faces become polygons around surface vertices, and total volume is
// preserved by construction.
struct DualMeshData {
    std::vector<Pt> verts;
    std::vector<std::vector<std::size_t>> cells;
    std::vector<std::vector<std::vector<std::size_t>>> cellFaces;
};

DualMeshData dualizeMesh(
    const std::vector<Pt>& verts,
    const std::vector<std::vector<std::size_t>>& cells,
    const std::vector<std::vector<std::vector<std::size_t>>>& cellFaces) {
    DualMeshData out;
    const std::size_t ncells = cells.size();
    // Primal faces by sorted vertex set.
    struct PFace {
        std::vector<std::size_t> owners;
        std::vector<std::size_t> loop;
    };
    std::map<std::vector<std::size_t>, int> faceByKey;
    std::vector<PFace> pfaces;
    for (std::size_t c = 0; c < ncells; ++c)
        for (const auto& loop : cellFaces[c]) {
            if (loop.size() < 3) continue;
            auto key = loop;
            std::sort(key.begin(), key.end());
            key.erase(std::unique(key.begin(), key.end()), key.end());
            const auto it = faceByKey.find(key);
            if (it == faceByKey.end()) {
                faceByKey[key] = static_cast<int>(pfaces.size());
                pfaces.push_back({{c}, loop});
            } else {
                pfaces[static_cast<std::size_t>(it->second)].owners.push_back(c);
            }
        }
    // Dual vertices: primal cell centroids, then boundary face centroids.
    std::vector<Pt> dualVerts;
    dualVerts.reserve(ncells + pfaces.size() / 2);
    for (const auto& cell : cells) {
        Pt cen{0.0, 0.0, 0.0};
        for (const std::size_t vid : cell)
            for (int d = 0; d < 3; ++d)
                cen[static_cast<std::size_t>(d)] += verts[vid][static_cast<std::size_t>(d)];
        if (!cell.empty())
            for (double& v : cen) v /= static_cast<double>(cell.size());
        dualVerts.push_back(cen);
    }
    std::vector<int> boundaryFaceDual(pfaces.size(), -1); // pface idx -> dual vertex id
    for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
        if (pfaces[fi].owners.size() != 1) continue;
        Pt cen{0.0, 0.0, 0.0};
        for (const std::size_t vid : pfaces[fi].loop)
            for (int d = 0; d < 3; ++d)
                cen[static_cast<std::size_t>(d)] += verts[vid][static_cast<std::size_t>(d)];
        if (!pfaces[fi].loop.empty())
            for (double& v : cen) v /= static_cast<double>(pfaces[fi].loop.size());
        boundaryFaceDual[fi] = static_cast<int>(dualVerts.size());
        dualVerts.push_back(cen);
    }
    // Boundary-edge midpoints as dual vertices: cap loops routed through
    // them preserve sharp boundary edges (box edges, rims) instead of
    // chord-cutting across the corner and losing the wedge volume.
    using EdgeKey = std::pair<std::size_t, std::size_t>;
    std::map<EdgeKey, int> boundaryEdgeDual;
    std::vector<std::vector<int>> vertexBEdgeMids(verts.size());
    for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
        if (boundaryFaceDual[fi] < 0) continue;
        const auto& loop = pfaces[fi].loop;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const auto e = std::minmax(loop[i], loop[(i + 1) % loop.size()]);
            if (e.first == e.second || boundaryEdgeDual.count(e)) continue;
            const int id = static_cast<int>(dualVerts.size());
            boundaryEdgeDual[e] = id;
            dualVerts.push_back({0.5 * (verts[e.first][0] + verts[e.second][0]),
                                 0.5 * (verts[e.first][1] + verts[e.second][1]),
                                 0.5 * (verts[e.first][2] + verts[e.second][2])});
            vertexBEdgeMids[e.first].push_back(id);
            vertexBEdgeMids[e.second].push_back(id);
        }
    }
    // Primal edges: incident cells and boundary faces per edge.
    using EdgeKey = std::pair<std::size_t, std::size_t>;
    std::map<EdgeKey, std::set<std::size_t>> edgeCells, edgeBFaces;
    std::vector<std::vector<EdgeKey>> vertexEdges(verts.size());
    {
        std::set<EdgeKey> allEdges;
        for (std::size_t c = 0; c < ncells; ++c)
            for (const auto& loop : cellFaces[c])
                for (std::size_t i = 0; i + 1 < loop.size(); ++i) {
                    const auto e = std::minmax(loop[i], loop[(i + 1) % loop.size()]);
                    if (e.first == e.second) continue;
                    if (allEdges.insert(e).second) {
                        vertexEdges[e.first].push_back(e);
                        vertexEdges[e.second].push_back(e);
                    }
                    edgeCells[e].insert(c);
                }
        for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
            if (boundaryFaceDual[fi] < 0) continue;
            const auto& loop = pfaces[fi].loop;
            for (std::size_t i = 0; i < loop.size(); ++i)
                edgeBFaces[std::minmax(loop[i], loop[(i + 1) % loop.size()])].insert(fi);
        }
    }
    // Incident cells / boundary faces per primal vertex.
    std::vector<std::vector<std::size_t>> vertexCells(verts.size()), vertexBFaces(verts.size());
    for (std::size_t c = 0; c < ncells; ++c)
        for (const std::size_t vid : cells[c]) vertexCells[vid].push_back(c);
    for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
        if (boundaryFaceDual[fi] < 0) continue;
        std::vector<std::size_t> seen = pfaces[fi].loop;
        std::sort(seen.begin(), seen.end());
        seen.erase(std::unique(seen.begin(), seen.end()), seen.end());
        for (const std::size_t vid : seen) vertexBFaces[vid].push_back(fi);
    }
    // Face centroids for ALL faces (dual vertices for ring walks) and an
    // edge -> incident face index for topological walks around edges.
    std::vector<int> faceDual(pfaces.size(), -1);
    for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
        if (boundaryFaceDual[fi] >= 0) {
            faceDual[fi] = boundaryFaceDual[fi];
            continue;
        }
        Pt cen{0.0, 0.0, 0.0};
        for (const std::size_t vid : pfaces[fi].loop)
            for (int d = 0; d < 3; ++d)
                cen[static_cast<std::size_t>(d)] += verts[vid][static_cast<std::size_t>(d)];
        if (!pfaces[fi].loop.empty())
            for (double& vtx : cen) vtx /= static_cast<double>(pfaces[fi].loop.size());
        faceDual[fi] = static_cast<int>(dualVerts.size());
        dualVerts.push_back(cen);
    }
    std::map<EdgeKey, std::vector<int>> edgeFaceList;
    for (std::size_t fi = 0; fi < pfaces.size(); ++fi) {
        const auto& loop = pfaces[fi].loop;
        for (std::size_t i = 0; i < loop.size(); ++i) {
            const auto e = std::minmax(loop[i], loop[(i + 1) % loop.size()]);
            if (e.first != e.second)
                edgeFaceList[e].push_back(static_cast<int>(fi));
        }
    }
    // Primal boundary vertices themselves become dual vertices: cap chains
    // close through them along boundary edges (no triangular hole at
    // corners where per-plane chains meet).
    std::vector<int> primalDual(verts.size(), -1);
    for (std::size_t v = 0; v < verts.size(); ++v) {
        if (vertexBFaces[v].empty()) continue;
        primalDual[v] = static_cast<int>(dualVerts.size());
        dualVerts.push_back(verts[v]);
    }
    out.cells.reserve(verts.size());
    out.cellFaces.reserve(verts.size());
    // Compact dual vertices: only centroids actually referenced by an
    // emitted dual cell are kept, remapped in first-use order.
    std::vector<Pt> compactVerts;
    std::vector<std::size_t> remap(dualVerts.size(), std::numeric_limits<std::size_t>::max());
    auto emitDualVert = [&](std::size_t id) {
        std::size_t& slot = remap[id];
        if (slot == std::numeric_limits<std::size_t>::max()) {
            slot = compactVerts.size();
            compactVerts.push_back(dualVerts[id]);
        }
        return slot;
    };
    for (std::size_t v = 0; v < verts.size(); ++v) {
        if (vertexCells[v].empty() && vertexBFaces[v].empty()) continue;
        std::set<std::size_t> cellVerts;
        for (const std::size_t c : vertexCells[v]) cellVerts.insert(emitDualVert(c));
        for (const std::size_t fi : vertexBFaces[v])
            cellVerts.insert(emitDualVert(static_cast<std::size_t>(boundaryFaceDual[fi])));
        for (const int midId : vertexBEdgeMids[v])
            cellVerts.insert(emitDualVert(static_cast<std::size_t>(midId)));
        if (primalDual[v] >= 0)
            cellVerts.insert(emitDualVert(static_cast<std::size_t>(primalDual[v])));
        std::vector<std::vector<std::size_t>> faces;
        for (const auto& e : vertexEdges[v]) {
            const std::size_t u = e.first == v ? e.second : e.first;
            // Dual face around edge (v,u): walk cells/faces around the edge
            // topologically (cell -> face -> cell ...). Angular sorting
            // around the axis misorders points at sharp/boundary edges and
            // leaves loop segments unshared; the walk is exact by
            // construction. Angular sort remains as fallback.
            {
                const auto eflIt = edgeFaceList.find(e);
                if (eflIt != edgeFaceList.end() && !eflIt->second.empty()) {
                    const std::vector<int>& flist = eflIt->second;
                    int startFace = flist[0];
                    bool boundaryEdge = false;
                    for (const int fi : flist)
                        if (pfaces[static_cast<std::size_t>(fi)].owners.size() == 1) {
                            startFace = fi;
                            boundaryEdge = true;
                            break;
                        }
                    std::vector<std::size_t> seq;
                    int curFace = startFace;
                    std::size_t prevCell = std::numeric_limits<std::size_t>::max();
                    bool finished = false;
                    // Interior dual faces use cell centroids ONLY (the
                    // standard FV dual ring around the edge). Interleaving
                    // primal face centroids made the ring helical: its
                    // projection self-intersects (bowtie faces, ~4.5k on
                    // the Cylinder case), which downstream tools reject with
                    // "non-manifold triangulation" on CGNS polyhedra.
                    // Boundary-face centroids are kept only as the two
                    // endpoints of a boundary-edge ring (below).
                    if (boundaryEdge)
                        seq.push_back(static_cast<std::size_t>(
                            faceDual[static_cast<std::size_t>(curFace)]));
                    for (std::size_t guard = 0; guard <= flist.size() + 2 && !finished; ++guard) {
                        const auto& owners = pfaces[static_cast<std::size_t>(curFace)].owners;
                        std::size_t nextCell = 0;
                        if (owners.size() == 1) nextCell = owners[0];
                        else if (owners.size() == 2)
                            nextCell = owners[0] == prevCell ? owners[1] : owners[0];
                        else break;
                        seq.push_back(nextCell);
                        int nextFace = -1;
                        for (const int fi2 : flist) {
                            if (fi2 == curFace) continue;
                            const auto& ow = pfaces[static_cast<std::size_t>(fi2)].owners;
                            if (!ow.empty() &&
                                (ow[0] == nextCell || (ow.size() > 1 && ow[1] == nextCell)))
                                nextFace = fi2;
                        }
                        if (nextFace < 0) break;
                        if (nextFace == startFace && !boundaryEdge) { finished = true; break; }
                        if (pfaces[static_cast<std::size_t>(nextFace)].owners.size() == 1) {
                            seq.push_back(static_cast<std::size_t>(
                                faceDual[static_cast<std::size_t>(nextFace)]));
                            const auto mit2 = boundaryEdgeDual.find(e);
                            if (mit2 != boundaryEdgeDual.end())
                                seq.push_back(static_cast<std::size_t>(mit2->second));
                            finished = true;
                            break;
                        }
                        prevCell = nextCell;
                        curFace = nextFace;
                    }
                    if (finished) {
                        std::vector<std::size_t> clean;
                        for (const std::size_t id : seq) {
                            const std::size_t cid = emitDualVert(id);
                            cellVerts.insert(cid);
                            if (clean.empty() || clean.back() != cid) clean.push_back(cid);
                        }
                        if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
                        if (clean.size() >= 3) {
                            faces.push_back(std::move(clean));
                            continue;
                        }
                    }
                }
            }
            // Fallback: angular sort around the edge axis.
            std::set<std::size_t> around;
            const auto itc = edgeCells.find(e);
            if (itc != edgeCells.end())
                for (const std::size_t c : itc->second) around.insert(c);
            const auto itb = edgeBFaces.find(e);
            if (itb != edgeBFaces.end())
                for (const std::size_t fi : itb->second)
                    around.insert(static_cast<std::size_t>(boundaryFaceDual[fi]));
            if (around.size() < 3) continue;
            Pt axis{verts[u][0] - verts[v][0], verts[u][1] - verts[v][1], verts[u][2] - verts[v][2]};
            const double alen = std::sqrt(axis[0] * axis[0] + axis[1] * axis[1] + axis[2] * axis[2]);
            if (!(alen > 0.0)) continue;
            for (double& x : axis) x /= alen; // axis is v->u by construction
            double seedv[3] = {1.0, 0.0, 0.0};
            if (std::abs(axis[0]) > 0.9) { seedv[0] = 0.0; seedv[1] = 1.0; }
            double e1[3] = {axis[1] * seedv[2] - axis[2] * seedv[1],
                            axis[2] * seedv[0] - axis[0] * seedv[2],
                            axis[0] * seedv[1] - axis[1] * seedv[0]};
            const double el = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
            if (!(el > 0.0)) continue;
            for (double& x : e1) x /= el;
            const double e2[3] = {axis[1] * e1[2] - axis[2] * e1[1],
                                  axis[2] * e1[0] - axis[0] * e1[2],
                                  axis[0] * e1[1] - axis[1] * e1[0]};
            const Pt& pa = verts[v];
            const Pt& pb = verts[u];
            const Pt mid{0.5 * (pa[0] + pb[0]), 0.5 * (pa[1] + pb[1]), 0.5 * (pa[2] + pb[2])};
            std::vector<std::pair<double, std::size_t>> ring;
            for (const std::size_t id : around) {
                const Pt& p = dualVerts[id];
                const double du[3] = {p[0] - mid[0], p[1] - mid[1], p[2] - mid[2]};
                const double ang = std::atan2(du[0] * e2[0] + du[1] * e2[1] + du[2] * e2[2],
                                              du[0] * e1[0] + du[1] * e1[1] + du[2] * e1[2]);
                ring.push_back({ang, id});
            }
            std::sort(ring.begin(), ring.end());
            // Boundary edge: insert the edge midpoint between the two
            // boundary-face centroids across the largest angular gap, so
            // cap-face segments to the midpoint are shared here too.
            if (itb != edgeBFaces.end() && itb->second.size() == 2) {
                const auto mit = boundaryEdgeDual.find(e);
                if (mit != boundaryEdgeDual.end() && ring.size() >= 2) {
                    const double twoPi = 2.0 * 3.14159265358979323846;
                    std::size_t bestGap = 0;
                    double bestGapSize = -1.0;
                    for (std::size_t i = 0; i < ring.size(); ++i) {
                        double gap = ring[(i + 1) % ring.size()].first - ring[i].first;
                        if (gap <= 0.0) gap += twoPi;
                        if (gap > bestGapSize) {
                            bestGapSize = gap;
                            bestGap = i;
                        }
                    }
                    ring.insert(ring.begin() + static_cast<long>(bestGap + 1),
                                {0.0, static_cast<std::size_t>(mit->second)});
                }
            }
            std::vector<std::size_t> loop;
            for (const auto& [ang, id] : ring) {
                (void)ang;
                loop.push_back(emitDualVert(id));
            }
            // Drop consecutive duplicates (same dual vertex twice around).
            std::vector<std::size_t> clean;
            for (const std::size_t id : loop)
                if (clean.empty() || clean.back() != id) clean.push_back(id);
            if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
            if (clean.size() >= 3) faces.push_back(std::move(clean));
        }
        // Boundary cap: one polygon per surface vertex through incident
        // boundary-face centroids interleaved with edge midpoints, ordered
        // by walking the surface fan around v (topological order; polar
        // order bowties at sharp edges). The loop is rotated to start at
        // an edge midpoint so Mesh\u2019s fan triangulation does not cut
        // across sharp edges from an arbitrary first vertex.
        bool capWalked = false;
        if (vertexBFaces[v].size() >= 3) {
            std::map<std::size_t, std::vector<std::size_t>> edgeToFaces;
            for (const std::size_t fi : vertexBFaces[v]) {
                const auto& loop = pfaces[fi].loop;
                for (std::size_t i = 0; i < loop.size(); ++i) {
                    if (loop[i] != v) continue;
                    edgeToFaces[loop[(i + 1) % loop.size()]].push_back(fi);
                    edgeToFaces[loop[(i + loop.size() - 1) % loop.size()]].push_back(fi);
                }
            }
            std::vector<std::size_t> walked;
            std::set<std::size_t> visited;
            const std::size_t start = vertexBFaces[v][0];
            std::size_t cur = start;
            std::size_t entered = std::numeric_limits<std::size_t>::max();
            bool ok = true;
            for (std::size_t guard = 0; guard <= vertexBFaces[v].size(); ++guard) {
                if (!visited.insert(cur).second) { ok = (cur == start); break; }
                walked.push_back(static_cast<std::size_t>(boundaryFaceDual[cur]));
                const auto& loop = pfaces[cur].loop;
                std::size_t pos = 0;
                while (pos < loop.size() && loop[pos] != v) ++pos;
                if (pos >= loop.size()) { ok = false; break; }
                const std::size_t nNext = loop[(pos + 1) % loop.size()];
                const std::size_t nPrev = loop[(pos + loop.size() - 1) % loop.size()];
                const std::size_t exitNbr =
                    entered == std::numeric_limits<std::size_t>::max() ? nNext
                    : (entered == nNext ? nPrev : nNext);
                const auto mit = boundaryEdgeDual.find(std::minmax(v, exitNbr));
                if (mit == boundaryEdgeDual.end()) { ok = false; break; }
                walked.push_back(static_cast<std::size_t>(mit->second));
                const auto fit = edgeToFaces.find(exitNbr);
                if (fit == edgeToFaces.end() || fit->second.size() != 2) { ok = false; break; }
                const std::size_t next = fit->second[0] == cur ? fit->second[1] : fit->second[0];
                entered = exitNbr;
                cur = next;
                if (cur == start) { ok = visited.size() == vertexBFaces[v].size(); break; }
            }
            if (ok && visited.size() == vertexBFaces[v].size()) {
                // Split the cap at sharp-edge midpoints (dihedral > 45deg
                // between the faces sharing that boundary edge): each chain
                // between consecutive sharp midpoints lies in one surface
                // region, and its closing segment runs along the sharp edge
                // itself, so no fan triangle cuts across the bend.
                std::map<std::size_t, std::size_t> midNbr; // dual id -> neighbor vertex
                for (const auto& [ek, midId] : boundaryEdgeDual) {
                    if (ek.first == v) midNbr[midId] = ek.second;
                    else if (ek.second == v) midNbr[midId] = ek.first;
                }
                auto faceNormal = [&](std::size_t fi, double nrm[3]) {
                    nrm[0] = nrm[1] = nrm[2] = 0.0;
                    const auto& loop = pfaces[fi].loop;
                    for (std::size_t i = 0; i < loop.size(); ++i) {
                        const Pt& p = verts[loop[i]];
                        const Pt& q = verts[loop[(i + 1) % loop.size()]];
                        nrm[0] += p[1] * q[2] - p[2] * q[1];
                        nrm[1] += p[2] * q[0] - p[0] * q[2];
                        nrm[2] += p[0] * q[1] - p[1] * q[0];
                    }
                    const double nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
                    if (nl > 0.0) for (int d = 0; d < 3; ++d) nrm[d] /= nl;
                    return nl > 0.0;
                };
                std::vector<std::size_t> sharpIdx;
                for (std::size_t i = 0; i < walked.size(); ++i) {
                    const auto nit = midNbr.find(walked[i]);
                    if (nit == midNbr.end()) continue;
                    const auto fit = edgeToFaces.find(nit->second);
                    if (fit == edgeToFaces.end() || fit->second.size() != 2) continue;
                    double n1[3], n2[3];
                    if (!faceNormal(fit->second[0], n1) || !faceNormal(fit->second[1], n2))
                        continue;
                    const double dot = n1[0] * n2[0] + n1[1] * n2[1] + n1[2] * n2[2];
                    if (dot < 0.70710678) sharpIdx.push_back(i); // >45deg: sharp
                }
                auto emitChain = [&](const std::vector<std::size_t>& chain) {
                    std::vector<std::size_t> clean;
                    for (const std::size_t pid : chain) {
                        const std::size_t id = emitDualVert(pid);
                        if (clean.empty() || clean.back() != id) clean.push_back(id);
                    }
                    if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
                    if (clean.size() >= 3) faces.push_back(std::move(clean));
                };
                if (sharpIdx.size() >= 2) {
                    for (std::size_t s = 0; s < sharpIdx.size(); ++s) {
                        const std::size_t i0 = sharpIdx[s];
                        const std::size_t i1 = sharpIdx[(s + 1) % sharpIdx.size()];
                        std::vector<std::size_t> chain;
                        for (std::size_t k = i0;; k = (k + 1) % walked.size()) {
                            chain.push_back(walked[k]);
                            if (k == i1) break;
                        }
                        // Close through the primal vertex itself: segments
                        // (midpoint -> v) along sharp edges are shared with
                        // the neighboring plane's chain, leaving no hole.
                        if (primalDual[v] >= 0)
                            chain.push_back(static_cast<std::size_t>(primalDual[v]));
                        emitChain(chain);
                    }
                    capWalked = true;
                } else {
                    const std::set<int> midSet(vertexBEdgeMids[v].begin(), vertexBEdgeMids[v].end());
                    std::size_t rot = 0;
                    for (std::size_t i = 0; i < walked.size(); ++i)
                        if (midSet.count(static_cast<int>(walked[i]))) { rot = i; break; }
                    std::vector<std::size_t> cap;
                    for (std::size_t k = 0; k < walked.size(); ++k)
                        cap.push_back(emitDualVert(walked[(rot + k) % walked.size()]));
                    std::vector<std::size_t> clean;
                    for (const std::size_t id : cap)
                        if (clean.empty() || clean.back() != id) clean.push_back(id);
                    if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
                    if (clean.size() >= 3) {
                        faces.push_back(std::move(clean));
                        capWalked = true;
                    }
                }
            }
        }
        if (!capWalked && vertexBFaces[v].size() >= 3) {
            double nrm[3] = {0.0, 0.0, 0.0};
            for (const std::size_t fi : vertexBFaces[v]) {
                const auto& loop = pfaces[fi].loop;
                for (std::size_t i = 0; i < loop.size(); ++i) {
                    const Pt& p = verts[loop[i]];
                    const Pt& q = verts[loop[(i + 1) % loop.size()]];
                    nrm[0] += p[1] * q[2] - p[2] * q[1];
                    nrm[1] += p[2] * q[0] - p[0] * q[2];
                    nrm[2] += p[0] * q[1] - p[1] * q[0];
                }
            }
            const double nl = std::sqrt(nrm[0] * nrm[0] + nrm[1] * nrm[1] + nrm[2] * nrm[2]);
            if (nl > 0.0) {
                for (double& x : nrm) x /= nl;
                double seedv[3] = {1.0, 0.0, 0.0};
                if (std::abs(nrm[0]) > 0.9) { seedv[0] = 0.0; seedv[1] = 1.0; }
                double e1[3] = {nrm[1] * seedv[2] - nrm[2] * seedv[1],
                                nrm[2] * seedv[0] - nrm[0] * seedv[2],
                                nrm[0] * seedv[1] - nrm[1] * seedv[0]};
                const double el = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
                if (el > 0.0) {
                    for (double& x : e1) x /= el;
                    const double e2[3] = {nrm[1] * e1[2] - nrm[2] * e1[1],
                                          nrm[2] * e1[0] - nrm[0] * e1[2],
                                          nrm[0] * e1[1] - nrm[1] * e1[0]};
                    std::vector<std::pair<double, std::size_t>> ring;
                    auto pushRing = [&](std::size_t dualId) {
                        const Pt& p = dualVerts[dualId];
                        const double du[3] = {p[0] - verts[v][0], p[1] - verts[v][1], p[2] - verts[v][2]};
                        ring.push_back({std::atan2(du[0] * e2[0] + du[1] * e2[1] + du[2] * e2[2],
                                                   du[0] * e1[0] + du[1] * e1[1] + du[2] * e1[2]),
                                        dualId});
                    };
                    for (const std::size_t fi : vertexBFaces[v])
                        pushRing(static_cast<std::size_t>(boundaryFaceDual[fi]));
                    for (const int midId : vertexBEdgeMids[v])
                        pushRing(static_cast<std::size_t>(midId));
                    std::sort(ring.begin(), ring.end());
                    std::vector<std::size_t> cap;
                    for (const auto& [ang, dualId] : ring) {
                        (void)ang;
                        cap.push_back(emitDualVert(dualId));
                    }
                    std::vector<std::size_t> clean;
                    for (const std::size_t id : cap)
                        if (clean.empty() || clean.back() != id) clean.push_back(id);
                    if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
                    if (clean.size() >= 3) faces.push_back(std::move(clean));
                }
            }
        }
        if (faces.empty()) continue;
        out.cells.push_back(std::vector<std::size_t>(cellVerts.begin(), cellVerts.end()));
        out.cellFaces.push_back(std::move(faces));
    }
    out.verts = std::move(compactVerts);
    return out;
}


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
        const auto cvRow = mesh.cellVertices(c);
        std::vector<std::size_t> key(cvRow.begin(), cvRow.end());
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

    // Remesh the outer domain box as its own surface at the farfield size
    // and seed its points into every fill attempt, so box faces triangulate
    // regularly instead of Delaunay fans from sparse lattice corners. The
    // remeshed shell also carries the union-sizing box field (below):
    // uniform target = hMax (floored at extent/100 so a tiny hMax cannot
    // explode the point budget). When the pipeline already union-remeshed
    // wall+box together it passes the resulting shell via
    // settings.boxSurface and the local remesh is skipped. A failed box
    // remesh simply falls back to lattice-only box coverage.
    std::vector<Pt> boxFillPts;
    // Union sizing: a second size field over the remeshed box shell. The
    // fill spacing is the min of the wall field (distance to the STL wall)
    // and this box field (distance to the nearest box face), so growth is
    // measured from all boundary surfaces, not the wall alone.
    SurfaceMesh boxSurf;
    std::unique_ptr<SizeField> boxField;
    if (settings.remeshBoxFaces) {
        const double boxTarget = std::max(hMax, maxExtent / 100.0);
        bool haveBox = false;
        if (settings.boxSurface && !settings.boxSurface->tris.empty()) {
            // Union remesh already produced the box shell (pipeline path).
            boxSurf = *settings.boxSurface;
            haveBox = true;
        } else {
            // Grid-seeded box shell remeshed at the farfield size.
            SurfaceMesh box = makeBoxShellSurface(boxMn, boxMx, boxTarget);
            SizeFieldLimits blim;
            blim.hMin = boxTarget;
            blim.hMax = boxTarget;
            const SizeField bsizes(box, boxMn, boxMx, blim);
            RemeshLimits rlim;
            rlim.iterations = 16;
            rlim.maxAreaDrift = 2e-2;
            if (remeshSurface(box, bsizes, rlim).ok) {
                boxSurf = box;
                haveBox = true;
            }
        }
        if (haveBox) {
            boxFillPts = boxSurf.verts;
            report.boxFillPoints = boxFillPts.size();
            SizeFieldLimits slim2;
            slim2.hMin = boxTarget;
            slim2.hMax = hMax;
            slim2.volumeGrowthRate =
                settings.sizeField ? settings.sizeField->volumeGrowthRate() : 0.0;
            boxField = std::make_unique<SizeField>(boxSurf, boxMn, boxMx, slim2);
        }
    }
    const TriIndex boxIndex(boxSurf);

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
    std::map<std::array<std::int64_t, 3>, std::vector<Pt>> advGrid;
    bool advActive = false;
    std::vector<double> advCover; // per front vertex: adv-layer coverage depth
    const double advCell = 0.5 * hMax;
    const double growthR = settings.sizeField ? settings.sizeField->growthRate() : 1.2;
    const double minStep = 1e-12 * std::max(maxExtent, 1.0);
    auto desiredSpacing = [&](const Pt& p) {
        double base = hMax;
        if (settings.sizeField) {
            const double fieldSize = settings.sizeField->gradedSizeAt(index.distance(p));
            if (std::isfinite(fieldSize) && fieldSize > 0.0) base = std::min(base, fieldSize);
        }
        if (boxField) {
            const double bf = boxField->gradedSizeAt(boxIndex.distance(p));
            if (std::isfinite(bf) && bf > 0.0) base = std::min(base, bf);
        }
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
        // Front law base is the front edge scale itself, NOT clamped to
        // Base Size: the front is our own remeshed prism top, so its
        // edge length is the realised target scale at the front.
        // Clamping to hMin (Base Size) left a node void shell beyond
        // the front whenever the front was finer than Base Size
        // (measured against a reference mesh: zero nodes 0.5-0.6 from
        // the wall, giant bridging tets, far edges to 12.8 at hMax=10).
        const double h0 = lf;
        const double graded =
            std::isfinite(dist) ? h0 + std::max(0.0, growthR - 1.0) * dist : base;
        return std::max(minStep, std::min(base, graded));
    };
    auto addUnique = [&](Pt p, bool fromBox = false) {
        // Lattice points lying exactly on a box face would compete with
        // the remeshed box points for the hull and triangulate into a
        // scrambled face pattern; suppress only on-plane lattice points
        // (off-plane lattice fills the transition and must stay).
        if (!fromBox && !boxFillPts.empty() && !isBoxCorner(p)) {
            double dBox = std::numeric_limits<double>::infinity();
            for (int d = 0; d < 3; ++d) {
                const auto sd = static_cast<std::size_t>(d);
                dBox = std::min({dBox, p[sd] - boxMn[sd], boxMx[sd] - p[sd]});
            }
            if (dBox <= 1e-7 * maxExtent) return;
        }
        if (!fromBox && advActive) {
            // Suppress lattice points inside the advancing-front coverage
            // region (the adv layers own their swept region; interleaving
            // two point sets there creates slivers).
            if (advActive && !advCover.empty()) {
                const auto [dFcov, ctCov] = frontIndex.distanceAndTriangle(p);
                if (ctCov < frontSurf.tris.size()) {
                    const auto& ft = frontSurf.tris[ctCov];
                    const double dcov = std::max({advCover[ft[0]], advCover[ft[1]], advCover[ft[2]]});
                    if (dFcov < 0.9 * dcov) return;
                }
            }
            if (advActive) {
                const double rad = 0.5 * desiredSpacing(p);
                const std::array<std::int64_t, 3> c0{static_cast<std::int64_t>(std::floor(p[0] / advCell)),
                                                     static_cast<std::int64_t>(std::floor(p[1] / advCell)),
                                                     static_cast<std::int64_t>(std::floor(p[2] / advCell))};
                for (int dx = -1; dx <= 1; ++dx)
                    for (int dy = -1; dy <= 1; ++dy)
                        for (int dz = -1; dz <= 1; ++dz) {
                            const auto it = advGrid.find({c0[0] + dx, c0[1] + dy, c0[2] + dz});
                            if (it == advGrid.end()) continue;
                            for (const Pt& q : it->second) {
                                const double ddx = p[0] - q[0], ddy = p[1] - q[1], ddz = p[2] - q[2];
                                if (ddx * ddx + ddy * ddy + ddz * ddz < rad * rad) return;
                            }
                        }
            }
        }
        if (!fromBox && !boxFillPts.empty() && !isBoxCorner(p)) {
            // Snap near-face lattice points out to a uniform half-spacing
            // layer parallel to the faces: arbitrary near-plane offsets
            // create flat Delaunay tets against the face (whose dual cells
            // are near-degenerate slivers), while a structured first layer
            // keeps the face-adjacent dual cells regular.
            const double sp = desiredSpacing(p);
            for (int d = 0; d < 3; ++d) {
                const auto sd = static_cast<std::size_t>(d);
                const double dLo = p[sd] - boxMn[sd], dHi = boxMx[sd] - p[sd];
                if (dLo < 0.5 * sp && dLo <= dHi) p[sd] = boxMn[sd] + 0.5 * sp;
                else if (dHi < 0.5 * sp) p[sd] = boxMx[sd] - 0.5 * sp;
            }
        }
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
    // Seed the remeshed box-face points (deduplicated against front/lattice
    // points by addUnique; front ids stay first in pts).
    for (const Pt& p : boxFillPts) addUnique(p, true);
    const std::size_t frozenCount = pts.size(); // front + box points: never smoothed

    // Advancing-front interior points: offset layers along front vertex
    // normals with geometric growth (spacing h0, h0*r, h0*r^2, ... from the
    // per-vertex base h0 = mean incident front edge),
    // deduped against neighboring rays, until spacing reaches hMax (the
    // lattice fill then owns the far field; its points near adv points are
    // suppressed in addUnique). Rays that leave the box or cross into the
    // solid/prism side simply stop contributing candidates.
    if (settings.advancingFront) {
        const std::size_t nF = frontSurf.verts.size();
        std::vector<Pt> fnorm(nF, Pt{0.0, 0.0, 0.0});
        std::vector<double> edgeSum(nF, 0.0);
        std::vector<int> edgeCnt(nF, 0);
        std::vector<std::vector<std::uint32_t>> fNbrs(nF);
        for (const auto& tri : frontSurf.tris) {
            const Pt& a = frontSurf.verts[tri[0]];
            const Pt& b = frontSurf.verts[tri[1]];
            const Pt& c = frontSurf.verts[tri[2]];
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
            const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
            for (const std::uint32_t vid : tri) {
                fnorm[vid][0] += nx;
                fnorm[vid][1] += ny;
                fnorm[vid][2] += nz;
            }
            const std::uint32_t es[3][2] = {{tri[0], tri[1]}, {tri[1], tri[2]}, {tri[2], tri[0]}};
            for (const auto& e : es) {
                const Pt& p = frontSurf.verts[e[0]];
                const Pt& q = frontSurf.verts[e[1]];
                const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
                const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
                edgeSum[e[0]] += len;
                edgeCnt[e[0]] += 1;
                edgeSum[e[1]] += len;
                edgeCnt[e[1]] += 1;
                fNbrs[e[0]].push_back(e[1]);
                fNbrs[e[1]].push_back(e[0]);
            }
        }
        std::vector<double> h0v(nF, hMax), hcur(nF, hMax), dcum(nF, 0.0);
        for (std::size_t vi = 0; vi < nF; ++vi) {
            const double nl = std::sqrt(fnorm[vi][0] * fnorm[vi][0] + fnorm[vi][1] * fnorm[vi][1] +
                                        fnorm[vi][2] * fnorm[vi][2]);
            if (nl > 0.0) for (double& x : fnorm[vi]) x /= nl;
            const double avg = edgeCnt[vi] > 0 ? edgeSum[vi] / edgeCnt[vi] : hMax;
            // Per-vertex advancing base = mean incident front edge (see
            // the front-law clamp note in desiredSpacing: clamping to
            // Base Size skipped the first layers past the front).
            h0v[vi] = std::clamp(avg, 1e-12 * std::max(maxExtent, 1.0), hMax);
            hcur[vi] = h0v[vi];
            auto& nbv = fNbrs[vi];
            std::sort(nbv.begin(), nbv.end());
            nbv.erase(std::unique(nbv.begin(), nbv.end()), nbv.end());
        }
        // Orient normals globally toward the fluid seed side (front tri
        // winding is not guaranteed outward from the prism block).
        {
            double orient = 0.0;
            for (std::size_t vi = 0; vi < nF; ++vi) {
                const double dx = frontSurf.verts[vi][0] - seed[0];
                const double dy = frontSurf.verts[vi][1] - seed[1];
                const double dz = frontSurf.verts[vi][2] - seed[2];
                orient += fnorm[vi][0] * dx + fnorm[vi][1] * dy + fnorm[vi][2] * dz;
            }
            if (orient < 0.0)
                for (auto& n : fnorm) for (double& x : n) x = -x;
        }
        std::vector<std::vector<Pt>> layers;
        std::vector<std::vector<char>> layerHas;
        std::vector<double> advAcceptedDcum(nF, 0.0);
        const std::size_t ptsBeforeAdv = pts.size();
        for (int k = 1; k <= 64; ++k) {
            std::vector<Pt> thisLayer(nF);
            std::vector<char> has(nF, 0);
            bool any = false;
            for (std::size_t vi = 0; vi < nF; ++vi) {
                const double nl = std::sqrt(fnorm[vi][0] * fnorm[vi][0] + fnorm[vi][1] * fnorm[vi][1] +
                                            fnorm[vi][2] * fnorm[vi][2]);
                if (!(nl > 0.0)) continue;
                const double hk = hcur[vi];
                if (k > 1 && hk > hMax) continue;
                dcum[vi] += hk;
                hcur[vi] *= growthR;
                Pt q = frontSurf.verts[vi];
                for (int d = 0; d < 3; ++d)
                    q[static_cast<std::size_t>(d)] += fnorm[vi][static_cast<std::size_t>(d)] * dcum[vi];
                bool inBox = true;
                for (int d = 0; d < 3; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    if (q[sd] <= boxMn[sd] || q[sd] >= boxMx[sd]) inBox = false;
                }
                if (!inBox) continue;
                if (solid.inside(q)) continue;
                // Reject rays that cross the front again (concave offsets:
                // inner torus equator rays would otherwise land across the
                // tube). Segment starts on the front at vi, so incident
                // triangles are exempt.
                {
                    const Pt& pa = frontSurf.verts[vi];
                    bool crossed = false;
                    for (const auto& tri : frontSurf.tris) {
                        if (tri[0] == vi || tri[1] == vi || tri[2] == vi) continue;
                        const Pt& A = frontSurf.verts[tri[0]];
                        const Pt& B = frontSurf.verts[tri[1]];
                        const Pt& C = frontSurf.verts[tri[2]];
                        double mn[3] = {std::min({A[0], B[0], C[0]}), std::min({A[1], B[1], C[1]}),
                                        std::min({A[2], B[2], C[2]})};
                        double mx[3] = {std::max({A[0], B[0], C[0]}), std::max({A[1], B[1], C[1]}),
                                        std::max({A[2], B[2], C[2]})};
                        bool overlap = true;
                        for (int d = 0; d < 3; ++d) {
                            const auto sd = static_cast<std::size_t>(d);
                            if (std::max(pa[sd], q[sd]) < mn[d] || std::min(pa[sd], q[sd]) > mx[d])
                                overlap = false;
                        }
                        if (!overlap) continue;
                        const double e1[3] = {B[0] - A[0], B[1] - A[1], B[2] - A[2]};
                        const double e2[3] = {C[0] - A[0], C[1] - A[1], C[2] - A[2]};
                        const double pv[3] = {(q[1] - pa[1]) * e2[2] - (q[2] - pa[2]) * e2[1],
                                              (q[2] - pa[2]) * e2[0] - (q[0] - pa[0]) * e2[2],
                                              (q[0] - pa[0]) * e2[1] - (q[1] - pa[1]) * e2[0]};
                        const double det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
                        if (std::abs(det) < 1e-300) continue;
                        const double inv = 1.0 / det;
                        const double tv[3] = {pa[0] - A[0], pa[1] - A[1], pa[2] - A[2]};
                        const double u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * inv;
                        if (u < 0.0 || u > 1.0) continue;
                        const double qv[3] = {tv[1] * e1[2] - tv[2] * e1[1],
                                              tv[2] * e1[0] - tv[0] * e1[2],
                                              tv[0] * e1[1] - tv[1] * e1[0]};
                        const double vpar =
                            ((q[0] - pa[0]) * qv[0] + (q[1] - pa[1]) * qv[1] +
                             (q[2] - pa[2]) * qv[2]) * inv;
                        if (vpar < 0.0 || u + vpar > 1.0) continue;
                        const double t = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * inv;
                        if (t > 1e-4 && t < 1.0) { crossed = true; break; }
                    }
                    if (crossed) continue;
                }
                const auto [dF, ct] = frontIndex.distanceAndTriangle(q);
                if (ct < frontSurf.tris.size()) {
                    const Pt& fp = frontIndex.closestPoint(q);
                    const auto& ft = frontSurf.tris[ct];
                    const Pt& fa = frontSurf.verts[ft[0]];
                    const Pt& fb = frontSurf.verts[ft[1]];
                    const Pt& fc = frontSurf.verts[ft[2]];
                    const double ux = fb[0] - fa[0], uy = fb[1] - fa[1], uz = fb[2] - fa[2];
                    const double vx = fc[0] - fa[0], vy = fc[1] - fa[1], vz = fc[2] - fa[2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const double side = (q[0] - fp[0]) * nx + (q[1] - fp[1]) * ny +
                                        (q[2] - fp[2]) * nz;
                    if (!(side > 0.0)) continue;
                }
                bool tooClose = false;
                for (const std::uint32_t u : fNbrs[vi]) {
                    for (int kk = k - 1; kk <= k + 1 && !tooClose; ++kk) {
                        if (kk < 1) continue;
                        const Pt* other = nullptr;
                        double hkOther = 0.0;
                        if (kk == k) {
                            if (!has[u]) continue;
                            other = &thisLayer[u];
                            hkOther = h0v[u] * std::pow(growthR, static_cast<double>(kk - 1));
                        } else if (kk - 1 < static_cast<int>(layers.size()) && layerHas[static_cast<std::size_t>(kk - 1)][u]) {
                            other = &layers[static_cast<std::size_t>(kk - 1)][u];
                            hkOther = h0v[u] * std::pow(growthR, static_cast<double>(kk - 1));
                        }
                        if (!other) continue;
                        const double dx = q[0] - (*other)[0], dy = q[1] - (*other)[1],
                                     dz = q[2] - (*other)[2];
                        const double rad = 0.5 * std::max(hk, hkOther);
                        if (dx * dx + dy * dy + dz * dz < rad * rad) tooClose = true;
                    }
                    if (tooClose) break;
                }
                if (tooClose) continue;
                thisLayer[vi] = q;
                has[vi] = 1;
                any = true;
            }
            for (std::size_t vi = 0; vi < nF; ++vi) {
                if (!has[vi]) continue;
                const std::size_t before = pts.size();
                addUnique(thisLayer[vi]);
                if (pts.size() > before) {
                    advAcceptedDcum[vi] = dcum[vi];
                    thisLayer[vi] = pts.back();
                    const Pt& ap = pts.back();
                    advGrid[{static_cast<std::int64_t>(std::floor(ap[0] / advCell)),
                             static_cast<std::int64_t>(std::floor(ap[1] / advCell)),
                             static_cast<std::int64_t>(std::floor(ap[2] / advCell))}]
                        .push_back(ap);
                } else {
                    has[vi] = 0;
                }
            }
            layers.push_back(thisLayer);
            layerHas.push_back(std::move(has));
            if (!any) break;
        }
        report.advFrontPoints = pts.size() - ptsBeforeAdv;
        advActive = !advGrid.empty();
        advCover = advAcceptedDcum;
    }
    if (settings.templateOctree) {
        // Template octree: refine leaves by desired
        // spacing at the leaf centre, balance 2:1, and insert leaf CENTRES
        // as interior points. Centres avoid the dyadic corner degeneracies
        // of lattice-corner placement and grade smoothly with the field.
        double minSpacing = hMax;
        for (const Pt& fv : frontSurf.verts) minSpacing = std::min(minSpacing, desiredSpacing(fv));
        minSpacing = std::max(minSpacing, minStep);
        int maxLevel = 1;
        if (maxExtent > minSpacing) {
            maxLevel = static_cast<int>(std::ceil(std::log2(maxExtent / minSpacing)));
            maxLevel = std::clamp(maxLevel, 1, 20);
        }
        Octree tree(OctreeBox{boxMn, boxMx}, maxLevel);
        tree.refineWhere([&](const Octree::Leaf& l) {
            if (l.level >= maxLevel) return false;
            const auto sz = tree.cellSize(l.level);
            const double leafSize = std::max({sz[0], sz[1], sz[2]});
            return leafSize > desiredSpacing(tree.cellCenter(l));
        });
        tree.balance();
        // Boundary template corners first (hull-defining, like boundary
        // insertion), then interior leaf centres.
        for (const auto& leaf : tree.sortedLeaves()) {
            const auto cmin = tree.cellMin(leaf);
            const auto cmax = tree.cellMax(leaf);
            for (int cx = 0; cx < 2; ++cx)
                for (int cy = 0; cy < 2; ++cy)
                    for (int cz = 0; cz < 2; ++cz) {
                        const Pt corner{cx ? cmax[0] : cmin[0], cy ? cmax[1] : cmin[1],
                                        cz ? cmax[2] : cmin[2]};
                        bool onBoundary = false;
                        for (int d = 0; d < 3; ++d) {
                            const auto sd = static_cast<std::size_t>(d);
                            if (std::abs(corner[sd] - boxMn[sd]) <= 1e-9 * maxExtent ||
                                std::abs(corner[sd] - boxMx[sd]) <= 1e-9 * maxExtent)
                                onBoundary = true;
                        }
                        if (!onBoundary) continue;
                        addUnique(corner);
                        if (budgetExceeded)
                            return fail("prism volume: fill point count exceeds " +
                                        std::to_string(kMaxFillPoints));
                    }
        }
        for (const auto& leaf : tree.sortedLeaves()) {
            addUnique(tree.cellCenter(leaf));
            if (budgetExceeded)
                return fail("prism volume: fill point count exceeds " +
                            std::to_string(kMaxFillPoints));
        }
    } else {
    // Fill points from an octree over the box: a leaf's corners become points,
    // and a cell splits while it is larger than the spacing wanted at its
    // centre. The wanted spacing follows the size field (or hMax), capped by
    // a meshed front-distance law Lf + (r-1)*d (Lf = local front edge length,
    // r = Volume Growth Rate): advancing-front layers growing by ratio r
    // reach spacing Lf + (r-1)*d at distance d from the front, so the
    // spacing grows smoothly away from the front. Without that cap a
    // coarse far field (e.g. the auto domain's) leaves nothing between the
    // fine front and the box corners, and the Delaunay fans needle tets
    // across the gap. (The previous hard-coded 0.8 coefficient was a
    // growth ratio of 1.8 — far steeper than any sane rate.)
    {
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

    // Interior-point smoothing sweeps: probe-Delaunay,
    // move movable lattice points toward their neighbor centroid under
    // guards (stay in the box, outside front/solid, clear of the front,
    // incident tet volumes stay positive), then re-Delaunay. Front and
    // box points are frozen (indices < frozenCount).
    if (settings.smoothIterations > 0 && pts.size() > frozenCount) {
        for (int sweep = 0; sweep < settings.smoothIterations; ++sweep) {
            const auto probe = delaunay3d(pts);
            if (!probe.ok) break;
            std::vector<std::vector<int>> nbrs(pts.size());
            std::vector<std::vector<int>> incident(pts.size());
            const std::uint32_t es[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}};
            for (std::size_t ti = 0; ti < probe.tets.size(); ++ti) {
                const auto& t = probe.tets[ti].v;
                for (const std::uint32_t vid : t) incident[vid].push_back(static_cast<int>(ti));
                for (const auto& e : es) {
                    nbrs[t[e[0]]].push_back(static_cast<int>(t[e[1]]));
                    nbrs[t[e[1]]].push_back(static_cast<int>(t[e[0]]));
                }
            }
            std::size_t moved = 0;
            for (std::size_t pi = frozenCount; pi < pts.size(); ++pi) {
                // Points on the domain boundary define the hull: never move
                // them inward (that shrinks the meshed volume).
                {
                    double dBox = std::numeric_limits<double>::infinity();
                    for (int d = 0; d < 3; ++d) {
                        const auto sd = static_cast<std::size_t>(d);
                        dBox = std::min({dBox, pts[pi][sd] - boxMn[sd], boxMx[sd] - pts[pi][sd]});
                    }
                    if (dBox <= 1e-7 * maxExtent) continue;
                }
                auto& nb = nbrs[pi];
                if (nb.empty()) continue;
                std::sort(nb.begin(), nb.end());
                nb.erase(std::unique(nb.begin(), nb.end()), nb.end());
                Pt cen{0.0, 0.0, 0.0};
                for (const int ni : nb)
                    for (int d = 0; d < 3; ++d)
                        cen[static_cast<std::size_t>(d)] += pts[static_cast<std::size_t>(ni)][static_cast<std::size_t>(d)];
                for (double& x : cen) x /= static_cast<double>(nb.size());
                Pt cand = pts[pi];
                for (int d = 0; d < 3; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    cand[sd] += 0.5 * (cen[sd] - pts[pi][sd]);
                }
                bool inBox = true;
                for (int d = 0; d < 3; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    if (cand[sd] < boxMn[sd] || cand[sd] > boxMx[sd]) inBox = false;
                }
                if (!inBox) continue;
                if (frontClassifier.inside(cand)) continue;
                if (solid.inside(cand) || (inPrismBBox(cand) && prismAccel.contains(cand))) continue;
                const auto [dFront, ct] = frontIndex.distanceAndTriangle(cand);
                // Freeze a generous zone around the front: point movement
                // there destabilizes recovery/classification at the rim.
                if (ct < frontTriMaxEdge.size() && dFront < 2.0 * frontTriMaxEdge[ct]) continue;
                // Stay on the fluid side of the closest front triangle
                // (classification is topological now, so near-front moves
                // are safe as long as they do not cross the front).
                if (ct < frontSurf.tris.size()) {
                    const Pt& fp = frontIndex.closestPoint(cand);
                    const auto& ft = frontSurf.tris[ct];
                    const Pt& fa = frontSurf.verts[ft[0]];
                    const Pt& fb = frontSurf.verts[ft[1]];
                    const Pt& fc = frontSurf.verts[ft[2]];
                    const double ux = fb[0] - fa[0], uy = fb[1] - fa[1], uz = fb[2] - fa[2];
                    const double vx = fc[0] - fa[0], vy = fc[1] - fa[1], vz = fc[2] - fa[2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const double side = (cand[0] - fp[0]) * nx + (cand[1] - fp[1]) * ny +
                                        (cand[2] - fp[2]) * nz;
                    if (!(side > 0.0)) continue;
                }
                const double sp = desiredSpacing(cand);
                bool tooClose = false;
                for (const int ni : nb) {
                    const Pt& q = pts[static_cast<std::size_t>(ni)];
                    const double dx = cand[0] - q[0], dy = cand[1] - q[1], dz = cand[2] - q[2];
                    if (dx * dx + dy * dy + dz * dz < 0.01 * sp * sp) { tooClose = true; break; }
                }
                if (tooClose) continue;
                bool volOk = true;
                for (const int ti : incident[pi]) {
                    const auto& t = probe.tets[static_cast<std::size_t>(ti)].v;
                    Pt tp[4];
                    for (int k = 0; k < 4; ++k)
                        tp[k] = t[static_cast<std::size_t>(k)] == pi ? cand
                                   : pts[t[static_cast<std::size_t>(k)]];
                    if (!(tetVolumeSigned(tp[0], tp[1], tp[2], tp[3]) > 0.0)) {
                        volOk = false;
                        break;
                    }
                }
                if (!volOk) continue;
                pts[pi] = cand;
                ++moved;
            }
            report.smoothedPoints += moved;
            if (moved == 0) break;
        }
    }

    // Skewness-based refinement sweeps: probe-Delaunay the
    // point cloud, insert centroids of the worst-quality tets (worst
    // first, capped per sweep, lowering threshold per level), and repeat.
    // Insertions go back into the point cloud so every sweep re-Delaunays
    // (splitting tets in place would destroy Delaunay quality); front
    // recovery below then runs on the refined cloud as before.
    if (settings.refineLevels > 0) {
        const double thresholds[2] = {0.10, 0.05};
        auto tetQualityPts = [](const std::array<double, 3>& a, const std::array<double, 3>& b,
                                const std::array<double, 3>& c, const std::array<double, 3>& d) {
            const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
            const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
            const double wx = d[0] - a[0], wy = d[1] - a[1], wz = d[2] - a[2];
            const double vol = std::abs(ux * (vy * wz - vz * wy) + uy * (vz * wx - vx * wz) +
                                        uz * (vx * wy - vy * wx)) / 6.0;
            double edge2 = 0.0;
            const std::array<double, 3> p[4] = {a, b, c, d};
            const std::uint32_t es[6][2] = {{0, 1}, {0, 2}, {0, 3}, {1, 2}, {1, 3}, {2, 3}};
            for (const auto& e : es) {
                const double dx = p[e[0]][0] - p[e[1]][0];
                const double dy = p[e[0]][1] - p[e[1]][1];
                const double dz = p[e[0]][2] - p[e[1]][2];
                edge2 += dx * dx + dy * dy + dz * dz;
            }
            return edge2 > 0.0 ? 12.0 * std::pow(3.0 * vol, 2.0 / 3.0) / edge2 : 0.0;
        };
        const int levels = std::min(settings.refineLevels, 2);
        // Points before this index are constrained (front + box seeds):
        // never refine tets touching them — insertions there would fight
        // front recovery and can stall the fill's retry loop.
        std::size_t insertedTotal = 0;
        for (int level = 0; level < levels; ++level) {
            if (pts.size() >= kMaxFillPoints || insertedTotal >= 2000) break;
            const auto probe = delaunay3d(pts);
            if (!probe.ok) break;
            struct Scored {
                double q;
                std::uint32_t ti;
                Pt cen;
            };
            std::vector<Scored> bad;
            bad.reserve(probe.tets.size() / 8 + 64);
            for (std::uint32_t ti = 0; ti < probe.tets.size(); ++ti) {
                const auto& t = probe.tets[ti].v;
                // Tets touching front points are excluded: insertions there
                // fight front recovery (unrecovered triangles on retry).
                // Box-touching tets are allowed (recovery does not involve
                // box faces, and their slivers benefit from insertion).
                if (t[0] < frontSurf.verts.size() || t[1] < frontSurf.verts.size() ||
                    t[2] < frontSurf.verts.size() || t[3] < frontSurf.verts.size())
                    continue;
                const double q = tetQualityPts(probe.points[t[0]], probe.points[t[1]],
                                               probe.points[t[2]], probe.points[t[3]]);
                if (q >= thresholds[level]) continue;
                // Sliver-targeted: front-adjacent tets are included (their
                // centroids are valid interior points; recovery re-runs on
                // the final Delaunay), guarded to the fluid side of the
                // front and outside solid/prism regions.
                Pt cen{0.0, 0.0, 0.0};
                for (const std::uint32_t vid : t)
                    for (int d = 0; d < 3; ++d)
                        cen[static_cast<std::size_t>(d)] +=
                            probe.points[vid][static_cast<std::size_t>(d)] / 4.0;
                if (solid.inside(cen)) continue;
                if (inPrismBBox(cen) && prismAccel.contains(cen)) continue;
                const auto [dFront, ct] = frontIndex.distanceAndTriangle(cen);
                if (ct < frontTriMaxEdge.size() && dFront < 0.35 * frontTriMaxEdge[ct])
                    continue;
                if (ct < frontSurf.tris.size()) {
                    const Pt& fp = frontIndex.closestPoint(cen);
                    const auto& ft = frontSurf.tris[ct];
                    const Pt& fa = frontSurf.verts[ft[0]];
                    const Pt& fb = frontSurf.verts[ft[1]];
                    const Pt& fc = frontSurf.verts[ft[2]];
                    const double ux = fb[0] - fa[0], uy = fb[1] - fa[1], uz = fb[2] - fa[2];
                    const double vx = fc[0] - fa[0], vy = fc[1] - fa[1], vz = fc[2] - fa[2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const double side = (cen[0] - fp[0]) * nx + (cen[1] - fp[1]) * ny +
                                        (cen[2] - fp[2]) * nz;
                    if (!(side > 0.0)) continue;
                }
                bad.push_back({q, ti, cen});
            }
            if (bad.empty()) break;
            std::sort(bad.begin(), bad.end(), [](const Scored& x, const Scored& y) {
                if (x.q != y.q) return x.q < y.q;
                return x.ti < y.ti;
            });
            const std::size_t budget = std::min(kMaxFillPoints - pts.size(), 2000 - insertedTotal);
            const std::size_t cap = std::min({std::max<std::size_t>(64, probe.tets.size() / 16),
                                              bad.size(), budget});
            for (std::size_t k = 0; k < cap; ++k) {
                pts.push_back(bad[k].cen);
                ++report.refinedPoints;
                ++insertedTotal;
            }
            if (cap == 0) break;
        }
        report.points = pts.size();
    }

    // 3. Delaunay fill. Its tie-breaking perturbation is part of the actual
    //    vertex positions, so every fill tet (and the prism top that welds to
    //    the front) is non-degenerate. The prism front is passed as
    //    constrained faces: front points sit first
    //    in `pts`, so each front triangle activates as its third vertex is
    //    inserted and later interior insertions cannot cross it. The flip
    //    recovery in step 5 then only mops up faces that never formed.
    const auto dela = delaunay3d(pts, frontSurf.tris);
    report.frontConstrainedKept = dela.constraintsKept;
    report.frontConstrainedTotal = dela.constraintsTotal;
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
            // Fluid-side test against the closest front triangle (robust
            // near the open front's rim, unlike ray parity): far from the
            // front the tet is fluid unless solid/prism tests say otherwise.
            bool frontFluid = true;
            {
                const auto [dF, ctF] = frontIndex.distanceAndTriangle(c);
                if (ctF < frontSurf.tris.size() && ctF < frontTriMaxEdge.size() &&
                    dF < 2.0 * frontTriMaxEdge[ctF]) {
                    const Pt& fp = frontIndex.closestPoint(c);
                    const auto& ft = frontSurf.tris[ctF];
                    const Pt& fa = frontSurf.verts[ft[0]];
                    const Pt& fb = frontSurf.verts[ft[1]];
                    const Pt& fc = frontSurf.verts[ft[2]];
                    const double ux = fb[0] - fa[0], uy = fb[1] - fa[1], uz = fb[2] - fa[2];
                    const double vx = fc[0] - fa[0], vy = fc[1] - fa[1], vz = fc[2] - fa[2];
                    const double nx = uy * vz - uz * vy, ny = uz * vx - ux * vz, nz = ux * vy - uy * vx;
                    const double side = (c[0] - fp[0]) * nx + (c[1] - fp[1]) * ny +
                                        (c[2] - fp[2]) * nz;
                    frontFluid = side > 0.0;
                    if (!frontFluid) {
                        // Edge-aware guard: when the closest point lies on
                        // (or near) a triangle EDGE - e.g. a fluid tet beside
                        // the lateral wall whose closest front triangle is a
                        // cap triangle at a rim - the single-triangle side
                        // test is ambiguous (the neighbouring face through
                        // that edge would classify it fluid). Trust the
                        // solid/prism containment terms there instead of
                        // dropping the tet (dropped rim tets exposed stray
                        // faces: 36 on the basic cylinder case, no prisms).
                        auto segDist2 = [&](const Pt& a, const Pt& b) {
                            const double ux2 = b[0] - a[0], uy2 = b[1] - a[1], uz2 = b[2] - a[2];
                            const double vx2 = fp[0] - a[0], vy2 = fp[1] - a[1], vz2 = fp[2] - a[2];
                            const double len2 = ux2 * ux2 + uy2 * uy2 + uz2 * uz2;
                            double t = len2 > 0.0 ? (vx2 * ux2 + vy2 * uy2 + vz2 * uz2) / len2 : 0.0;
                            t = std::clamp(t, 0.0, 1.0);
                            const double dx = vx2 - t * ux2, dy = vy2 - t * uy2, dz = vz2 - t * uz2;
                            return dx * dx + dy * dy + dz * dz;
                        };
                        const double edgeTol = 1e-3 * frontTriMaxEdge[ctF];
                        const double minEdge2 =
                            std::min({segDist2(fa, fb), segDist2(fb, fc), segDist2(fc, fa)});
                        if (minEdge2 <= edgeTol * edgeTol) frontFluid = true;
                    }
                }
            }
            outside[ti] = frontFluid &&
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

        // Flood from the seed through tet adjacency WITHOUT crossing
        // constrained faces (front + wall triangles are barriers) and only
        // into outside-classified tets. Barriers stop rim leaks that
        // centroid classification (ray parity against the open prism
        // front) missed; the side-test outside[] above stops leaks through
        // non-barrier faces near the rim.
        std::set<std::array<std::uint32_t, 3>> barrier = front;
        for (const auto& tri : surf.tris) {
            std::array<std::uint32_t, 3> key{static_cast<std::uint32_t>(vt.at(surf.verts[tri[0]])),
                                             static_cast<std::uint32_t>(vt.at(surf.verts[tri[1]])),
                                             static_cast<std::uint32_t>(vt.at(surf.verts[tri[2]]))};
            std::sort(key.begin(), key.end());
            barrier.insert(key);
        }
        (void)outside;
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
                if (barrier.count(key)) continue;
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
    // Final-mesh improve sweeps:
    // interior smoothing + quality edge flips (2-3) on the assembled
    // prism+tet mesh. Prism cells, front vertices and box-boundary
    // vertices are frozen; flips preserve cavity boundary faces (front
    // faces are boundary faces of the tet region and are never flipped
    // away — only interior faces shared by two tets are candidates).
    if (settings.improveIterations > 0) {
        const std::size_t prismCount = report.prismCells;
        auto tetQ = [&](const std::array<std::size_t, 4>& v) {
            const double vol = std::abs(tetVolumeSigned(vt.verts[v[0]], vt.verts[v[1]],
                                                        vt.verts[v[2]], vt.verts[v[3]]));
            double edge2 = 0.0;
            const std::uint32_t es[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
            for (const auto& e : es) {
                const Pt& p = vt.verts[v[e[0]]];
                const Pt& q = vt.verts[v[e[1]]];
                const double dx = p[0]-q[0], dy = p[1]-q[1], dz = p[2]-q[2];
                edge2 += dx*dx + dy*dy + dz*dz;
            }
            return edge2 > 0.0 ? 12.0 * std::pow(3.0 * vol, 2.0 / 3.0) / edge2 : 0.0;
        };
        std::unordered_set<std::uint32_t> frozenVerts;
        for (std::size_t c = 0; c < prismCount && c < cells.size(); ++c)
            for (const std::size_t vid : cells[c]) frozenVerts.insert(static_cast<std::uint32_t>(vid));
        // Front (wall/prism-top) vertices are boundary geometry: freeze
        // them too (in no-prism mode they are in no prism cell).
        for (std::size_t fi = 0; fi < frontSurf.verts.size() && fi < fillPts.size(); ++fi)
            frozenVerts.insert(static_cast<std::uint32_t>(vt.at(fillPts[fi])));
        for (std::size_t vid = 0; vid < vt.verts.size(); ++vid) {
            for (int d = 0; d < 3; ++d) {
                const auto sd = static_cast<std::size_t>(d);
                if (vt.verts[vid][sd] - boxMn[sd] <= 1e-7 * maxExtent ||
                    boxMx[sd] - vt.verts[vid][sd] <= 1e-7 * maxExtent)
                    frozenVerts.insert(static_cast<std::uint32_t>(vid));
            }
        }
        // Empty-circumsphere predicate (lifted 5x5 determinant): point
        // inside the circumsphere of a positively oriented tet.
        auto inCircumsphere = [&](const std::array<std::size_t, 4>& tv, std::size_t pid) {
            Pt tp[4];
            for (int k = 0; k < 4; ++k) tp[k] = vt.verts[tv[static_cast<std::size_t>(k)]];
            const double orient = tetVolumeSigned(tp[0], tp[1], tp[2], tp[3]);
            if (orient == 0.0) return false;
            if (orient < 0.0) std::swap(tp[1], tp[2]);
            const Pt& p = vt.verts[pid];
            double a[5][5];
            const Pt rows[5] = {tp[0], tp[1], tp[2], tp[3], p};
            for (int i = 0; i < 5; ++i) {
                a[i][0] = rows[i][0];
                a[i][1] = rows[i][1];
                a[i][2] = rows[i][2];
                a[i][3] = rows[i][0] * rows[i][0] + rows[i][1] * rows[i][1] + rows[i][2] * rows[i][2];
                a[i][4] = 1.0;
            }
            double det = 1.0;
            for (int col = 0; col < 5; ++col) {
                int piv = col;
                for (int r = col + 1; r < 5; ++r)
                    if (std::abs(a[r][col]) > std::abs(a[piv][col])) piv = r;
                if (std::abs(a[piv][col]) < 1e-300) return false;
                if (piv != col) {
                    for (int k = 0; k < 5; ++k) std::swap(a[col][k], a[piv][k]);
                    det = -det;
                }
                det *= a[col][col];
                for (int r = col + 1; r < 5; ++r) {
                    const double f = a[r][col] / a[col][col];
                    for (int k = col; k < 5; ++k) a[r][k] -= f * a[col][k];
                }
            }
            return det > 0.0;
        };
        const std::uint32_t es6[6][2] = {{0,1},{0,2},{0,3},{1,2},{1,3},{2,3}};
        for (int sweep = 0; sweep < settings.improveIterations; ++sweep) {
            // --- smoothing pass
            std::vector<std::vector<int>> nbrs(vt.verts.size());
            std::vector<std::vector<int>> incident(vt.verts.size());
            for (std::size_t c = prismCount; c < cells.size(); ++c) {
                if (cells[c].size() != 4) continue;
                const auto& cv = cells[c];
                for (int k = 0; k < 4; ++k)
                    incident[cv[static_cast<std::size_t>(k)]].push_back(static_cast<int>(c));
                for (const auto& e : es6) {
                    nbrs[cv[e[0]]].push_back(static_cast<int>(cv[e[1]]));
                    nbrs[cv[e[1]]].push_back(static_cast<int>(cv[e[0]]));
                }
            }
            std::size_t moved = 0;
            for (std::size_t vid = 0; vid < vt.verts.size(); ++vid) {
                if (frozenVerts.count(static_cast<std::uint32_t>(vid))) continue;
                auto& nb = nbrs[vid];
                if (nb.empty()) continue;
                std::sort(nb.begin(), nb.end());
                nb.erase(std::unique(nb.begin(), nb.end()), nb.end());
                Pt cen{0.0, 0.0, 0.0};
                for (const int ni : nb)
                    for (int d = 0; d < 3; ++d)
                        cen[static_cast<std::size_t>(d)] += vt.verts[static_cast<std::size_t>(ni)][static_cast<std::size_t>(d)];
                for (double& x : cen) x /= static_cast<double>(nb.size());
                Pt cand = vt.verts[vid];
                for (int d = 0; d < 3; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    cand[sd] += 0.5 * (cen[sd] - vt.verts[vid][sd]);
                }
                bool okMove = true;
                for (int d = 0; d < 3 && okMove; ++d) {
                    const auto sd = static_cast<std::size_t>(d);
                    if (cand[sd] < boxMn[sd] || cand[sd] > boxMx[sd]) okMove = false;
                }
                if (okMove && solid.inside(cand)) okMove = false;
                if (okMove) {
                    const auto [dF, ct] = frontIndex.distanceAndTriangle(cand);
                    if (ct < frontSurf.tris.size()) {
                        const Pt& fp = frontIndex.closestPoint(cand);
                        const auto& ft = frontSurf.tris[ct];
                        const Pt& fa = frontSurf.verts[ft[0]];
                        const Pt& fb = frontSurf.verts[ft[1]];
                        const Pt& fc = frontSurf.verts[ft[2]];
                        const double ux = fb[0]-fa[0], uy = fb[1]-fa[1], uz = fb[2]-fa[2];
                        const double vx = fc[0]-fa[0], vy = fc[1]-fa[1], vz = fc[2]-fa[2];
                        const double nx = uy*vz-uz*vy, ny = uz*vx-ux*vz, nz = ux*vy-uy*vx;
                        const double side = (cand[0]-fp[0])*nx + (cand[1]-fp[1])*ny + (cand[2]-fp[2])*nz;
                        if (!(side > 0.0)) okMove = false;
                    }
                }
                if (okMove) {
                    const double sp = desiredSpacing(cand);
                    for (const int ni : nb) {
                        const Pt& q = vt.verts[static_cast<std::size_t>(ni)];
                        const double dx = cand[0]-q[0], dy = cand[1]-q[1], dz = cand[2]-q[2];
                        if (dx*dx + dy*dy + dz*dz < 0.01 * sp * sp) { okMove = false; break; }
                    }
                }
                if (okMove) {
                    for (const int ci : incident[vid]) {
                        const auto& cv = cells[static_cast<std::size_t>(ci)];
                        Pt tp[4];
                        for (int k = 0; k < 4; ++k)
                            tp[k] = cv[static_cast<std::size_t>(k)] == vid
                                        ? cand
                                        : vt.verts[cv[static_cast<std::size_t>(k)]];
                        const double before = tetVolumeSigned(vt.verts[cv[0]], vt.verts[cv[1]],
                                                              vt.verts[cv[2]], vt.verts[cv[3]]);
                        const double after = tetVolumeSigned(tp[0], tp[1], tp[2], tp[3]);
                        if (!(before * after > 0.0)) { okMove = false; break; }
                    }
                }
                if (!okMove) continue;
                vt.verts[vid] = cand;
                ++moved;
            }
            // --- quality flip pass (2-3 flips on interior tet faces)
            std::map<std::array<std::size_t, 3>, std::vector<std::size_t>> faceOwners;
            for (std::size_t c = prismCount; c < cells.size(); ++c) {
                if (cells[c].size() != 4) continue;
                const auto& cv = cells[c];
                for (int f = 0; f < 4; ++f) {
                    std::array<std::size_t, 3> key{};
                    int kk = 0;
                    for (int j = 0; j < 4; ++j)
                        if (j != f) key[static_cast<std::size_t>(kk++)] = cv[static_cast<std::size_t>(j)];
                    std::sort(key.begin(), key.end());
                    faceOwners[key].push_back(c);
                }
            }
            std::vector<char> used(cells.size(), 0);
            std::vector<std::vector<std::size_t>> newCells;
            std::vector<std::vector<std::vector<std::size_t>>> newCellFaces;
            std::size_t flips = 0;
            for (const auto& [key, owners] : faceOwners) {
                if (owners.size() != 2) continue;
                const std::size_t c1 = owners[0], c2 = owners[1];
                if (used[c1] || used[c2]) continue;
                std::size_t apex[2] = {0, 0};
                bool bad = false;
                for (int o = 0; o < 2; ++o) {
                    const auto& cv = cells[o == 0 ? c1 : c2];
                    apex[o] = cv[0];
                    for (const auto vid : cv)
                        if (vid != key[0] && vid != key[1] && vid != key[2]) apex[o] = vid;
                }
                if (apex[0] == apex[1]) continue;
                auto qOf = [&](const std::array<std::size_t, 4>& v) { return tetQ(v); };
                std::array<std::size_t, 4> oc1{cells[c1][0], cells[c1][1], cells[c1][2], cells[c1][3]};
                std::array<std::size_t, 4> oc2{cells[c2][0], cells[c2][1], cells[c2][2], cells[c2][3]};
                const double qOld = std::min(qOf(oc1), qOf(oc2));
                const double volOld =
                    std::abs(tetVolumeSigned(vt.verts[oc1[0]], vt.verts[oc1[1]], vt.verts[oc1[2]], vt.verts[oc1[3]])) +
                    std::abs(tetVolumeSigned(vt.verts[oc2[0]], vt.verts[oc2[1]], vt.verts[oc2[2]], vt.verts[oc2[3]]));
                std::array<std::array<std::size_t, 4>, 3> candTets{{
                    {apex[0], apex[1], key[0], key[1]},
                    {apex[0], apex[1], key[1], key[2]},
                    {apex[0], apex[1], key[2], key[0]}}};
                double qNewMin = 1e300, volNew = 0.0;
                for (auto& ct : candTets) {
                    const double v = tetVolumeSigned(vt.verts[ct[0]], vt.verts[ct[1]],
                                                     vt.verts[ct[2]], vt.verts[ct[3]]);
                    if (!(std::abs(v) > 0.0)) bad = true;
                    volNew += std::abs(v);
                    qNewMin = std::min(qNewMin, qOf(ct));
                }
                if (bad) continue;
                if (std::abs(volNew - volOld) > 1e-9 * std::max(1.0, volOld)) continue;
                // Accept quality-improving flips, plus Delaunay-restoring
                // flips (empty-sphere violated across the shared face, a
                // recovery-flip artifact) that do not worsen quality.
                const bool nonDelaunay = inCircumsphere(oc1, apex[1]) || inCircumsphere(oc2, apex[0]);
                if (!(qNewMin > qOld + 1e-12) && !(nonDelaunay && qNewMin >= qOld - 1e-12))
                    continue;
                used[c1] = used[c2] = 1;
                ++flips;
                for (auto ct : candTets) {
                    if (tetVolumeSigned(vt.verts[ct[0]], vt.verts[ct[1]], vt.verts[ct[2]],
                                        vt.verts[ct[3]]) < 0.0)
                        std::swap(ct[2], ct[3]);
                    newCells.push_back({ct[0], ct[1], ct[2], ct[3]});
                    newCellFaces.push_back({{ct[0], ct[2], ct[1]},
                                            {ct[0], ct[1], ct[3]},
                                            {ct[1], ct[2], ct[3]},
                                            {ct[2], ct[0], ct[3]}});
                }
            }
            if (flips > 0) {
                std::vector<std::vector<std::size_t>> rebuiltCells;
                std::vector<std::vector<std::vector<std::size_t>>> rebuiltFaces;
                rebuiltCells.reserve(cells.size() + flips);
                rebuiltFaces.reserve(cellFaces.size() + flips);
                for (std::size_t c = 0; c < prismCount; ++c) {
                    rebuiltCells.push_back(cells[c]);
                    rebuiltFaces.push_back(cellFaces[c]);
                }
                for (std::size_t c = prismCount; c < cells.size(); ++c) {
                    if (used[c]) continue;
                    rebuiltCells.push_back(cells[c]);
                    rebuiltFaces.push_back(cellFaces[c]);
                }
                for (auto& c : newCells) rebuiltCells.push_back(std::move(c));
                for (auto& f : newCellFaces) rebuiltFaces.push_back(std::move(f));
                cells = std::move(rebuiltCells);
                cellFaces = std::move(rebuiltFaces);
                report.tetCells = cells.size() - prismCount;
                report.improvedFlips += flips;
            }
            if (moved == 0 && flips == 0) break;
        }
    }
    if (settings.coreFill == CoreFillMode::Polyhedra) {
        // Dualize the whole primal mesh (prism block included, layering
        // preserved topologically): one polyhedral cell per primal vertex.
        auto dual = dualizeMesh(vt.verts, cells, cellFaces);
        report.tetCells = 0;
        report.prismCells = 0;
        report.truePrismCells = 0;
        report.mixedPrismCells = 0;
        report.polyhedraCells = dual.cells.size();
        vt.verts = std::move(dual.verts);
        cells = std::move(dual.cells);
        cellFaces = std::move(dual.cellFaces);
    }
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
        // Dual polyhedra inscribe boundary caps through face centroids;
        // at sharp edges (box edges/corners, rims) that chords across the
        // edge and legitimately shifts volume by a few percent. Keep the
        // tight gate for tets; dual gets a wider (still bounded) one.
        const double tol = (settings.coreFill == CoreFillMode::Polyhedra ? 6e-2 : 2e-2) *
                           std::max(1.0, expected);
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
    double planeTol = tol;
    if (settings.coreFill == CoreFillMode::Polyhedra) {
        // Dual wall faces are cap polygons through boundary-face centroids,
        // inset from the surface by roughly a face sagitta — allow that.
        double maxFrontEdge = 0.0;
        for (const double e : frontTriMaxEdge) maxFrontEdge = std::max(maxFrontEdge, e);
        wallTol = std::max(wallTol, 0.5 * maxFrontEdge);
        // Dual cap faces at box edges/corners are inset from the planes by
        // a fraction of the box spacing — allow that scale too.
        planeTol = std::max(planeTol, 0.5 * std::max(hMax, maxExtent / 100.0));
    }
    const auto boxPatchNames = resolveBoxPatchNames(settings.boxPatchNames);
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) != std::size_t(-1)) continue;
        const auto& c = mesh.faceCenter(f);
        int best = -1;
        double bestDist = planeTol;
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
            name = boxPatchNames[static_cast<std::size_t>(best)];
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







