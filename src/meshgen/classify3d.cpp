#include "meshgen/classify3d.h"

namespace meshgen {

std::array<double, 3> pointTriangleClosestPoint(const std::array<double, 3>& p,
                                                       const std::array<double, 3>& a,
                                                       const std::array<double, 3>& b,
                                                       const std::array<double, 3>& c) {
    auto dist2 = [&p](const std::array<double, 3>& q) {
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return dx * dx + dy * dy + dz * dz;
    };
    std::array<double, 3> best = pointSegmentClosestPoint(p, a, b);
    double best2 = dist2(best);
    for (const auto& e : {std::pair{&b, &c}, std::pair{&c, &a}}) {
        const auto q = pointSegmentClosestPoint(p, *e.first, *e.second);
        const double d2 = dist2(q);
        if (d2 < best2) {
            best2 = d2;
            best = q;
        }
    }
    const double ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const double d00 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    const double d01 = ab[0] * ac[0] + ab[1] * ac[1] + ab[2] * ac[2];
    const double d11 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2];
    const double d20 = ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2];
    const double d21 = ap[0] * ac[0] + ap[1] * ac[1] + ap[2] * ac[2];
    const double denom = d00 * d11 - d01 * d01;
    if (denom > 0.0) {
        const double v = (d11 * d20 - d01 * d21) / denom;
        const double w = (d00 * d21 - d01 * d20) / denom;
        if (v >= 0.0 && w >= 0.0 && v + w <= 1.0) {
            const std::array<double, 3> q{a[0] + v * ab[0] + w * ac[0],
                                          a[1] + v * ab[1] + w * ac[1],
                                          a[2] + v * ab[2] + w * ac[2]};
            if (dist2(q) < best2) best = q;
        }
    }
    return best;
}
std::array<double, 3> pointSegmentClosestPoint(const std::array<double, 3>& p,
                                                      const std::array<double, 3>& a,
                                                      const std::array<double, 3>& b) {
    const double ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const double len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    double t = 0.0;
    if (len2 > 0.0) t = std::clamp((ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2, 0.0, 1.0);
    return {a[0] + t * ab[0], a[1] + t * ab[1], a[2] + t * ab[2]};
}
double pointTriangleDistance2(const std::array<double, 3>& p,
                                     const std::array<double, 3>& a,
                                     const std::array<double, 3>& b,
                                     const std::array<double, 3>& c) {
    const double ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double ac[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double cx = ab[1] * ac[2] - ab[2] * ac[1];
    const double cy = ab[2] * ac[0] - ab[0] * ac[2];
    const double cz = ab[0] * ac[1] - ab[1] * ac[0];
    const double cross2 = cx * cx + cy * cy + cz * cz;
    const double ab2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    const double ac2 = ac[0] * ac[0] + ac[1] * ac[1] + ac[2] * ac[2];
    if (cross2 <= 1e-24 * ab2 * ac2)
        return std::min({pointSegmentDistance2(p, a, b), pointSegmentDistance2(p, b, c),
                         pointSegmentDistance2(p, c, a)});
    const double ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const double d1 = ab[0] * ap[0] + ab[1] * ap[1] + ab[2] * ap[2];
    const double d2 = ac[0] * ap[0] + ac[1] * ap[1] + ac[2] * ap[2];
    if (d1 <= 0.0 && d2 <= 0.0) return ap[0] * ap[0] + ap[1] * ap[1] + ap[2] * ap[2];

    const double bp[3] = {p[0] - b[0], p[1] - b[1], p[2] - b[2]};
    const double d3 = ab[0] * bp[0] + ab[1] * bp[1] + ab[2] * bp[2];
    const double d4 = ac[0] * bp[0] + ac[1] * bp[1] + ac[2] * bp[2];
    if (d3 >= 0.0 && d4 <= d3) return bp[0] * bp[0] + bp[1] * bp[1] + bp[2] * bp[2];

    const double vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0 && d1 >= 0.0 && d3 <= 0.0) {
        if (d1 - d3 == 0.0) return pointSegmentDistance2(p, a, b);
        const double v = d1 / (d1 - d3);
        const double q[3] = {a[0] + v * ab[0], a[1] + v * ab[1], a[2] + v * ab[2]};
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return dx * dx + dy * dy + dz * dz;
    }

    const double cp[3] = {p[0] - c[0], p[1] - c[1], p[2] - c[2]};
    const double d5 = ab[0] * cp[0] + ab[1] * cp[1] + ab[2] * cp[2];
    const double d6 = ac[0] * cp[0] + ac[1] * cp[1] + ac[2] * cp[2];
    if (d6 >= 0.0 && d5 <= d6) return cp[0] * cp[0] + cp[1] * cp[1] + cp[2] * cp[2];

    const double vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0 && d2 >= 0.0 && d6 <= 0.0) {
        if (d2 - d6 == 0.0) return pointSegmentDistance2(p, a, c);
        const double w = d2 / (d2 - d6);
        const double q[3] = {a[0] + w * ac[0], a[1] + w * ac[1], a[2] + w * ac[2]};
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return dx * dx + dy * dy + dz * dz;
    }

    const double va = d3 * d6 - d5 * d4;
    const double denom = va + vb + vc;
    if (std::abs(denom) < 1e-300)
        return std::min({pointSegmentDistance2(p, a, b), pointSegmentDistance2(p, b, c),
                         pointSegmentDistance2(p, c, a)});
    if (va <= 0.0) {
        const double den = (d4 - d3) + (d5 - d6);
        if (den <= 0.0) return std::min({pointSegmentDistance2(p, a, b),
                                         pointSegmentDistance2(p, b, c),
                                         pointSegmentDistance2(p, c, a)});
        const double w = (d4 - d3) / den;
        const double q[3] = {b[0] + w * (c[0] - b[0]), b[1] + w * (c[1] - b[1]),
                             b[2] + w * (c[2] - b[2])};
        const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return dx * dx + dy * dy + dz * dz;
    }

    const double inv = 1.0 / denom;
    const double v = vb * inv, w = vc * inv;
    const double q[3] = {a[0] + ab[0] * v + ac[0] * w, a[1] + ab[1] * v + ac[1] * w,
                         a[2] + ab[2] * v + ac[2] * w};
    const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
    return dx * dx + dy * dy + dz * dz;
}
double pointSegmentDistance2(const std::array<double, 3>& p,
                                    const std::array<double, 3>& a,
                                    const std::array<double, 3>& b) {
    const double ab[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double ap[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
    const double len2 = ab[0] * ab[0] + ab[1] * ab[1] + ab[2] * ab[2];
    double t = 0.0;
    if (len2 > 0.0) t = (ap[0] * ab[0] + ap[1] * ab[1] + ap[2] * ab[2]) / len2;
    t = std::clamp(t, 0.0, 1.0);
    const double dx = ap[0] - t * ab[0], dy = ap[1] - t * ab[1], dz = ap[2] - t * ab[2];
    return dx * dx + dy * dy + dz * dz;
}
bool triBoxOverlap(const std::array<double, 3>& a, const std::array<double, 3>& b,
                          const std::array<double, 3>& c, const std::array<double, 3>& mn,
                          const std::array<double, 3>& mx) {
    const std::array<double, 3> tri[3] = {a, b, c};
    // Fast reject: triangle AABB vs box AABB.
    for (int d = 0; d < 3; ++d) {
        const double lo = std::min({a[d], b[d], c[d]});
        const double hi = std::max({a[d], b[d], c[d]});
        if (hi < mn[d] || lo > mx[d]) return false;
    }
    std::array<double, 3> box[8];
    for (int i = 0; i < 8; ++i)
        box[i] = {(i & 1) ? mx[0] : mn[0], (i & 2) ? mx[1] : mn[1], (i & 4) ? mx[2] : mn[2]};

    using detail::TriBoxSweep;
    const double axes0[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
    for (const auto& ax : axes0)
        if (TriBoxSweep::separated(tri, 3, box, 8, ax)) return false;

    const double e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double e3[3] = {a[0] - c[0], a[1] - c[1], a[2] - c[2]};
    const double edges[3][3] = {{e1[0], e1[1], e1[2]}, {e2[0], e2[1], e2[2]}, {e3[0], e3[1], e3[2]}};
    const double boxEdges[3][3] = {{mx[0] - mn[0], 0, 0}, {0, mx[1] - mn[1], 0}, {0, 0, mx[2] - mn[2]}};
    // Triangle normal axis.
    {
        const double n[3] = {e1[1] * e2[2] - e1[2] * e2[1],
                             e1[2] * e2[0] - e1[0] * e2[2],
                             e1[0] * e2[1] - e1[1] * e2[0]};
        if (TriBoxSweep::separated(tri, 3, box, 8, n)) return false;
    }
    for (const auto& te : edges) {
        for (const auto& be : boxEdges) {
            const double ax[3] = {te[1] * be[2] - te[2] * be[1],
                                  te[2] * be[0] - te[0] * be[2],
                                  te[0] * be[1] - te[1] * be[0]};
            if (ax[0] == 0.0 && ax[1] == 0.0 && ax[2] == 0.0) continue;
            if (TriBoxSweep::separated(tri, 3, box, 8, ax)) return false;
        }
    }
    return true;
}
bool pointInside3D(const SurfaceMesh& s, const std::array<double, 3>& p) {
    return SurfaceClassifier(s).inside(p);
}
WatertightReport watertightReport(const SurfaceMesh& s) {
    WatertightReport rep;
    rep.tris = static_cast<int>(s.tris.size());
    if (!triangleIndicesValid(s)) return rep; // watertight stays false
    // Directed edge records, sorted once: replaces the two std::map tables
    // (edge -> direction counts and edge -> triangles) that dominated this
    // report. dir is +1 when the triangle traverses (lo -> hi).
    struct Rec {
        std::uint64_t key;
        std::uint32_t tri;
        std::int8_t dir;
    };
    std::vector<Rec> recs;
    recs.reserve(s.tris.size() * 3);
    std::vector<std::vector<int>> vertTris(s.verts.size());
    for (int ti = 0; ti < static_cast<int>(s.tris.size()); ++ti) {
        const auto& t = s.tris[static_cast<std::size_t>(ti)];
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double cx = uy * vz - uz * vy;
        const double cy = uz * vx - ux * vz;
        const double cz = ux * vy - uy * vx;
        if (std::sqrt(cx * cx + cy * cy + cz * cz) == 0.0) ++rep.degenerate;
        for (int e = 0; e < 3; ++e) {
            const std::uint32_t u0 = t[static_cast<std::size_t>(e)];
            const std::uint32_t v0 = t[static_cast<std::size_t>((e + 1) % 3)];
            const std::uint32_t lo = std::min(u0, v0), hi = std::max(u0, v0);
            recs.push_back({(static_cast<std::uint64_t>(lo) << 32) | hi,
                            static_cast<std::uint32_t>(ti), static_cast<std::int8_t>(u0 == lo ? 1 : -1)});
        }
        for (int e = 0; e < 3; ++e) vertTris[t[static_cast<std::size_t>(e)]].push_back(ti);
    }
    std::sort(recs.begin(), recs.end(), [](const Rec& x, const Rec& y) { return x.key < y.key; });
    for (std::size_t i = 0; i < recs.size();) {
        std::size_t j = i;
        int fwd = 0, rev = 0;
        for (; j < recs.size() && recs[j].key == recs[i].key; ++j) {
            if (recs[j].dir > 0) ++fwd; else ++rev;
        }
        const int total = fwd + rev;
        if (total == 1) ++rep.openEdges;
        else if (total > 2 || fwd != 1 || rev != 1) ++rep.nonManifoldEdges;
        i = j;
    }
    // Fan-link check: at each vertex, incident triangles linked by shared
    // edges through that vertex must form a single fan.
    std::vector<int> parent;
    auto findRoot = [&](int x) {
        int r = x;
        while (parent[static_cast<std::size_t>(r)] != r) r = parent[static_cast<std::size_t>(r)];
        while (parent[static_cast<std::size_t>(x)] != r) {
            const int nxt = parent[static_cast<std::size_t>(x)];
            parent[static_cast<std::size_t>(x)] = r;
            x = nxt;
        }
        return r;
    };
    auto edgeRange = [&](std::uint64_t key) {
        const auto lo = std::lower_bound(recs.begin(), recs.end(), key,
                                         [](const Rec& r, std::uint64_t k) { return r.key < k; });
        auto hi = lo;
        while (hi != recs.end() && hi->key == key) ++hi;
        return std::make_pair(lo, hi);
    };
    for (std::size_t v = 0; v < vertTris.size(); ++v) {
        const auto& inc = vertTris[v]; // ascending triangle ids
        if (inc.size() <= 1) continue;
        parent.assign(inc.size(), 0);
        for (std::size_t i = 0; i < inc.size(); ++i) parent[i] = static_cast<int>(i);
        for (const int ti : inc) {
            const auto& t = s.tris[static_cast<std::size_t>(ti)];
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t u0 = t[static_cast<std::size_t>(e)];
                const std::uint32_t v0 = t[static_cast<std::size_t>((e + 1) % 3)];
                if (u0 != v && v0 != v) continue; // edge not through v
                const std::uint32_t lo = std::min(u0, v0), hi = std::max(u0, v0);
                const auto [first, last] =
                    edgeRange((static_cast<std::uint64_t>(lo) << 32) | hi);
                const auto self = std::lower_bound(inc.begin(), inc.end(), ti);
                for (auto it = first; it != last; ++it) {
                    const int other = static_cast<int>(it->tri);
                    const auto oit = std::lower_bound(inc.begin(), inc.end(), other);
                    if (oit == inc.end() || *oit != other) continue;
                    const int ra = findRoot(static_cast<int>(self - inc.begin()));
                    const int rb = findRoot(static_cast<int>(oit - inc.begin()));
                    if (ra != rb) parent[static_cast<std::size_t>(ra)] = rb;
                }
            }
        }
        int roots = 0;
        for (std::size_t i = 0; i < inc.size(); ++i)
            if (findRoot(static_cast<int>(i)) == static_cast<int>(i)) ++roots;
        if (roots > 1) ++rep.nonManifoldVerts;
    }
    rep.watertight = rep.tris > 0 && rep.degenerate == 0 && rep.openEdges == 0
                     && rep.nonManifoldEdges == 0 && rep.nonManifoldVerts == 0;
    return rep;
}

double detail::TriBvh::distanceCapped(const std::array<double, 3>& p, double maxDist) const {
    return distanceCappedTri(p, maxDist, nullptr);
}
double detail::TriBvh::distanceCappedTri(const std::array<double, 3>& p, double maxDist,
                                               int* outTri) const {
    if (outTri) *outTri = -1;
    if (nodes_.empty() || !surf_) return std::numeric_limits<double>::infinity();
    const SurfaceMesh& s = *surf_;
    auto aabbDist2 = [&](const Node& node) {
        double d2 = 0.0;
        for (int d = 0; d < 3; ++d) {
            const double dd = std::max({node.mn[static_cast<std::size_t>(d)] - p[static_cast<std::size_t>(d)], 0.0,
                                        p[static_cast<std::size_t>(d)] - node.mx[static_cast<std::size_t>(d)]});
            d2 += dd * dd;
        }
        return d2;
    };
    double limit2 = maxDist * maxDist;
    bool found = false;
    int bestTri = -1;
    // Depth-first branch and bound with a fixed stack (no per-query heap
    // allocation): prune any node whose AABB bound exceeds the cap.
    // Nodes exactly at the cap are still explored so a true distance
    // equal to maxDist is reported exactly, not as +inf.
    int stack[512];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const int ni = stack[--sp];
        const Node& node = nodes_[static_cast<std::size_t>(ni)];
        if (aabbDist2(node) > limit2) continue;
        if (node.left < 0) {
            for (int k = 0; k < node.count; ++k) {
                const auto& t = s.tris[triIds_[static_cast<std::size_t>(node.first + k)]];
                const double d2 = pointTriangleDistance2(p, s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
                if (d2 < limit2 || (d2 == limit2 && !found)) {
                    limit2 = d2;
                    found = true;
                    bestTri = static_cast<int>(triIds_[static_cast<std::size_t>(node.first + k)]);
                }
            }
        } else if (sp < 510) {
            // Explore the nearer child first so the bound tightens early;
            // the far child stays on the stack and is pruned on pop.
            const double dl = aabbDist2(nodes_[static_cast<std::size_t>(node.left)]);
            const double dr = aabbDist2(nodes_[static_cast<std::size_t>(node.right)]);
            if (dl <= dr) {
                stack[sp++] = node.right;
                stack[sp++] = node.left;
            } else {
                stack[sp++] = node.left;
                stack[sp++] = node.right;
            }
        }
    }
    if (outTri) *outTri = bestTri;
    return found ? std::sqrt(limit2) : std::numeric_limits<double>::infinity();
}

void detail::TriBvh::boxCandidates(const std::array<double, 3>& mn,
                                  const std::array<double, 3>& mx,
                                  std::vector<std::uint32_t>& out) const {
    if (nodes_.empty()) return;
    auto overlaps = [&](const Node& node) {
        for (int d = 0; d < 3; ++d) {
            const auto dd = static_cast<std::size_t>(d);
            if (node.mx[dd] < mn[dd] || node.mn[dd] > mx[dd]) return false;
        }
        return true;
    };
    // Depth-first over the fixed tree; the stack depth is bounded by the
    // build's depth cap (<= 41), so 128 slots is ample.
    int stack[128];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const int ni = stack[--sp];
        const Node& node = nodes_[static_cast<std::size_t>(ni)];
        if (!overlaps(node)) continue;
        if (node.left < 0) {
            for (int k = 0; k < node.count; ++k)
                out.push_back(triIds_[static_cast<std::size_t>(node.first + k)]);
        } else {
            stack[sp++] = node.left;
            stack[sp++] = node.right;
        }
    }
}
double detail::TriBvh::closestNonIncident(const std::array<double, 3>& p,
                                               const std::vector<std::uint32_t>& exclude,
                                               double maxDist) const {
    if (nodes_.empty() || !surf_) return std::numeric_limits<double>::infinity();
    const SurfaceMesh& s = *surf_;
    auto aabbDist2 = [&](const Node& node) {
        double d2 = 0.0;
        for (int d = 0; d < 3; ++d) {
            const double dd = std::max({node.mn[static_cast<std::size_t>(d)] - p[static_cast<std::size_t>(d)], 0.0,
                                        p[static_cast<std::size_t>(d)] - node.mx[static_cast<std::size_t>(d)]});
            d2 += dd * dd;
        }
        return d2;
    };
    double limit2 = maxDist * maxDist;
    bool found = false;
    int stack[512];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const int ni = stack[--sp];
        const Node& node = nodes_[static_cast<std::size_t>(ni)];
        if (aabbDist2(node) > limit2) continue;
        if (node.left < 0) {
            for (int k = 0; k < node.count; ++k) {
                const std::uint32_t tid = triIds_[static_cast<std::size_t>(node.first + k)];
                if (std::binary_search(exclude.begin(), exclude.end(), tid)) continue;
                const auto& t = s.tris[tid];
                const double d2 = pointTriangleDistance2(p, s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
                if (d2 < limit2 || (d2 == limit2 && !found)) {
                    limit2 = d2;
                    found = true;
                }
            }
        } else if (sp < 510) {
            stack[sp++] = node.left;
            stack[sp++] = node.right;
        }
    }
    return found ? std::sqrt(limit2) : std::numeric_limits<double>::infinity();
}
double detail::TriBvh::rayDistance(const std::array<double, 3>& p,
                                  const std::array<double, 3>& dir,
                                  const std::set<std::uint32_t>& exclude,
                                  double maxDist) const {
    if (nodes_.empty() || !surf_) return std::numeric_limits<double>::infinity();
    const SurfaceMesh& s = *surf_;
    double best = maxDist;
    bool found = false;
    // Depth-first with a fixed stack: prune a node when the ray misses its
    // box or the box lies beyond the nearest hit so far.
    int stack[256];
    int sp = 0;
    stack[sp++] = 0;
    while (sp > 0) {
        const int ni = stack[--sp];
        const Node& node = nodes_[static_cast<std::size_t>(ni)];
        double tmin = 0.0;
        double tmax = best;
        bool hitBox = true;
        for (int d = 0; d < 3; ++d) {
            const auto sd = static_cast<std::size_t>(d);
            if (dir[sd] == 0.0) {
                if (p[sd] < node.mn[sd] || p[sd] > node.mx[sd]) {
                    hitBox = false;
                    break;
                }
                continue;
            }
            const double inv = 1.0 / dir[sd];
            double t0 = (node.mn[sd] - p[sd]) * inv;
            double t1 = (node.mx[sd] - p[sd]) * inv;
            if (t0 > t1) std::swap(t0, t1);
            tmin = std::max(tmin, t0);
            tmax = std::min(tmax, t1);
            if (tmax < tmin) {
                hitBox = false;
                break;
            }
        }
        if (!hitBox) continue;
        if (node.left < 0) {
            for (int k = 0; k < node.count; ++k) {
                const std::uint32_t tid = triIds_[static_cast<std::size_t>(node.first + k)];
                if (exclude.count(tid)) continue;
                const auto& t = s.tris[tid];
                const auto& a = s.verts[t[0]];
                const auto& b = s.verts[t[1]];
                const auto& c = s.verts[t[2]];
                // Moller-Trumbore, two-sided.
                const double e1[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
                const double e2[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
                const double pv[3] = {dir[1] * e2[2] - dir[2] * e2[1],
                                     dir[2] * e2[0] - dir[0] * e2[2],
                                     dir[0] * e2[1] - dir[1] * e2[0]};
                const double det = e1[0] * pv[0] + e1[1] * pv[1] + e1[2] * pv[2];
                if (std::abs(det) < 1e-300) continue;
                const double invDet = 1.0 / det;
                const double tv[3] = {p[0] - a[0], p[1] - a[1], p[2] - a[2]};
                const double u = (tv[0] * pv[0] + tv[1] * pv[1] + tv[2] * pv[2]) * invDet;
                if (u < 0.0 || u > 1.0) continue;
                const double qv[3] = {tv[1] * e1[2] - tv[2] * e1[1],
                                     tv[2] * e1[0] - tv[0] * e1[2],
                                     tv[0] * e1[1] - tv[1] * e1[0]};
                const double v = (dir[0] * qv[0] + dir[1] * qv[1] + dir[2] * qv[2]) * invDet;
                if (v < 0.0 || u + v > 1.0) continue;
                const double tt = (e2[0] * qv[0] + e2[1] * qv[1] + e2[2] * qv[2]) * invDet;
                if (tt > 1e-12 && tt < best) {
                    best = tt;
                    found = true;
                }
            }
        } else if (sp < 254) {
            stack[sp++] = node.left;
            stack[sp++] = node.right;
        }
    }
    return found ? best : std::numeric_limits<double>::infinity();
}

std::array<double, 3> detail::TriBvh::closestPoint(const std::array<double, 3>& p) const {
    return closestPoint(p, nullptr);
}
std::array<double, 3> detail::TriBvh::closestPoint(const std::array<double, 3>& p,
                                                         int* outTri) const {
    if (nodes_.empty() || !surf_) {
        if (outTri) *outTri = -1;
        return p;
    }
    const SurfaceMesh& s = *surf_;
    auto aabbDist2 = [&](const Node& node) {
        double d2 = 0.0;
        for (int d = 0; d < 3; ++d) {
            const double dd = std::max({node.mn[static_cast<std::size_t>(d)] - p[static_cast<std::size_t>(d)], 0.0,
                                        p[static_cast<std::size_t>(d)] - node.mx[static_cast<std::size_t>(d)]});
            d2 += dd * dd;
        }
        return d2;
    };
    using Item = std::pair<double, int>;
    std::priority_queue<Item, std::vector<Item>, std::greater<Item>> pq;
    pq.push({aabbDist2(nodes_[0]), 0});
    double best2 = std::numeric_limits<double>::infinity();
    std::array<double, 3> best = p;
    int bestTri = -1;
    while (!pq.empty()) {
        const auto [bound, ni] = pq.top();
        pq.pop();
        if (bound >= best2) break;
        const Node& node = nodes_[static_cast<std::size_t>(ni)];
        if (node.left < 0) {
            for (int k = 0; k < node.count; ++k) {
                const auto& t = s.tris[triIds_[static_cast<std::size_t>(node.first + k)]];
                const auto q = pointTriangleClosestPoint(p, s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]);
                const double dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
                const double d2 = dx * dx + dy * dy + dz * dz;
                if (d2 < best2) {
                    best2 = d2;
                    best = q;
                    bestTri = triIds_[static_cast<std::size_t>(node.first + k)];
                }
            }
        } else {
            pq.push({aabbDist2(nodes_[static_cast<std::size_t>(node.left)]), node.left});
            pq.push({aabbDist2(nodes_[static_cast<std::size_t>(node.right)]), node.right});
        }
    }
    if (outTri) *outTri = bestTri;
    return best;
}

} // namespace meshgen
