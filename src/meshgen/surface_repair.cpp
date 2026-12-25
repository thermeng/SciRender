#include "meshgen/surface_repair.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {
RepairReport repairSurface(SurfaceMesh& surface, const RepairLimits& limits ) {
    using namespace repair_detail;
    RepairReport rep;
    if (!triangleIndicesValid(surface)) {
        rep.summary = "invalid triangle indices";
        return rep;
    }
    const double diag = bboxDiagonal(surface);
    const double weldTol = limits.weldRelTol * diag;

    // 1. Weld coincident vertices through a quantised grid. Representatives
    //    are searched in the 27 neighbouring buckets too: a pair of
    //    coincident vertices straddling a bucket boundary would otherwise
    //    never weld.
    if (weldTol > 0.0 && !surface.verts.empty()) {
        std::unordered_map<VertexKey, std::vector<std::uint32_t>, VertexKeyHash> buckets;
        buckets.reserve(surface.verts.size());
        std::vector<std::uint32_t> remap(surface.verts.size());
        std::vector<std::array<double, 3>> welded;
        welded.reserve(surface.verts.size());
        auto cellKey = [&](const std::array<double, 3>& v) {
            return VertexKey{static_cast<std::int64_t>(std::llround(v[0] / weldTol)),
                             static_cast<std::int64_t>(std::llround(v[1] / weldTol)),
                             static_cast<std::int64_t>(std::llround(v[2] / weldTol))};
        };
        for (std::size_t i = 0; i < surface.verts.size(); ++i) {
            const auto& v = surface.verts[i];
            const VertexKey key = cellKey(v);
            std::uint32_t best = UINT32_MAX;
            double bestD2 = weldTol * weldTol;
            for (int dx = -1; dx <= 1; ++dx)
                for (int dy = -1; dy <= 1; ++dy)
                    for (int dz = -1; dz <= 1; ++dz) {
                        const auto it = buckets.find({key.x + dx, key.y + dy, key.z + dz});
                        if (it == buckets.end()) continue;
                        for (const auto rid : it->second) {
                            const auto& rv = welded[rid];
                            const double ddx = rv[0] - v[0], ddy = rv[1] - v[1], ddz = rv[2] - v[2];
                            const double d2 = ddx * ddx + ddy * ddy + ddz * ddz;
                            if (d2 <= bestD2) {
                                bestD2 = d2;
                                best = rid;
                            }
                        }
                    }
            if (best != UINT32_MAX) {
                remap[i] = best;
                continue;
            }
            const auto id = static_cast<std::uint32_t>(welded.size());
            buckets[key].push_back(id);
            remap[i] = id;
            welded.push_back(v);
        }
        rep.weldedVertices = surface.verts.size() - welded.size();
        surface.verts = std::move(welded);
        for (auto& t : surface.tris) {
            t = {remap[t[0]], remap[t[1]], remap[t[2]]};
        }
    }

    // 2. Drop triangles with a repeated index, zero/tiny area, or the same
    //    vertex triple as an earlier triangle (a duplicated face breaks edge
    //    manifoldness just as badly as a hole).
    {
        const double areaTol = weldTol * weldTol;
        std::vector<std::array<std::uint32_t, 3>> kept;
        kept.reserve(surface.tris.size());
        std::map<std::array<std::uint32_t, 3>, int> seen;
        for (const auto& t : surface.tris) {
            if (t[0] == t[1] || t[1] == t[2] || t[0] == t[2]) {
                ++rep.removedDegenerate;
                continue;
            }
            std::array<std::uint32_t, 3> sorted{t[0], t[1], t[2]};
            std::sort(sorted.begin(), sorted.end());
            if (seen.count(sorted) != 0) {
                ++rep.removedDegenerate;
                continue;
            }
            std::array<double, 3> a{}, b{}, c{};
            for (int d = 0; d < 3; ++d) {
                a[static_cast<std::size_t>(d)] = surface.verts[t[0]][static_cast<std::size_t>(d)];
                b[static_cast<std::size_t>(d)] = surface.verts[t[1]][static_cast<std::size_t>(d)];
                c[static_cast<std::size_t>(d)] = surface.verts[t[2]][static_cast<std::size_t>(d)];
            }
            if (triangleArea(a, b, c) <= areaTol) {
                ++rep.removedDegenerate;
                continue;
            }
            seen.emplace(sorted, 1);
            kept.push_back(t);
        }
        surface.tris = std::move(kept);
    }

    // 3. Make the winding consistent across shared edges, then give every
    //    closed component an outward (positive-volume) orientation.
    if (!surface.tris.empty()) {
        using Edge = std::pair<std::uint32_t, std::uint32_t>;
        struct DirectedUse {
            std::size_t tri;
            int dir; // +1 when the triangle runs min -> max, -1 otherwise
        };
        std::map<Edge, std::vector<DirectedUse>> edges;
        for (std::size_t i = 0; i < surface.tris.size(); ++i) {
            const auto& t = surface.tris[i];
            for (int e = 0; e < 3; ++e) {
                const auto u = t[static_cast<std::size_t>(e)];
                const auto v = t[static_cast<std::size_t>((e + 1) % 3)];
                const Edge key{std::min(u, v), std::max(u, v)};
                edges[key].push_back({i, u == key.first ? 1 : -1});
            }
        }

        const auto nTris = surface.tris.size();
        std::vector<int> comp(nTris, -1);
        std::vector<char> flip(nTris, 0);
        int nComp = 0;
        std::vector<std::size_t> stack;
        for (std::size_t start = 0; start < nTris; ++start) {
            if (comp[start] >= 0) continue;
            comp[start] = nComp;
            stack.push_back(start);
            while (!stack.empty()) {
                const auto t = stack.back();
                stack.pop_back();
                const auto& tri = surface.tris[t];
                for (int e = 0; e < 3; ++e) {
                    const auto u = tri[static_cast<std::size_t>(e)];
                    const auto v = tri[static_cast<std::size_t>((e + 1) % 3)];
                    const Edge key{std::min(u, v), std::max(u, v)};
                    const int dirT = u == key.first ? 1 : -1;
                    const int actualT = flip[t] ? -dirT : dirT;
                    for (const auto& use : edges[key]) {
                        if (use.tri == t) continue;
                        if (comp[use.tri] >= 0) continue;
                        comp[use.tri] = nComp;
                        // Neighbour must traverse the edge the other way.
                        flip[use.tri] = (use.dir == actualT) ? 1 : 0;
                        stack.push_back(use.tri);
                    }
                }
            }
            ++nComp;
        }

        std::vector<double> volume(static_cast<std::size_t>(nComp), 0.0);
        for (std::size_t i = 0; i < nTris; ++i) {
            const auto& t = surface.tris[i];
            auto a = surface.verts[t[0]];
            auto b = surface.verts[t[1]];
            auto c = surface.verts[t[2]];
            if (flip[i]) std::swap(b, c);
            volume[static_cast<std::size_t>(comp[i])] += signedTriangleVolume(a, b, c);
        }
        // The signed volume of a CLOSED component is translation-invariant,
        // so its sign reliably says "inward". An OPEN component's is not:
        // the missing patch contributes (1/3) d.A for an origin shift d, so
        // a correctly wound open box far from the origin measures negative
        // and would be flipped (then patched inside-out by the hole fill,
        // which follows the boundary winding). Only orient closed
        // components; open ones keep the winding their boundary implies.
        std::vector<char> compClosed(static_cast<std::size_t>(nComp), 1);
        for (std::size_t i = 0; i < nTris; ++i) {
            const auto& t = surface.tris[i];
            for (int e = 0; e < 3; ++e) {
                const auto u = t[static_cast<std::size_t>(e)];
                const auto v = t[static_cast<std::size_t>((e + 1) % 3)];
                const auto it = edges.find({std::min(u, v), std::max(u, v)});
                if (it == edges.end() || it->second.size() != 2)
                    compClosed[static_cast<std::size_t>(comp[i])] = 0;
            }
        }
        for (int c = 0; c < nComp; ++c) {
            if (!compClosed[static_cast<std::size_t>(c)]) continue;
            if (!(volume[static_cast<std::size_t>(c)] < 0.0)) continue;
            ++rep.flippedComponents;
            for (std::size_t i = 0; i < nTris; ++i)
                if (comp[i] == c) flip[i] = static_cast<char>(!flip[i]);
        }
        for (std::size_t i = 0; i < nTris; ++i)
            if (flip[i]) std::swap(surface.tris[i][1], surface.tris[i][2]);
    }

    // 4. Fill small holes: chain open edges into loops, refuse anything bigger
    //    than the limits, and close accepted loops against their boundary
    //    winding so the patch keeps the surrounding orientation.
    if (!surface.tris.empty()) {
        using Edge = std::pair<std::uint32_t, std::uint32_t>;
        std::map<Edge, int> useCount;
        std::map<std::uint32_t, std::vector<Edge>> openOut;
        for (const auto& tri : surface.tris) {
            for (int e = 0; e < 3; ++e) {
                const auto u = tri[static_cast<std::size_t>(e)];
                const auto v = tri[static_cast<std::size_t>((e + 1) % 3)];
                ++useCount[Edge{std::min(u, v), std::max(u, v)}];
            }
        }
        std::map<Edge, bool> open;
        for (const auto& tri : surface.tris) {
            for (int e = 0; e < 3; ++e) {
                const auto u = tri[static_cast<std::size_t>(e)];
                const auto v = tri[static_cast<std::size_t>((e + 1) % 3)];
                const Edge key{std::min(u, v), std::max(u, v)};
                if (useCount[key] == 1) {
                    open[Edge{u, v}] = true;
                    openOut[u].push_back(Edge{u, v});
                }
            }
        }
        std::set<std::uint32_t> starts;
        for (const auto& kv : open) starts.insert(kv.first.first);
        const double holeDiagLimit = limits.maxHoleDiagFactor * diag;

        // Boundary loops can touch at a vertex (a pinched/non-manifold
        // boundary), so a vertex may own several outgoing open edges. Extract
        // one simple cycle at a time with backtracking: a branch mid-loop is
        // another loop touching the current one, not a reason to abandon the
        // whole star. Edges of a rejected cycle are closed immediately so a
        // failed attempt never leaves a partial chain behind.
        auto hasOpenOut = [&](std::uint32_t u) {
            const auto it = openOut.find(u);
            if (it == openOut.end()) return false;
            for (const auto& e : it->second)
                if (open[e]) return true;
            return false;
        };

        // Find a simple directed cycle through `start` using only edges still
        // open. Returns the edges in traversal order; the last closes the
        // cycle back to `start`. Branches that leave `start` are skipped and
        // backtracked, so the cycle is simple (no repeated vertex).
        auto findCycleFrom = [&](std::uint32_t start, std::vector<Edge>& cycleOut) -> bool {
            struct Frame {
                std::uint32_t v;
                std::size_t cand;
                Edge in;
                bool hasIn;
            };
            std::vector<Frame> stack;
            std::vector<Edge> path;
            std::set<Edge> reserved;
            std::set<std::uint32_t> pathVerts{start};
            stack.push_back({start, 0, Edge{}, false});
            while (!stack.empty()) {
                Frame& f = stack.back();
                const auto it = openOut.find(f.v);
                bool descended = false;
                if (it != openOut.end()) {
                    while (f.cand < it->second.size()) {
                        const Edge e = it->second[f.cand++];
                        if (!open[e] || reserved.count(e) != 0) continue;
                        if (e.second == start) {
                            cycleOut = path;
                            cycleOut.push_back(e);
                            return true;
                        }
                        if (pathVerts.count(e.second) != 0) continue; // cycle not through start
                        reserved.insert(e);
                        path.push_back(e);
                        pathVerts.insert(e.second);
                        stack.push_back({e.second, 0, e, true});
                        descended = true;
                        break;
                    }
                }
                if (descended) continue;
                const std::uint32_t bv = f.v;
                const Edge bin = f.in;
                const bool bhasIn = f.hasIn;
                stack.pop_back();
                if (bhasIn) {
                    reserved.erase(bin);
                    path.pop_back();
                    pathVerts.erase(bv);
                }
            }
            return false;
        };

        auto closeCycle = [&](std::vector<Edge>& cycle) {
            for (const auto& e : cycle) open[e] = false;
        };

        for (const auto u0 : starts) {
            while (hasOpenOut(u0)) {
                std::vector<Edge> cycle;
                if (!findCycleFrom(u0, cycle)) {
                    // No simple cycle through u0 (dangling/ambiguous boundary).
                    // Leave it open; anything still open after all starts are
                    // processed is refused as a whole component below.
                    break;
                }
                if (cycle.size() < 3 || cycle.size() > static_cast<std::size_t>(limits.maxHoleEdges)) {
                    closeCycle(cycle);
                    ++rep.holesRefused;
                    continue;
                }
                std::vector<std::uint32_t> loop{u0};
                for (std::size_t i = 0; i + 1 < cycle.size(); ++i)
                    loop.push_back(cycle[i].second);

                std::array<double, 3> mn = surface.verts[loop.front()];
                std::array<double, 3> mx = mn;
                for (const auto v : loop) {
                    const auto& p = surface.verts[v];
                    for (int d = 0; d < 3; ++d) {
                        mn[static_cast<std::size_t>(d)] =
                            std::min(mn[static_cast<std::size_t>(d)], p[static_cast<std::size_t>(d)]);
                        mx[static_cast<std::size_t>(d)] =
                            std::max(mx[static_cast<std::size_t>(d)], p[static_cast<std::size_t>(d)]);
                    }
                }
                double d2 = 0.0;
                for (int d = 0; d < 3; ++d) {
                    const double e = mx[static_cast<std::size_t>(d)] - mn[static_cast<std::size_t>(d)];
                    d2 += e * e;
                }
                if (std::sqrt(d2) > holeDiagLimit) {
                    closeCycle(cycle);
                    ++rep.holesRefused;
                    continue;
                }

                // The patch must traverse each boundary edge the other way:
                // ear-clip the reversed loop (a fan patch self-overlaps on
                // concave loops). Refuse the hole if ear clipping fails.
                std::vector<std::uint32_t> rev(loop.rbegin(), loop.rend());
                std::vector<std::array<std::uint32_t, 3>> patch;
                if (!earClipLoop(surface.verts, rev, patch)) {
                    closeCycle(cycle);
                    ++rep.holesRefused;
                    continue;
                }
                closeCycle(cycle);
                for (const auto& t : patch) surface.tris.push_back(t);
                ++rep.holesFilled;
            }
        }

        // Anything still open is a boundary with no simple cycle (dangling or
        // otherwise ambiguous): mark it non-open and count one refusal per
        // connected component, so no stray open edges survive.
        {
            std::vector<Edge> remaining;
            for (const auto& kv : open)
                if (kv.second) remaining.push_back(kv.first);
            if (!remaining.empty()) {
                std::map<std::uint32_t, std::vector<std::uint32_t>> adj;
                for (const auto& e : remaining) {
                    adj[e.first].push_back(e.second);
                    adj[e.second].push_back(e.first);
                }
                std::set<std::uint32_t> seen;
                int components = 0;
                for (const auto& kv : adj) {
                    if (seen.count(kv.first) != 0) continue;
                    ++components;
                    std::vector<std::uint32_t> stack{kv.first};
                    seen.insert(kv.first);
                    while (!stack.empty()) {
                        const auto u = stack.back();
                        stack.pop_back();
                        const auto it = adj.find(u);
                        if (it == adj.end()) continue;
                        for (std::uint32_t v : it->second) {
                            if (seen.insert(v).second) stack.push_back(v);
                        }
                    }
                }
                rep.holesRefused += static_cast<std::size_t>(components);
                for (const auto& e : remaining) open[e] = false;
            }
        }
    }

    rep.selfIntersectingPairs = countSelfIntersections(surface);

    rep.changed = rep.weldedVertices > 0 || rep.removedDegenerate > 0
                  || rep.flippedComponents > 0 || rep.holesFilled > 0;
    rep.watertight = watertightReport(surface).watertight;

    std::string summary;
    const auto note = [&](std::size_t n, const char* what) {
        if (n == 0) return;
        if (!summary.empty()) summary += ", ";
        summary += what;
        summary += " " + std::to_string(n);
    };
    note(rep.weldedVertices, "welded");
    note(rep.removedDegenerate, "removed degenerate");
    note(rep.flippedComponents, "flipped component");
    note(rep.holesFilled, "filled hole");
    note(rep.holesRefused, "refused hole");
    if (rep.selfIntersectingPairs > 0) {
        if (!summary.empty()) summary += ", ";
        summary += "self-intersections " + std::to_string(rep.selfIntersectingPairs);
    }
    rep.summary = summary.empty() ? "surface is clean" : summary;
    return rep;
}
} // namespace meshgen

