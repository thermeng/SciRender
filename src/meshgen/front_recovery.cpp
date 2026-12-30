#include "meshgen/front_recovery.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace meshgen {
namespace {

using Pt = std::array<double, 3>;

Pt sub(const Pt& a, const Pt& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const Pt& a, const Pt& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
Pt cross(const Pt& a, const Pt& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

// Does the segment [a,b] pierce the interior of triangle (p0,p1,p2)?
bool segmentCrossesTriangle(const Pt& a, const Pt& b, const Pt& p0, const Pt& p1, const Pt& p2) {
    const Pt n = cross(sub(p1, p0), sub(p2, p0));
    const double da = dot(sub(a, p0), n);
    const double db = dot(sub(b, p0), n);
    if (!(da * db < 0.0)) return false; // same side (or on the plane)
    const double t = da / (da - db);
    const Pt x{a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]), a[2] + t * (b[2] - a[2])};
    auto sameSide = [&](const Pt& u0, const Pt& u1, const Pt& q) {
        const Pt u = sub(u1, u0);
        return dot(cross(u, sub(x, u0)), cross(u, sub(q, u0))) > 0.0;
    };
    return sameSide(p0, p1, p2) && sameSide(p1, p2, p0) && sameSide(p2, p0, p1);
}

std::uint32_t apexOf(const std::array<std::uint32_t, 4>& t,
                     const std::array<std::uint32_t, 3>& face) {
    for (const auto v : t)
        if (v != face[0] && v != face[1] && v != face[2]) return v;
    return std::numeric_limits<std::uint32_t>::max();
}

std::array<std::uint32_t, 3> faceOf(const std::array<std::uint32_t, 4>& t, int skip) {
    std::array<std::uint32_t, 3> key{};
    int k = 0;
    for (int j = 0; j < 4; ++j)
        if (j != skip) key[static_cast<std::size_t>(k++)] = t[static_cast<std::size_t>(j)];
    // Sort the three keys with a tiny sorting network.
    if (key[0] > key[1]) std::swap(key[0], key[1]);
    if (key[1] > key[2]) std::swap(key[1], key[2]);
    if (key[0] > key[1]) std::swap(key[0], key[1]);
    return key;
}

// Adds one tet's faces and edges to the adjacency maps.
void registerTet(TetAdjacency& adj, std::uint32_t ti) {
    const auto& v = adj.tets[ti];
    for (int f = 0; f < 4; ++f) {
        const auto key = faceOf(v, f);
        adj.faceToTets[key].push_back(ti);
        for (const auto x : key) adj.facesAtVertex[x].push_back(key);
    }
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j) {
            const std::uint32_t a = std::min(v[static_cast<std::size_t>(i)],
                                            v[static_cast<std::size_t>(j)]);
            const std::uint32_t b = std::max(v[static_cast<std::size_t>(i)],
                                            v[static_cast<std::size_t>(j)]);
            if (a == b) continue;
            ++adj.edgeUse[{a, b}];
            adj.edgeToTets[{a, b}].push_back(ti);
        }
}

// Removes one tet's faces and edges from the adjacency maps.
void unregisterTet(TetAdjacency& adj, std::uint32_t ti) {
    const auto& v = adj.tets[ti];
    for (int f = 0; f < 4; ++f) {
        const auto key = faceOf(v, f);
        const auto it = adj.faceToTets.find(key);
        if (it != adj.faceToTets.end()) {
            auto& vec = it->second;
            vec.erase(std::remove(vec.begin(), vec.end(), ti), vec.end());
            if (vec.empty()) adj.faceToTets.erase(it);
        }
        for (const auto x : key) {
            const auto vit = adj.facesAtVertex.find(x);
            if (vit == adj.facesAtVertex.end()) continue;
            auto& vec = vit->second;
            const auto pos = std::find(vec.begin(), vec.end(), key);
            if (pos != vec.end()) vec.erase(pos);
            if (vec.empty()) adj.facesAtVertex.erase(vit);
        }
    }
    for (int i = 0; i < 4; ++i)
        for (int j = i + 1; j < 4; ++j) {
            const std::uint32_t a = std::min(v[static_cast<std::size_t>(i)],
                                            v[static_cast<std::size_t>(j)]);
            const std::uint32_t b = std::max(v[static_cast<std::size_t>(i)],
                                            v[static_cast<std::size_t>(j)]);
            if (a == b) continue;
            const auto it = adj.edgeUse.find({a, b});
            if (it == adj.edgeUse.end()) continue;
            if (--it->second <= 0) adj.edgeUse.erase(it);
            const auto eit = adj.edgeToTets.find({a, b});
            if (eit != adj.edgeToTets.end()) {
                auto& vec = eit->second;
                vec.erase(std::remove(vec.begin(), vec.end(), ti), vec.end());
                if (vec.empty()) adj.edgeToTets.erase(eit);
            }
        }
}

