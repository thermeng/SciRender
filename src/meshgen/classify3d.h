#pragma once

// 3D surface predicates for the mesher: watertight report (counts, no
// early-out), ray-parity point-in-solid classification with degenerate
// -ray fallbacks, triangle/AABB overlap (SAT), and a uniform-grid
// spatial index over triangles.

#include "meshgen/surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <functional>
#include <limits>
#include <map>
#include <queue>
#include <set>
#include <unordered_map>
#include <utility>
#include <vector>

namespace meshgen {

struct WatertightReport {
    int tris = 0;
    int degenerate = 0;
    int openEdges = 0;
    int nonManifoldEdges = 0; // shared by >2 faces, or invalid winding (directed balance != 1+1)
    int nonManifoldVerts = 0; // disjoint triangle fans at one vertex (pinch)
    bool watertight = false;
};

WatertightReport watertightReport(const SurfaceMesh& s);

namespace detail {

// BVH over triangle AABBs for accelerated ray-parity queries.
// Built once per surface (median split on centroids, leaves of <= 8
// triangles); ray traversal prunes whole subtrees by slab test, so a
// classification costs O(log n + hits), never an all-triangles scan.
struct TriBvh {
    struct Node {
        std::array<double, 3> mn{1e300, 1e300, 1e300};
        std::array<double, 3> mx{-1e300, -1e300, -1e300};
        int left = -1, right = -1; // child node indices (-1 = leaf)
        int first = 0, count = 0;  // leaf triangle range in triIds
    };

    TriBvh() = default;
    explicit TriBvh(const SurfaceMesh& s) { build(s); }

    void build(const SurfaceMesh& s) {
        surf_ = &s;
        triIds_.clear();
        for (std::uint32_t i = 0; i < s.tris.size(); ++i) {
            const auto& t = s.tris[i];
            if (t[0] >= s.verts.size() || t[1] >= s.verts.size() || t[2] >= s.verts.size()) continue;
            triIds_.push_back(i);
        }
        nodes_.clear();
        if (!triIds_.empty()) buildRange(0, static_cast<int>(triIds_.size()), 0);
    }

    bool empty() const { return nodes_.empty(); }

