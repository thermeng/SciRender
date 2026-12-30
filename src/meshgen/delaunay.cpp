#include "meshgen/delaunay.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <map>
#include <tuple>
#include <unordered_map>

namespace meshgen {
namespace {

using Pt3 = std::array<double, 3>;

// Exact-ish geometric predicates: the determinant is evaluated in long double,
// which is enough for the coordinates this mesher produces. A positive result
// from orient3d means d lies below the plane abc (abc counter-clockwise seen
// from above).
long double orient3d(const Pt3& a, const Pt3& b, const Pt3& c, const Pt3& d) {
    const long double adx = static_cast<long double>(a[0]) - d[0];
    const long double ady = static_cast<long double>(a[1]) - d[1];
    const long double adz = static_cast<long double>(a[2]) - d[2];
    const long double bdx = static_cast<long double>(b[0]) - d[0];
    const long double bdy = static_cast<long double>(b[1]) - d[1];
    const long double bdz = static_cast<long double>(b[2]) - d[2];
    const long double cdx = static_cast<long double>(c[0]) - d[0];
    const long double cdy = static_cast<long double>(c[1]) - d[1];
    const long double cdz = static_cast<long double>(c[2]) - d[2];
    return adx * (bdy * cdz - bdz * cdy) - ady * (bdx * cdz - bdz * cdx) +
           adz * (bdx * cdy - bdy * cdx);
}

// Positive when e is inside the circumsphere of the positively oriented
// tetrahedron (a,b,c,d).
long double insphere(const Pt3& a, const Pt3& b, const Pt3& c, const Pt3& d,
                     const Pt3& e) {
    const long double aex = static_cast<long double>(a[0]) - e[0];
    const long double aey = static_cast<long double>(a[1]) - e[1];
    const long double aez = static_cast<long double>(a[2]) - e[2];
    const long double bex = static_cast<long double>(b[0]) - e[0];
    const long double bey = static_cast<long double>(b[1]) - e[1];
    const long double bez = static_cast<long double>(b[2]) - e[2];
    const long double cex = static_cast<long double>(c[0]) - e[0];
    const long double cey = static_cast<long double>(c[1]) - e[1];
    const long double cez = static_cast<long double>(c[2]) - e[2];
    const long double dex = static_cast<long double>(d[0]) - e[0];
    const long double dey = static_cast<long double>(d[1]) - e[1];
    const long double dez = static_cast<long double>(d[2]) - e[2];
    const long double a2 = aex * aex + aey * aey + aez * aez;
    const long double b2 = bex * bex + bey * bey + bez * bez;
    const long double c2 = cex * cex + cey * cey + cez * cez;
    const long double d2 = dex * dex + dey * dey + dez * dez;
    return aex * (bey * (cez * d2 - c2 * dez) - bez * (cey * d2 - c2 * dey) +
                  b2 * (cey * dez - cez * dey)) -
           aey * (bex * (cez * d2 - c2 * dez) - bez * (cex * d2 - c2 * dex) +
                  b2 * (cex * dez - cez * dex)) +
           aez * (bex * (cey * d2 - c2 * dey) - bey * (cex * d2 - c2 * dex) +
                  b2 * (cex * dey - cey * dex)) -
           a2 * (bex * (cey * dez - cez * dey) - bey * (cex * dez - cez * dex) +
                 bez * (cex * dey - cey * dex));
}

struct RawTet {
    std::array<std::uint32_t, 4> v{};
    bool alive = true;
};

// Makes a tet positively oriented (orient3d > 0).
void fixOrientation(RawTet& t, const std::vector<Pt3>& pts) {
    if (orient3d(pts[t.v[0]], pts[t.v[1]], pts[t.v[2]], pts[t.v[3]]) < 0.0)
        std::swap(t.v[1], t.v[2]);
}

// Sort three ids with a sorting network (face keys are built once per
// face per tet in the insertion loop; std::sort would cost a call plus
// a loop).
inline void sort3(std::uint32_t& a, std::uint32_t& b, std::uint32_t& c) {
    if (a > b) std::swap(a, b);
    if (b > c) std::swap(b, c);
    if (a > b) std::swap(a, b);
}

using FaceKey = std::array<std::uint32_t, 3>;

FaceKey faceKey(std::uint32_t a, std::uint32_t b, std::uint32_t c) {
    FaceKey k{a, b, c};
    sort3(k[0], k[1], k[2]);
    return k;
}

// Face -> the tetrahedra incident to it. A valid tetrahedralization has
// at most two, so the ids stay inline and inserting/removing a tet
// allocates no per-face heap block. The previous
// std::map<FaceKey, std::vector<...>> paid one map node plus one vector
// allocation per face on every insertion and removal - the innermost
// loop of point insertion.
struct FaceTets {
    std::uint32_t t[2]{UINT32_MAX, UINT32_MAX};
    std::uint8_t n = 0;
};

} // namespace

DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points) {
    DelaunayResult res;
    const std::size_t n = points.size();
    if (n < 4) {
        res.error = "delaunay3d: need at least 4 points";
        return res;
    }
    // Working copy with four super-tetrahedron vertices appended. Points are
    // nudged by a tiny deterministic amount scaled to the point-cloud extent:
    // cospherical/coplanar input (every point on a sphere, a planar CAD face)
    // makes the insphere determinant pure rounding noise, which yields
    // overlapping tetrahedra. The nudge only decides ties - the output still
    // references the original points. Scaling by min(max coordinate, extent)
    // keeps far-from-origin models from being distorted while preserving the
    // near-origin tie-breaking scale.
    std::vector<Pt3> pts = points;
    {
        double mn[3] = {std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::infinity(),
                        std::numeric_limits<double>::infinity()};
        double mx[3] = {-std::numeric_limits<double>::infinity(),
                        -std::numeric_limits<double>::infinity(),
                        -std::numeric_limits<double>::infinity()};
        for (const auto& p : points)
            for (int d = 0; d < 3; ++d) {
                mn[d] = std::min(mn[d], p[d]);
                mx[d] = std::max(mx[d], p[d]);
            }
        const double extent = std::max({mx[0] - mn[0], mx[1] - mn[1], mx[2] - mn[2]});
        double maxAbs = 0.0;
        for (int d = 0; d < 3; ++d)
            maxAbs = std::max(maxAbs, std::max(std::abs(mn[d]), std::abs(mx[d])));
        const double jitter = 1e-7 * std::min(maxAbs, std::max(extent, 1e-12));
        auto hash01 = [](std::uint32_t i, std::uint32_t axis) {
            std::uint64_t h = (std::uint64_t{i} << 8) ^ (std::uint64_t{axis} * 0x9E3779B97F4A7C15ULL);
            h ^= h >> 30;
            h *= 0xBF58476D1CE4E5B9ULL;
            h ^= h >> 27;
            return static_cast<double>(h & 0xffffffu) / static_cast<double>(0xffffffu);
        };
        for (std::uint32_t i = 0; i < pts.size(); ++i)
            for (std::uint32_t d = 0; d < 3; ++d)
                pts[i][d] += jitter * (hash01(i, d) - 0.5);
    }
    res.points.assign(pts.begin(), pts.begin() + static_cast<std::ptrdiff_t>(n));
    {
        Pt3 mn = points[0], mx = points[0];
        for (const auto& p : points)
            for (int d = 0; d < 3; ++d) {
                mn[static_cast<std::size_t>(d)] = std::min(mn[static_cast<std::size_t>(d)], p[static_cast<std::size_t>(d)]);
                mx[static_cast<std::size_t>(d)] = std::max(mx[static_cast<std::size_t>(d)], p[static_cast<std::size_t>(d)]);
            }
        const double diag = std::sqrt((mx[0] - mn[0]) * (mx[0] - mn[0]) +
                                      (mx[1] - mn[1]) * (mx[1] - mn[1]) +
                                      (mx[2] - mn[2]) * (mx[2] - mn[2]));
        const double s = std::max(diag, 1e-12) * 100.0;
        const Pt3 c{(mn[0] + mx[0]) * 0.5, (mn[1] + mx[1]) * 0.5, (mn[2] + mx[2]) * 0.5};
        pts.push_back({c[0] - s, c[1] - s, c[2] - s});
        pts.push_back({c[0] + s, c[1] - s, c[2] - s});
        pts.push_back({c[0], c[1] + s, c[2] - s});
        pts.push_back({c[0], c[1], c[2] + s});
    }
    const auto sn = static_cast<std::uint32_t>(n); // first super index

    std::vector<RawTet> tets;
    tets.push_back(RawTet{{sn, sn + 1, sn + 2, sn + 3}, true});
    fixOrientation(tets.back(), pts);

    // Live-tet face adjacency: the cavity growth and the point-location
    // walk both use it, so an insertion touches only its cavity and not
    // the whole tetrahedralization. Values hold their ids inline (see
    // FaceTets), so an insert/erase touches one map node and no per-face
    // heap block.
    struct FaceKeyHash {
        std::size_t operator()(const FaceKey& k) const noexcept {
            std::uint64_t h = k[0];
            h = h * 1000003u + k[1];
            h = h * 1000003u + k[2];
            return static_cast<std::size_t>(h);
        }
    };
    std::unordered_map<FaceKey, FaceTets, FaceKeyHash> faceTets;
    faceTets.reserve(pts.size() * 4); // rough: faces ~ 2x tets ~ 4x points
    auto faceKeysOf = [](const std::array<std::uint32_t, 4>& v,
                         std::array<FaceKey, 4>& keys) {
        for (int f = 0; f < 4; ++f) {
            std::array<std::uint32_t, 3> face{};
            int k = 0;
            for (int j = 0; j < 4; ++j)
                if (j != f) face[static_cast<std::size_t>(k++)] = v[static_cast<std::size_t>(j)];
            keys[static_cast<std::size_t>(f)] = faceKey(face[0], face[1], face[2]);
        }
    };
    auto registerTet = [&](std::uint32_t ti) {
        std::array<FaceKey, 4> keys;
        faceKeysOf(tets[ti].v, keys);
        for (const auto& key : keys) {
            auto& ft = faceTets[key];
            if (ft.n == 0) {
                ft.t[0] = ti;
                ft.n = 1;
            } else if (ft.n == 1) {
                ft.t[1] = ti;
                ft.n = 2;
            }
            // A face with more than two incident tets is non-manifold;
            // the mesher never produces one and the cavity logic only
            // needs an adjacent live tet, so the first two are kept.
        }
    };
    auto unregisterTet = [&](std::uint32_t ti) {
        std::array<FaceKey, 4> keys;
        faceKeysOf(tets[ti].v, keys);
        for (const auto& key : keys) {
            const auto it = faceTets.find(key);
            if (it == faceTets.end()) continue;
            FaceTets& ft = it->second;
            if (ft.n == 1) {
                if (ft.t[0] == ti) {
                    ft.n = 0;
                    faceTets.erase(it);
                }
                continue;
            }
            if (ft.n == 2) {
                if (ft.t[0] == ti) ft.t[0] = ft.t[1];
                else if (ft.t[1] == ti) ft.t[1] = ft.t[0];
                else {
                    faceTets.erase(it); // stale; cannot happen for a live tet
                    continue;
                }
                ft.n = 1;
                continue;
            }
            faceTets.erase(it);
        }
    };
    registerTet(0);

    std::uint32_t hint = 0;              // a tet near the last insertion
    std::vector<std::uint32_t> marks;    // per-tet visit stamp (no per-point clear)
    std::uint32_t generation = 0;
    // Per-point scratch, hoisted so the insertion loop does not reallocate
    // the cavity/boundary vectors for every point.
    std::vector<std::uint32_t> queue;
    std::vector<std::uint32_t> conflict;
    std::vector<FaceKey> boundary;
    queue.reserve(64);
    conflict.reserve(64);
    boundary.reserve(64);
    for (std::uint32_t pi = 0; pi < n; ++pi) {
        queue.clear();
        conflict.clear();
        boundary.clear();
        const Pt3& p = pts[pi];
        // Point location by walking: cross the face p is outside of, using
        // the tet's positive orientation (orient3d(face, p) < 0 means outside).
        std::uint32_t cur = hint < tets.size() && tets[hint].alive ? hint : 0;
        const std::size_t walkLimit = 4 * tets.size() + 16;
        for (std::size_t step = 0; step < walkLimit; ++step) {
            int worstFace = -1;
            for (int f = 0; f < 4; ++f) {
                std::array<std::uint32_t, 3> face{};
                std::uint32_t opp = 0;
                int k = 0;
                for (int j = 0; j < 4; ++j) {
                    if (j != f) face[static_cast<std::size_t>(k++)] = tets[cur].v[static_cast<std::size_t>(j)];
                    else opp = tets[cur].v[static_cast<std::size_t>(j)];
                }
                // Outside: p on the other side of the face than the tet's own
                // opposite vertex (no assumption about the stored winding).
                const long double s = orient3d(pts[face[0]], pts[face[1]], pts[face[2]], p);
                const long double s0 = orient3d(pts[face[0]], pts[face[1]], pts[face[2]], pts[opp]);
                if (s * s0 < 0.0) {
                    worstFace = f;
                    break;
                }
            }
            if (worstFace < 0) break; // p is inside `cur`
            std::array<std::uint32_t, 3> face{};
            int k = 0;
            for (int j = 0; j < 4; ++j)
                if (j != worstFace) face[static_cast<std::size_t>(k++)] = tets[cur].v[static_cast<std::size_t>(j)];
            const auto it = faceTets.find(faceKey(face[0], face[1], face[2]));
            if (it == faceTets.end()) break;
            std::uint32_t next = std::uint32_t(-1);
            const FaceTets& ft = it->second;
            for (std::uint8_t k = 0; k < ft.n; ++k) {
                const std::uint32_t nb = ft.t[k];
                if (nb != cur && tets[nb].alive) next = nb;
            }
            if (next == std::uint32_t(-1)) break;
            cur = next;
        }

        // Conflict cavity: grow from the located tet across faces while the
        // neighbour's circumsphere still contains p.
        if (marks.size() < tets.size()) marks.resize(tets.size(), 0);
        ++generation;
        auto inConflict = [&](std::uint32_t ti) {
            return insphere(pts[tets[ti].v[0]], pts[tets[ti].v[1]], pts[tets[ti].v[2]],
                            pts[tets[ti].v[3]], p) > 0.0;
        };
        if (inConflict(cur)) {
            marks[cur] = generation;
            queue.push_back(cur);
        } else {
            // Degenerate walk: fall back to the first conflicting tet.
            for (std::uint32_t ti = 0; ti < tets.size(); ++ti)
                if (tets[ti].alive && inConflict(ti)) {
                    marks[ti] = generation;
                    queue.push_back(ti);
                    break;
                }
        }
        while (!queue.empty()) {
            const std::uint32_t ti = queue.back();
            queue.pop_back();
            conflict.push_back(ti);
            std::array<FaceKey, 4> keys;
            faceKeysOf(tets[ti].v, keys);
            for (const auto& key : keys) {
                const auto it = faceTets.find(key);
                if (it == faceTets.end()) continue;
                const FaceTets& ft = it->second;
                for (std::uint8_t k = 0; k < ft.n; ++k) {
                    const std::uint32_t nb = ft.t[k];
                    if (nb == ti || !tets[nb].alive || marks[nb] == generation) continue;
                    if (!inConflict(nb)) continue;
                    marks[nb] = generation;
                    queue.push_back(nb);
                }
            }
        }
        if (conflict.empty()) {
            ++res.skippedPoints;
            continue;
        }
        // Boundary faces of the cavity: one conflict tet on one side.
        for (const std::uint32_t ti : conflict) {
            std::array<FaceKey, 4> keys;
            faceKeysOf(tets[ti].v, keys);
            for (const auto& key : keys) {
                bool internal = false;
                const auto it = faceTets.find(key);
                if (it != faceTets.end()) {
                    const FaceTets& ft = it->second;
                    for (std::uint8_t k = 0; k < ft.n; ++k)
                        if (ft.t[k] != ti && marks[ft.t[k]] == generation) internal = true;
                }
                if (!internal) boundary.push_back(key);
            }
        }
        // A boundary face coplanar with the new point gets no tet: creating
        // the rest would leave the cavity open. Skip the point instead of
        // punching a hole.
        bool coplanar = false;
        for (const auto& key : boundary)
            if (orient3d(pts[key[0]], pts[key[1]], pts[key[2]], p) == 0.0) {
                coplanar = true;
                break;
            }
        if (coplanar) {
            ++res.skippedPoints;
            continue;
        }
        for (const std::uint32_t ti : conflict) {
            tets[ti].alive = false;
            unregisterTet(ti);
        }
        for (const auto& key : boundary) {
            RawTet t{{key[0], key[1], key[2], pi}, true};
            fixOrientation(t, pts);
            const auto idx = static_cast<std::uint32_t>(tets.size());
            tets.push_back(t);
            registerTet(idx);
            hint = idx;
        }
    }

    // Drop the super-tetrahedron.
    for (const auto& t : tets) {
        if (!t.alive) continue;
        if (t.v[0] >= sn || t.v[1] >= sn || t.v[2] >= sn || t.v[3] >= sn) continue;
        res.tets.push_back(DelaunayTet{t.v});
    }
    if (res.tets.empty()) {
        res.error = "delaunay3d: no tetrahedra (degenerate input)";
        return res;
    }
    res.ok = true;
    return res;
}

} // namespace meshgen
