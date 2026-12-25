#pragma once

// Half-edge adjacency over a triangle surface: vertex/edge incidence and
// feature edges (dihedral deviation above a limit). Built once in O(n)
// with hash maps; the remesher rebuilds it between phases instead of
// doing dynamic connectivity surgery.

#include "meshgen/surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <numbers>
#include <unordered_map>
#include <utility>
#include <vector>

namespace meshgen {

struct HalfEdgeLimits {
    double featureAngleDeg = 45.0; // dihedral deviation from flat
};

class HalfEdgeIndex {
  public:
    // Thread safety: construction and the const accessors that do not use the
    // traversal cache (nVerts/nTris/vertexTriangles/vertexNeighbours/
    // isFeatureEdge/dihedralDeg) are safe for concurrent reads.
    // vertexNormalGroups mutates the mutable groupSeen_/groupStamp_ cache, so
    // concurrent calls on the same instance race; serialize such calls or use
    // one instance per thread.
    explicit HalfEdgeIndex(const SurfaceMesh& s, const HalfEdgeLimits& lim = {});

    std::size_t nVerts() const { return vertTris_.size(); }
    std::size_t nTris() const { return tris_.size(); }

    const std::vector<std::uint32_t>& vertexTriangles(std::size_t v) const {
        static const std::vector<std::uint32_t> empty;
        return v < vertTris_.size() ? vertTris_[v] : empty;
    }

    // Returns a reference stable for the lifetime of the index (edges_ is not
    // modified after construction); callers must not hold it across a
    // mutation (the class has none). A static empty vector is returned for
    // absent edges.
    const std::vector<std::uint32_t>& edgeTriangles(std::uint32_t a, std::uint32_t b) const {
        static const std::vector<std::uint32_t> empty;
        const auto it = edges_.find(edgeKey(a, b));
        return it == edges_.end() ? empty : it->second.tris;
    }

    const std::vector<std::uint32_t>& vertexNeighbours(std::size_t v) const {
        static const std::vector<std::uint32_t> empty;
        return v < vertNbrs_.size() ? vertNbrs_[v] : empty;
    }

    bool isFeatureEdge(std::uint32_t a, std::uint32_t b) const {
        const auto it = edges_.find(edgeKey(a, b));
        return it != edges_.end() && it->second.feature;
    }

    bool isFeatureVertex(std::size_t v) const {
        return v < vertFeature_.size() && vertFeature_[v] != 0;
    }

    double dihedralDeg(std::uint32_t a, std::uint32_t b) const {
        const auto it = edges_.find(edgeKey(a, b));
        return it == edges_.end() ? 0.0 : it->second.dihedral;
    }

    // Incident triangles grouped by connectivity across non-feature edges
    // incident to v: one group at a smooth vertex, one per face fan at a
    // feature vertex.
    // Not safe for concurrent calls on the same instance: the traversal cache
    // below is mutable (see the class comment).
    std::vector<std::vector<std::uint32_t>> vertexNormalGroups(std::size_t v) const;

  private:
    struct EdgeInfo {
        std::vector<std::uint32_t> tris;
        double dihedral = 0.0;
        bool feature = false;
    };

    static std::uint64_t edgeKey(std::uint32_t a, std::uint32_t b) {
        const std::uint32_t lo = std::min(a, b), hi = std::max(a, b);
        return (static_cast<std::uint64_t>(lo) << 32) | hi;
    }

    HalfEdgeLimits lim_;
    std::vector<std::array<std::uint32_t, 3>> tris_;
    mutable std::vector<int> groupSeen_;
    mutable int groupStamp_ = 1;
    std::vector<std::array<double, 3>> normals_;
    std::unordered_map<std::uint64_t, EdgeInfo> edges_;
    std::vector<std::vector<std::uint32_t>> vertTris_;
    std::vector<std::vector<std::uint32_t>> vertNbrs_;
    std::vector<char> vertFeature_;
};

} // namespace meshgen