    // Ray-parity over BVH-visited triangles only. Sets `degenerate`
    // when a hit is a tie (ray coplanar with a tri, or barycentric on
    // an edge) so callers can retry along another direction.
    bool rayParity(const std::array<double, 3>& p, const std::array<double, 3>& dir,
                   bool& degenerate) const {
        degenerate = false;
        bool inside = false;
        if (nodes_.empty()) return false;
        const SurfaceMesh& s = *surf_;
        double invDir[3];
        for (int d = 0; d < 3; ++d)
            invDir[d] = (dir[d] == 0.0) ? std::numeric_limits<double>::infinity()
                                        : 1.0 / dir[d];
        int stack[256];
        int sp = 0;
        stack[sp++] = 0;
        while (sp > 0) {
            const int ni = stack[--sp];
            const Node& node = nodes_[static_cast<std::size_t>(ni)];
            bool hitBox = true;
            {
                double tmin = 0.0, tmax = 1e300;
                for (int d = 0; d < 3; ++d) {
                    if (dir[d] == 0.0) {
                        if (p[d] < node.mn[d] || p[d] > node.mx[d]) { hitBox = false; break; }
                        continue;
                    }
                    double t0 = (node.mn[d] - p[d]) * invDir[d];
                    double t1 = (node.mx[d] - p[d]) * invDir[d];
                    if (invDir[d] < 0.0) std::swap(t0, t1);
                    tmin = std::max(tmin, t0);
                    tmax = std::min(tmax, t1);
                    if (tmax < tmin) { hitBox = false; break; }
                }
            }
            if (!hitBox) continue;
            if (node.left < 0) {
                for (int k = 0; k < node.count; ++k) {
                    const auto& t = s.tris[triIds_[static_cast<std::size_t>(node.first + k)]];
                    const auto& a = s.verts[t[0]];
                    const auto& b = s.verts[t[1]];
                    const auto& c = s.verts[t[2]];
                    const double e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                    const double e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                    double pvec[3] = {dir[1] * e2[2] - dir[2] * e2[1],
                                      dir[2] * e2[0] - dir[0] * e2[2],
                                      dir[0] * e2[1] - dir[1] * e2[0]};
                    const double det = e1[0] * pvec[0] + e1[1] * pvec[1] + e1[2] * pvec[2];
                    const double len1 = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
                    const double len2 = std::sqrt(e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2]);
                    if (std::abs(det) < 1e-13 * std::max(len1 * len2, 1e-300)) {
                        const double n[3] = {e1[1] * e2[2] - e1[2] * e2[1],
                                             e1[2] * e2[0] - e1[0] * e2[2],
                                             e1[0] * e2[1] - e1[1] * e2[0]};
                        const double nl = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                        if (nl > 0.0) {
                            const double dist =
                                std::abs((p[0] - a[0]) * n[0] + (p[1] - a[1]) * n[1]
                                         + (p[2] - a[2]) * n[2]) / nl;
                            if (dist < 1e-9 * std::max(len1, len2)) degenerate = true;
                        }
                        continue;
                    }
                    const double invDet = 1.0 / det;
                    const double tv[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
                    const double u = (tv[0] * pvec[0] + tv[1] * pvec[1] + tv[2] * pvec[2]) * invDet;
                    if (u < -1e-9 || u > 1.0 + 1e-9) continue;
                    double qvec[3] = {tv[1] * e1[2] - tv[2] * e1[1],
                                      tv[2] * e1[0] - tv[0] * e1[2],
                                      tv[0] * e1[1] - tv[1] * e1[0]};
                    const double v = (dir[0] * qvec[0] + dir[1] * qvec[1] + dir[2] * qvec[2]) * invDet;
                    if (v < -1e-9 || u + v > 1.0 + 1e-9) continue;
                    const double tt = (e2[0] * qvec[0] + e2[1] * qvec[1] + e2[2] * qvec[2]) * invDet;
                    if (!(tt > 1e-11)) {
                        // Origin (nearly) on this facet: a tie — let the
                        // caller retry along another direction.
                        if (std::abs(tt) <= 1e-11) degenerate = true;
                        continue;
                    }
                    if (u < 1e-9 || v < 1e-9 || u + v > 1.0 - 1e-9) degenerate = true;
                    inside = !inside;
                }
            } else {
                if (sp < 254) {
                    stack[sp++] = node.left;
                    stack[sp++] = node.right;
                }
            }
        }
        return inside;
    }

    // Closest point on the indexed surface by branch-and-bound over
    // node AABBs (defined after pointTriangleClosestPoint below).
    std::array<double, 3> closestPoint(const std::array<double, 3>& p) const;
    // Same search, also reporting the id of the closest triangle
    // (UINT32_MAX when the surface is empty). Used to feed a local
    // feature size into the size field.
    std::array<double, 3> closestPoint(const std::array<double, 3>& p, int* outTri) const;

    // Distance to the nearest triangle not listed in `exclude` (sorted ids),
    // capped at maxDist: +inf when nothing is closer. It measures the true
    // gap to the opposite sheet in any direction (no hemisphere filter).
    double closestNonIncident(const std::array<double, 3>& p,
                              const std::vector<std::uint32_t>& exclude,
                              double maxDist) const;

    // Distance from p along `dir` (unit length) to the nearest triangle hit,
    // capped at maxDist; +inf when nothing is hit. Triangles listed in
    // `exclude` are ignored. Used by boundary-layer extrusion to measure the
    // room available before the stack reaches another wall.
    double rayDistance(const std::array<double, 3>& p, const std::array<double, 3>& dir,
                       const std::set<std::uint32_t>& exclude, double maxDist) const;