// Replaces `removed` tets by `added`, keeping `tets` compact and updating only
// the touched faces and edges. Rebuilding the whole adjacency per flip made
// recovery quadratic in the tet count.
void replaceTets(TetAdjacency& adj, std::vector<std::uint32_t> removed,
                 const std::vector<std::array<std::uint32_t, 4>>& added) {
    std::sort(removed.begin(), removed.end(), std::greater<>());
    for (const std::uint32_t ti : removed) unregisterTet(adj, ti);
    // Fill each hole with the last tet: face entries point at tet ids, so they
    // are re-pointed to the hole's index. Edges are keyed by vertices and need
    // no update.
    for (const std::uint32_t ti : removed) {
        const auto last = static_cast<std::uint32_t>(adj.tets.size() - 1);
        if (ti == last) {
            adj.tets.pop_back();
            continue;
        }
        const auto moved = adj.tets[last];
        for (int f = 0; f < 4; ++f) {
            const auto key = faceOf(moved, f);
            const auto it = adj.faceToTets.find(key);
            if (it == adj.faceToTets.end()) continue;
            std::replace(it->second.begin(), it->second.end(), last, ti);
        }
        // edgeToTets is keyed by vertices but stores tet ids: re-point the
        // moved tet's edges too, or later flip32 lookups read stale ids.
        for (int i = 0; i < 4; ++i)
            for (int j = i + 1; j < 4; ++j) {
                const std::uint32_t a = std::min(moved[static_cast<std::size_t>(i)],
                                                 moved[static_cast<std::size_t>(j)]);
                const std::uint32_t b = std::max(moved[static_cast<std::size_t>(i)],
                                                 moved[static_cast<std::size_t>(j)]);
                if (a == b) continue;
                const auto it = adj.edgeToTets.find({a, b});
                if (it == adj.edgeToTets.end()) continue;
                std::replace(it->second.begin(), it->second.end(), last, ti);
            }
        adj.tets[ti] = moved;
        adj.tets.pop_back();
    }
    for (const auto& t : added) {
        adj.tets.push_back(t);
        registerTet(adj, static_cast<std::uint32_t>(adj.tets.size() - 1));
    }
}

// 2-3 flip of `face` (two incident tets, apexes d and e): valid when the
// edge (d,e) crosses the face interior - otherwise the three new tets would
// overlap the neighbours - and every new tet keeps a positive volume.
bool tryFlip23(TetAdjacency& adj, std::array<std::uint32_t, 3> face, const std::vector<Pt>& points,
               const std::set<std::array<std::uint32_t, 3>>* protectedFaces) {
    if (protectedFaces && protectedFaces->count(face)) return false;
    const auto it = adj.faceToTets.find(face);
    if (it == adj.faceToTets.end() || it->second.size() != 2) return false;
    const std::uint32_t t0 = it->second[0];
    const std::uint32_t t1 = it->second[1];
    const std::uint32_t d = apexOf(adj.tets[t0], face);
    const std::uint32_t e = apexOf(adj.tets[t1], face);
    if (d == std::numeric_limits<std::uint32_t>::max() ||
        e == std::numeric_limits<std::uint32_t>::max()) return false;
    if (!segmentCrossesTriangle(points[d], points[e], points[face[0]], points[face[1]],
                                points[face[2]]))
        return false;
    const std::uint32_t a = face[0];
    const std::uint32_t b = face[1];
    const std::uint32_t c = face[2];

    std::vector<std::array<std::uint32_t, 4>> next;
    next.reserve(3);
    for (auto nt : {std::array<std::uint32_t, 4>{a, b, d, e}, std::array<std::uint32_t, 4>{b, c, d, e},
                    std::array<std::uint32_t, 4>{c, a, d, e}}) {
        double vol = tetVolumeSigned(points[nt[0]], points[nt[1]], points[nt[2]], points[nt[3]]);
        if (vol < 0.0) {
            std::swap(nt[1], nt[2]);
            vol = -vol;
        }
        if (!(vol > 0.0)) return false; // flip would create a flat/inverted tet
        next.push_back(nt);
    }
    replaceTets(adj, {t0, t1}, next);
    return true;
}

