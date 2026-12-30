#include "meshgen/surface_halfedge.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numbers>
#include <unordered_map>

namespace meshgen {

namespace {

constexpr double kDegenerateDihedralDeg = 90.0;

// A triangle with an out-of-range vertex index is malformed. Filter it once
// here so incidence, the edge table and normals all agree on the valid
// subset; the old code checked one endpoint but not the other, which could
// leave a dangling edge or an asymmetric feature group.
bool validTriangleIndices(const SurfaceMesh& s, const std::array<std::uint32_t, 3>& t) {
    return t[0] < s.verts.size() && t[1] < s.verts.size() && t[2] < s.verts.size();
}

} // namespace

HalfEdgeIndex::HalfEdgeIndex(const SurfaceMesh& s, const HalfEdgeLimits& lim)
    : lim_(lim) {
    // Keep only well-formed triangles so incidence, edges and normals all
    // agree. A malformed triangle would otherwise be half-inserted (the
    // old code checked one endpoint but not the other) and could produce
    // dangling edges or an asymmetric feature group.
    tris_.reserve(s.tris.size());
    for (const auto& t : s.tris)
        if (validTriangleIndices(s, t)) tris_.push_back(t);
    groupSeen_.assign(tris_.size(), 0);
    vertTris_.assign(s.verts.size(), {});
    // Reserve incidence once: per-half-edge push_back into 40k+ short vectors
    // otherwise reallocates on every growth step (1->2->4->8).
    // ~1.5 edges per triangle; reserving for tris_.size() would rehash
      // on every few edges.
    edges_.reserve(tris_.size() * 3 / 2 + 1);
    {
        std::vector<std::uint32_t> degree(s.verts.size(), 0);
        for (const auto& t : tris_)
            for (int e = 0; e < 3; ++e) ++degree[t[e]];
        for (std::size_t v = 0; v < s.verts.size(); ++v) vertTris_[v].reserve(degree[v]);
    }
    for (std::size_t ti = 0; ti < tris_.size(); ++ti) {
        const auto& t = tris_[ti];
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t a = t[e], b = t[(e + 1) % 3];
            vertTris_[a].push_back(static_cast<std::uint32_t>(ti));
            EdgeInfo& info = edges_[edgeKey(a, b)];
            if (info.count == 0) {
                info.t[0] = static_cast<std::uint32_t>(ti);
                info.count = 1;
            } else if (info.count == 1) {
                info.t[1] = static_cast<std::uint32_t>(ti);
                info.count = 2;
            } else {
                if (info.all.empty()) info.all = {info.t[0], info.t[1]};
                info.all.push_back(static_cast<std::uint32_t>(ti));
                ++info.count;
            }
        }
    }
    // Face normals (zero for a degenerate triangle). tris_ is prefiltered,
    // so every vertex index is in range here.
    normals_.assign(tris_.size(), {0.0, 0.0, 0.0});
    for (std::size_t ti = 0; ti < tris_.size(); ++ti) {
        const auto& t = tris_[ti];
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        normals_[ti] = {uy * vz - uz * vy, uz * vx - ux * vz, ux * vy - uy * vx};
    }
    for (auto& [key, info] : edges_) {
        (void)key;
        const EdgeTris tris = info.tris();
        info.dihedral = 0.0;
        info.feature = tris.size() != 2;
        if (!info.feature) {
            const auto& n1 = normals_[tris[0]];
            const auto& n2 = normals_[tris[1]];
            const double l1 = std::sqrt(n1[0] * n1[0] + n1[1] * n1[1] + n1[2] * n1[2]);
            const double l2 = std::sqrt(n2[0] * n2[0] + n2[1] * n2[1] + n2[2] * n2[2]);
            if (l1 <= 0.0 || l2 <= 0.0) {
                // One adjacent triangle is degenerate, so its normal (and
                // the dihedral) is undefined. Classify the edge as a
                // 90-degree feature: the remesher and prism layers must
                // not merge across a degenerate crease as if it were
                // smooth. This is a conservative policy, not a measured
                // angle.
                info.dihedral = kDegenerateDihedralDeg;
                info.feature = true;
            } else {
                double cs = (n1[0] * n2[0] + n1[1] * n2[1] + n1[2] * n2[2]) / (l1 * l2);
                cs = std::clamp(cs, -1.0, 1.0);
                info.dihedral = std::acos(cs) * 180.0 / std::numbers::pi;
                info.feature = info.dihedral > lim_.featureAngleDeg;
            }
        }
    }
    vertNbrs_.assign(s.verts.size(), {});
    vertFeature_.assign(s.verts.size(), 0);
    for (std::size_t v = 0; v < s.verts.size(); ++v) {
        auto& nbrs = vertNbrs_[v];
        for (const auto ti : vertTris_[v]) {
            // ti is incident to v (it came from vertTris_[v]), so every
            // u != v in ti is an endpoint of an edge (v,u) of ti. Check
            // the feature flag only when u is a new neighbour: an
            // already-added neighbour was checked when it was inserted,
            // which avoids a redundant hash lookup per duplicate
            // adjacency (the same (v,u) can appear in several tris).
            for (const auto u : tris_[ti]) {
                if (u == v) continue;
                const bool newNbr =
                    std::find(nbrs.begin(), nbrs.end(), u) == nbrs.end();
                if (newNbr) nbrs.push_back(u);
                if (newNbr && isFeatureEdge(static_cast<std::uint32_t>(v), u))
                    vertFeature_[v] = 1;
            }
        }
    }
}

std::vector<std::vector<std::uint32_t>> HalfEdgeIndex::vertexNormalGroups(
    std::size_t v) const {
    std::vector<std::vector<std::uint32_t>> groups;
    if (v >= vertTris_.size()) return groups;
    // Timestamped seen-array (member, reused across calls): allocating
    // a fresh tris-sized vector per vertex made this O(V*T) overall.
    if (groupStamp_ == std::numeric_limits<int>::max()) {
        std::fill(groupSeen_.begin(), groupSeen_.end(), 0);
        groupStamp_ = 1;
    }
    const int stamp = ++groupStamp_;
    auto& seen = groupSeen_;
    // edges_ is immutable after construction, so cache the (v,u) incidence
    // once per neighbour for this call (by value: the view points into
    // the index, which is not modified afterwards). The same neighbour
    // can appear in several tris of the fan; the previous by-value
    // edgeTriangles() allocated a vector on every lookup.
    std::unordered_map<std::uint32_t, EdgeTris> edgeCache;
    for (const auto start : vertTris_[v]) {
        if (seen[start] == stamp) continue;
        std::vector<std::uint32_t> group;
        std::vector<std::uint32_t> stack{start};
        seen[start] = stamp;
        while (!stack.empty()) {
            const std::uint32_t ti = stack.back();
            stack.pop_back();
            group.push_back(ti);
            for (const auto u : tris_[ti]) {
                if (u == v || isFeatureEdge(static_cast<std::uint32_t>(v), u)) continue;
                auto it = edgeCache.find(u);
                if (it == edgeCache.end())
                    it = edgeCache.emplace(u, edgeTriangles(static_cast<std::uint32_t>(v), u)).first;
                const EdgeTris& ets = it->second;
                for (const auto tj : ets)
                    if (seen[tj] != stamp) {
                        seen[tj] = stamp;
                        stack.push_back(tj);
                    }
            }
        }
        groups.push_back(std::move(group));
    }
    return groups;
}

} // namespace meshgen