    // Distance to the surface, capped: returns +inf when the true
    // distance exceeds maxDist (branch-and-bound stops at the cap, so
    // far queries stay cheap). Hot paths that only compare against a
    // threshold use this instead of exact distance.
    double distanceCapped(const std::array<double, 3>& p, double maxDist) const;

    // Appends every triangle whose AABB overlaps [mn, mx], each exactly once.
    // Broad phase for box queries (self-intersection counts): O(log T + hits)
    // regardless of how uneven the triangle sizes are.
    void boxCandidates(const std::array<double, 3>& mn, const std::array<double, 3>& mx,
                       std::vector<std::uint32_t>& out) const;

    // Same capped distance and the id of the closest triangle in one
    // traversal (outTri = -1 when nothing lies within maxDist). Equivalent to
    // distanceCapped followed by closestPoint(p, &tri) but with one BVH walk;
    // the size field needs both the distance and the triangle locally.
    double distanceCappedTri(const std::array<double, 3>& p, double maxDist,
                             int* outTri) const;

  private:
    int buildRange(int first, int count, int depth) {
        const int idx = static_cast<int>(nodes_.size());
        nodes_.push_back(Node{});
        const SurfaceMesh& s = *surf_;
        Node& node = nodes_.back();
        std::array<double, 3> cMn{1e300, 1e300, 1e300}, cMx{-1e300, -1e300, -1e300};
        for (int k = 0; k < count; ++k) {
            const auto& t = s.tris[triIds_[static_cast<std::size_t>(first + k)]];
            for (int vi = 0; vi < 3; ++vi) {
                const auto& v = s.verts[t[vi]];
                for (int d = 0; d < 3; ++d) {
                    node.mn[d] = std::min(node.mn[d], v[d]);
                    node.mx[d] = std::max(node.mx[d], v[d]);
                }
            }
            const auto& a = s.verts[t[0]];
            const auto& b = s.verts[t[1]];
            const auto& c = s.verts[t[2]];
            for (int d = 0; d < 3; ++d) {
                const double cen = (a[d] + b[d] + c[d]) / 3.0;
                cMn[d] = std::min(cMn[d], cen);
                cMx[d] = std::max(cMx[d], cen);
            }
        }
        if (count <= 8 || depth > 40) {
            node.first = first;
            node.count = count;
            return idx;
        }
        int axis = 0;
        for (int d = 1; d < 3; ++d)
            if (cMx[d] - cMn[d] > cMx[axis] - cMn[axis]) axis = d;
        const int mid = first + count / 2;
        std::nth_element(triIds_.begin() + first, triIds_.begin() + mid, triIds_.begin() + first + count,
                         [&](std::uint32_t x, std::uint32_t y) {
                             const auto& tx = s.tris[x];
                             const auto& ty = s.tris[y];
                             const double cx = (s.verts[tx[0]][axis] + s.verts[tx[1]][axis]
                                                + s.verts[tx[2]][axis]);
                             const double cy = (s.verts[ty[0]][axis] + s.verts[ty[1]][axis]
                                                + s.verts[ty[2]][axis]);
                             return cx < cy;
                         });
        const int left = buildRange(first, mid - first, depth + 1);
        const int right = buildRange(mid, first + count - mid, depth + 1);
        nodes_[static_cast<std::size_t>(idx)].left = left;
        nodes_[static_cast<std::size_t>(idx)].right = right;
        return idx;
    }