bool edgeExists(const TetAdjacency& adj, std::uint32_t a, std::uint32_t b) {
    if (a == b) return true;
    return adj.edgeUse.count({std::min(a, b), std::max(a, b)}) != 0;
}

} // namespace

TetAdjacency buildTetAdjacency(std::vector<std::array<std::uint32_t, 4>> tets) {
    TetAdjacency adj;
    adj.tets = std::move(tets);
    for (std::uint32_t t = 0; t < adj.tets.size(); ++t) registerTet(adj, t);
    return adj;
}

double tetVolumeSigned(const std::array<double, 3>& a, const std::array<double, 3>& b,
                       const std::array<double, 3>& c, const std::array<double, 3>& d) {
    const std::array<double, 3> ad{a[0] - d[0], a[1] - d[1], a[2] - d[2]};
    const std::array<double, 3> bd{b[0] - d[0], b[1] - d[1], b[2] - d[2]};
    const std::array<double, 3> cd{c[0] - d[0], c[1] - d[1], c[2] - d[2]};
    return (ad[0] * (bd[1] * cd[2] - bd[2] * cd[1]) -
            ad[1] * (bd[0] * cd[2] - bd[2] * cd[0]) +
            ad[2] * (bd[0] * cd[1] - bd[1] * cd[0])) /
           6.0;
}

bool recoverEdge(TetAdjacency& adj, std::uint32_t a, std::uint32_t b,
                 const std::vector<std::array<double, 3>>& points,
                 const std::set<std::array<std::uint32_t, 3>>* protectedFaces) {
    if (a == b) return true;
    if (edgeExists(adj, a, b)) return true;
    const Pt& pa = points[a];
    const Pt& pb = points[b];
    // Segment recovery by 2-3 flips: every face the segment pierces whose
    // apexes straddle it is flippable, and each flip adds an edge that the
    // segment crosses. Bounded because a stuck configuration makes no progress.
    const std::size_t maxFlips = 2 * adj.tets.size() + 8;
    for (std::size_t flips = 0; flips < maxFlips; ++flips) {
        // Collect first: the flip below mutates the face map.
        std::vector<std::array<std::uint32_t, 3>> crossed;
        for (const auto& [face, incident] : adj.faceToTets) {
            if (incident.size() != 2) continue;
            if (!segmentCrossesTriangle(pa, pb, points[face[0]], points[face[1]], points[face[2]]))
                continue;
            crossed.push_back(face);
        }
        bool applied = false;
        for (const auto& face : crossed)
            if (tryFlip23(adj, face, points, protectedFaces)) {
                applied = true;
                break;
            }
        if (!applied) break;
        if (edgeExists(adj, a, b)) return true;
    }
    return edgeExists(adj, a, b);
}

bool flip32(TetAdjacency& adj, std::uint32_t a, std::uint32_t b,
            const std::vector<std::array<double, 3>>& points,
            const std::set<std::array<std::uint32_t, 3>>* protectedFaces,
            const std::array<std::uint32_t, 3>* createdFace) {
    if (a == b) return false;
    std::vector<std::uint32_t> incident;
    const auto eit = adj.edgeToTets.find({std::min(a, b), std::max(a, b)});
    if (eit == adj.edgeToTets.end()) return false;
    incident = eit->second;
    if (incident.size() != 3) return false;
    std::vector<std::uint32_t> outer;
    for (const auto t : incident)
        for (const auto v : adj.tets[t])
            if (v != a && v != b &&
                std::find(outer.begin(), outer.end(), v) == outer.end())
                outer.push_back(v);
    if (outer.size() != 3) return false;
    std::array<std::uint32_t, 3> face{outer[0], outer[1], outer[2]};
    std::sort(face.begin(), face.end());
    if (createdFace && face != *createdFace) return false;
    // The flip deletes the three internal faces around the edge.
    for (const auto p : outer) {
        std::array<std::uint32_t, 3> internal{a, b, p};
        std::sort(internal.begin(), internal.end());
        if (protectedFaces && protectedFaces->count(internal)) return false;
    }
    std::vector<std::array<std::uint32_t, 4>> next;
    next.reserve(2);
    for (auto nt : {std::array<std::uint32_t, 4>{a, outer[0], outer[1], outer[2]},
                    std::array<std::uint32_t, 4>{b, outer[0], outer[1], outer[2]}}) {
        double vol = tetVolumeSigned(points[nt[0]], points[nt[1]], points[nt[2]], points[nt[3]]);
        if (vol < 0.0) {
            std::swap(nt[1], nt[2]);
            vol = -vol;
        }
        if (!(vol > 0.0)) return false; // flat or inverted result
        next.push_back(nt);
    }
    replaceTets(adj, incident, next);
    return true;
}