namespace meshgen {
namespace repair_detail {
bool earClipLoop(const std::vector<std::array<double, 3>>& verts,
                        const std::vector<std::uint32_t>& loopIn,
                        std::vector<std::array<std::uint32_t, 3>>& outTris) {
    if (loopIn.size() < 3) return false;
    double n[3] = {0.0, 0.0, 0.0};
    for (std::size_t i = 0; i < loopIn.size(); ++i) {
        const auto& a = verts[loopIn[i]];
        const auto& b = verts[loopIn[(i + 1) % loopIn.size()]];
        n[0] += (a[1] - b[1]) * (a[2] + b[2]);
        n[1] += (a[2] - b[2]) * (a[0] + b[0]);
        n[2] += (a[0] - b[0]) * (a[1] + b[1]);
    }
    int drop = 0;
    for (int d = 1; d < 3; ++d)
        if (std::abs(n[d]) > std::abs(n[drop])) drop = d;
    const int ua = (drop + 1) % 3, va = (drop + 2) % 3;
    auto proj = [&](std::uint32_t id) {
        return std::pair<double, double>{verts[id][static_cast<std::size_t>(ua)],
                                         verts[id][static_cast<std::size_t>(va)]};
    };
    auto cross2d = [](const std::pair<double, double>& a, const std::pair<double, double>& b,
                      const std::pair<double, double>& c) {
        return (b.first - a.first) * (c.second - a.second) -
               (b.second - a.second) * (c.first - a.first);
    };
    std::vector<std::uint32_t> ids = loopIn;
    double area2 = 0.0;
    for (std::size_t i = 0; i < ids.size(); ++i) {
        const auto p = proj(ids[i]);
        const auto q = proj(ids[(i + 1) % ids.size()]);
        area2 += p.first * q.second - q.first * p.second;
    }
    if (area2 == 0.0) return false;
    const double sign = area2 > 0.0 ? 1.0 : -1.0;
    outTris.clear();
    while (ids.size() > 3) {
        bool clipped = false;
        for (std::size_t k = 0; k < ids.size(); ++k) {
            const std::size_t kp = (k + ids.size() - 1) % ids.size();
            const std::size_t kn = (k + 1) % ids.size();
            const auto pa = proj(ids[kp]);
            const auto pb = proj(ids[k]);
            const auto pc = proj(ids[kn]);
            if (cross2d(pa, pb, pc) * sign <= 0.0) continue; // reflex or degenerate
            bool inside = false;
            for (std::size_t m = 0; m < ids.size(); ++m) {
                if (m == k || m == kp || m == kn) continue;
                const auto pm = proj(ids[m]);
                const double c1 = cross2d(pa, pb, pm) * sign;
                const double c2 = cross2d(pb, pc, pm) * sign;
                const double c3 = cross2d(pc, pa, pm) * sign;
                if (c1 > 0.0 && c2 > 0.0 && c3 > 0.0) { inside = true; break; }
            }
            if (inside) continue;
            outTris.push_back({ids[kp], ids[k], ids[kn]});
            ids.erase(ids.begin() + static_cast<std::ptrdiff_t>(k));
            clipped = true;
            break;
        }
        if (!clipped) return false;
    }
    outTris.push_back({ids[0], ids[1], ids[2]});
    return true;
}
bool sharesVertex(const std::array<std::uint32_t, 3>& a,
                         const std::array<std::uint32_t, 3>& b) {
    for (auto x : a)
        for (auto y : b)
            if (x == y) return true;
    return false;
}
bool trianglesCross(const std::array<double, 3>* t1, const std::array<double, 3>* t2) {
    for (int e = 0; e < 3; ++e) {
        if (segmentCrossesTriangle(t1[e], t1[(e + 1) % 3], t2[0], t2[1], t2[2])) return true;
        if (segmentCrossesTriangle(t2[e], t2[(e + 1) % 3], t1[0], t1[1], t1[2])) return true;
    }
    return false;
}
bool segmentCrossesTriangle(const std::array<double, 3>& p,
                                   const std::array<double, 3>& q,
                                   const std::array<double, 3>& a,
                                   const std::array<double, 3>& b,
                                   const std::array<double, 3>& c) {
    const double u[3] = {b[0] - a[0], b[1] - a[1], b[2] - a[2]};
    const double v[3] = {c[0] - a[0], c[1] - a[1], c[2] - a[2]};
    const double n[3] = {u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                         u[0] * v[1] - u[1] * v[0]};
    const double denom = n[0] * (q[0] - p[0]) + n[1] * (q[1] - p[1]) + n[2] * (q[2] - p[2]);
    if (std::abs(denom) < 1e-300) return false; // parallel or coplanar
    const double t = (n[0] * (a[0] - p[0]) + n[1] * (a[1] - p[1]) + n[2] * (a[2] - p[2])) / denom;
    if (!(t > 1e-9 && t < 1.0 - 1e-9)) return false;
    const std::array<double, 3> x{p[0] + t * (q[0] - p[0]), p[1] + t * (q[1] - p[1]),
                                  p[2] + t * (q[2] - p[2])};
    return pointInTriangleInterior(x, a, b, c);
}
bool pointInTriangleInterior(const std::array<double, 3>& p,
                                    const std::array<double, 3>& a,
                                    const std::array<double, 3>& b,
                                    const std::array<double, 3>& c) {
    double v0[3], v1[3], v2[3];
    for (int d = 0; d < 3; ++d) {
        v0[d] = b[static_cast<std::size_t>(d)] - a[static_cast<std::size_t>(d)];
        v1[d] = c[static_cast<std::size_t>(d)] - a[static_cast<std::size_t>(d)];
        v2[d] = p[static_cast<std::size_t>(d)] - a[static_cast<std::size_t>(d)];
    }
    const double d00 = v0[0] * v0[0] + v0[1] * v0[1] + v0[2] * v0[2];
    const double d01 = v0[0] * v1[0] + v0[1] * v1[1] + v0[2] * v1[2];
    const double d11 = v1[0] * v1[0] + v1[1] * v1[1] + v1[2] * v1[2];
    const double d20 = v2[0] * v0[0] + v2[1] * v0[1] + v2[2] * v0[2];
    const double d21 = v2[0] * v1[0] + v2[1] * v1[1] + v2[2] * v1[2];
    const double denom = d00 * d11 - d01 * d01;
    if (!(denom > 0.0)) return false;
    const double u = (d11 * d20 - d01 * d21) / denom;
    const double v = (d00 * d21 - d01 * d20) / denom;
    return u > 1e-9 && v > 1e-9 && u + v < 1.0 - 1e-9;
}
double signedTriangleVolume(const std::array<double, 3>& a,
                                   const std::array<double, 3>& b,
                                   const std::array<double, 3>& c) {
    return (a[0] * (b[1] * c[2] - b[2] * c[1]) - a[1] * (b[0] * c[2] - b[2] * c[0])
            + a[2] * (b[0] * c[1] - b[1] * c[0]))
           / 6.0;
}
} // namespace repair_detail
} // namespace meshgen