    const SurfaceMesh* surf_ = nullptr;
    std::vector<std::uint32_t> triIds_;
    std::vector<Node> nodes_;
};

struct TriBoxSweep {
    // Projection interval of a point set on an axis.
    static std::pair<double, double> project(const std::array<double, 3>* pts, int n,
                                             const double axis[3]) {
        double lo = 1e300, hi = -1e300;
        for (int i = 0; i < n; ++i) {
            const double d = pts[i][0] * axis[0] + pts[i][1] * axis[1] + pts[i][2] * axis[2];
            lo = std::min(lo, d);
            hi = std::max(hi, d);
        }
        return {lo, hi};
    }
    static bool separated(const std::array<double, 3>* a, int na,
                          const std::array<double, 3>* b, int nb, const double axis[3]) {
        const auto pa = project(a, na, axis);
        const auto pb = project(b, nb, axis);
        return pa.second < pb.first || pb.second < pa.first; // tangent counts as overlap
    }
};

} // namespace detail

// Point-in-solid classifier with a BVH built once per surface.
// Preferred entry point for repeated queries (octree classification,
// clipping probes): construction is O(n log n), each query prunes by
// BVH traversal instead of scanning every triangle.
class SurfaceClassifier {
  public:
    explicit SurfaceClassifier(const SurfaceMesh& s) : bvh_(s) {}

    bool inside(const std::array<double, 3>& p) const {
        const std::array<double, 3> dirs[4] = {{{1.0, 0.0, 0.0}},
                                               {{0.0, 1.0, 0.0}},
                                               {{0.0, 0.0, 1.0}},
                                               {{0.7206, 0.2675, 0.6422}}}; // generic fallback
        bool last = false;
        for (const auto& dir : dirs) {
            bool degenerate = false;
            last = bvh_.rayParity(p, dir, degenerate);
            if (!degenerate) return last;
        }
        return last; // every direction tied: last result, still deterministic
    }

    // Capped distance to the indexed surface; +inf when the true distance
    // exceeds maxDist (or the surface is empty). Used for proximity refusals.
    double distanceCapped(const std::array<double, 3>& p, double maxDist) const {
        return bvh_.distanceCapped(p, maxDist);
    }

  private:
    detail::TriBvh bvh_;
};

// One-off convenience wrapper (rebuilds the BVH per call — prefer
// SurfaceClassifier for repeated queries).
bool pointInside3D(const SurfaceMesh& s, const std::array<double, 3>& p);

bool triBoxOverlap(const std::array<double, 3>& a, const std::array<double, 3>& b,
                          const std::array<double, 3>& c, const std::array<double, 3>& mn,
                          const std::array<double, 3>& mx);

// Squared distance from a point to a segment [a,b].
double pointSegmentDistance2(const std::array<double, 3>& p,
                                    const std::array<double, 3>& a,
                                    const std::array<double, 3>& b);

// Squared distance from a point to a triangle (closest-point form, after
// Real-Time Collision Detection, Ericson §5.1.5). Degenerate triangles
// (zero area, e.g. a repeated vertex) fall back to their edges: the region
// tests below assume a non-degenerate triangle and misreport the distance
// to a collapsed edge. The relative threshold also keeps a needle triangle
// out of the barycentric division.
double pointTriangleDistance2(const std::array<double, 3>& p,
                                     const std::array<double, 3>& a,
                                     const std::array<double, 3>& b,
                                     const std::array<double, 3>& c);

// Closest point on a segment [a,b].
std::array<double, 3> pointSegmentClosestPoint(const std::array<double, 3>& p,
                                                      const std::array<double, 3>& a,
                                                      const std::array<double, 3>& b);

// Closest point on a triangle by candidate features: the face-interior
// projection when its barycentric coordinates lie inside, else the nearest
// edge point. Degenerate triangles resolve to the nearest edge point.
std::array<double, 3> pointTriangleClosestPoint(const std::array<double, 3>& p,
                                                       const std::array<double, 3>& a,
                                                       const std::array<double, 3>& b,
                                                       const std::array<double, 3>& c);






class TriIndex {
  public:
    // The index borrows the surface; it must not outlive it.
    explicit TriIndex(const SurfaceMesh& s) : surf_(&s), bvh_(s) {}

    // Broad-phase candidates: every triangle whose AABB overlaps the box,
    // each exactly once. Callers run exact per-triangle tests afterwards.
    std::vector<std::uint32_t> candidates(const std::array<double, 3>& mn,
                                          const std::array<double, 3>& mx) const {
        std::vector<std::uint32_t> out;
        bvh_.boxCandidates(mn, mx, out);
        return out;
    }