bool recoverTriangle(
    TetAdjacency& adj, const std::array<std::uint32_t, 3>& tri,
    const std::vector<std::array<double, 3>>& points,
    const std::set<std::array<std::uint32_t, 3>>* protectedFaces) {    std::array<std::uint32_t, 3> target = tri;
    std::sort(target.begin(), target.end());
    if (adj.faceToTets.count(target) != 0) return true;
    // Direct 2-3 fill: a face whose two apexes plus one of its vertices are
    // exactly the target triangle.
    auto fillSearch = [&]() {
        // A 2-3 flip that creates `target` needs a face holding one target
        // vertex whose two apexes are the other two. Searching from the
        // target's own vertices keeps this local instead of scanning every
        // face in the mesh.
        std::vector<std::array<std::uint32_t, 3>> candidates;
        for (int i = 0; i < 3; ++i) {
            const std::uint32_t x = target[static_cast<std::size_t>(i)];
            const std::uint32_t y = target[static_cast<std::size_t>((i + 1) % 3)];
            const std::uint32_t z = target[static_cast<std::size_t>((i + 2) % 3)];
            const auto vit = adj.facesAtVertex.find(x);
            if (vit == adj.facesAtVertex.end()) continue;
            for (const auto& face : vit->second) {
                const auto it = adj.faceToTets.find(face);
                if (it == adj.faceToTets.end() || it->second.size() != 2) continue;
                const std::uint32_t d = apexOf(adj.tets[it->second[0]], face);
                const std::uint32_t e = apexOf(adj.tets[it->second[1]], face);
                if (d == std::numeric_limits<std::uint32_t>::max() ||
                    e == std::numeric_limits<std::uint32_t>::max()) continue;
                if ((d == y && e == z) || (d == z && e == y)) candidates.push_back(face);
            }
        }
        std::sort(candidates.begin(), candidates.end());
        candidates.erase(std::unique(candidates.begin(), candidates.end()), candidates.end());
        for (const auto& face : candidates)
            if (tryFlip23(adj, face, points, protectedFaces)) return true;
        return false;
    };
    if (fillSearch()) return true;
    // Fallback: recover the triangle's edges first (segment recovery), then
    // retry the fill. Only done when the direct search failed, so triangles
    // that recovered before keep the same flips.
    bool edgesRecovered = true;
    for (int e = 0; e < 3; ++e)
        if (!recoverEdge(adj, target[static_cast<std::size_t>(e)],
                         target[static_cast<std::size_t>((e + 1) % 3)], points, protectedFaces))
            edgesRecovered = false;
    if (edgesRecovered && fillSearch()) return true;
    // Last resort among the flips: merge the three tets around an edge when
    // they bound exactly the target triangle.
    for (std::uint32_t t = 0; t < adj.tets.size(); ++t) {
        const auto& v = adj.tets[t];
        for (int i = 0; i < 4; ++i)
            for (int j = i + 1; j < 4; ++j) {
                const std::uint32_t a = v[static_cast<std::size_t>(i)];
                const std::uint32_t b = v[static_cast<std::size_t>(j)];
                if (std::find(target.begin(), target.end(), a) != target.end() ||
                    std::find(target.begin(), target.end(), b) != target.end())
                    continue;
                if (flip32(adj, a, b, points, protectedFaces, &target)) return true;
            }
    }
    return adj.faceToTets.count(target) != 0;
}

} // namespace meshgen