    // Closest point on the indexed surface by BVH branch-and-bound
    // (the previous expanding-box search degenerated into scanning
    // every triangle for far queries). Returns p when empty.
    std::array<double, 3> closestPoint(const std::array<double, 3>& p) const {
        if (!surf_ || bvh_.empty()) return p;
        return bvh_.closestPoint(p);
    }

    // Id of the closest triangle, or UINT32_MAX when the surface is empty.
    // Convenience accessor; hot paths that need the distance as well use
    // distanceCappedWithTriangle instead of a second traversal.
    std::uint32_t closestTriangle(const std::array<double, 3>& p) const {
        if (!surf_ || bvh_.empty()) return UINT32_MAX;
        int tri = -1;
        bvh_.closestPoint(p, &tri);
        return tri >= 0 ? static_cast<std::uint32_t>(tri) : UINT32_MAX;
    }

    // Closest distance and the closest triangle id in ONE traversal, and
    // bit-identical to calling closestTriangle() and distance() separately
    // (same best triangle, same distance formula). The prism fill
    // candidate filter calls both for every lattice point, so it was paying
    // for two full BVH walks per point.
    std::pair<double, std::uint32_t> distanceAndTriangle(const std::array<double, 3>& p) const {
        if (!surf_ || bvh_.empty())
            return {std::numeric_limits<double>::infinity(), UINT32_MAX};
        int tri = -1;
        const auto q = bvh_.closestPoint(p, &tri);
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return {std::sqrt(dx * dx + dy * dy + dz * dz),
                tri >= 0 ? static_cast<std::uint32_t>(tri) : UINT32_MAX};
    }

    // Distance from p to the indexed surface; +inf when empty.
    double distance(const std::array<double, 3>& p) const {
        if (!surf_ || bvh_.empty())
            return std::numeric_limits<double>::infinity();
        const auto q = closestPoint(p);
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    }

    // Capped distance: +inf when the true distance exceeds maxDist.
    double distanceCapped(const std::array<double, 3>& p, double maxDist) const {
        if (!surf_ || bvh_.empty()) return std::numeric_limits<double>::infinity();
        return bvh_.distanceCapped(p, maxDist);
    }

    // Capped distance plus the closest triangle id in one traversal
    // (UINT32_MAX when nothing is within maxDist or the surface is empty).
    double distanceCappedWithTriangle(const std::array<double, 3>& p, double maxDist,
                                      std::uint32_t* outTri) const {
        if (outTri) *outTri = UINT32_MAX;
        if (!surf_ || bvh_.empty()) return std::numeric_limits<double>::infinity();
        int tri = -1;
        const double d = bvh_.distanceCappedTri(p, maxDist, &tri);
        if (outTri && tri >= 0) *outTri = static_cast<std::uint32_t>(tri);
        return d;
    }

    // Capped distance to the nearest triangle not in `exclude` (sorted ids).
    double closestNonIncident(const std::array<double, 3>& p,
                              const std::vector<std::uint32_t>& exclude,
                              double maxDist) const {
        if (!surf_ || bvh_.empty()) return std::numeric_limits<double>::infinity();
        return bvh_.closestNonIncident(p, exclude, maxDist);
    }

    // Distance along `dir` (unit) to the nearest triangle hit, capped at
    // maxDist (+inf when nothing is hit); `exclude` (sorted ids) is skipped.
    double rayDistance(const std::array<double, 3>& p, const std::array<double, 3>& dir,
                       const std::set<std::uint32_t>& exclude, double maxDist) const {
        if (!surf_ || bvh_.empty()) return std::numeric_limits<double>::infinity();
        return bvh_.rayDistance(p, dir, exclude, maxDist);
    }

  private:
    const SurfaceMesh* surf_ = nullptr;
    detail::TriBvh bvh_;
};

} // namespace meshgen
