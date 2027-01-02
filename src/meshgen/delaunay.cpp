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

struct FaceKeyHash {
    std::size_t operator()(const FaceKey& k) const noexcept {
        std::uint64_t h = k[0];
        h = h * 1000003u + k[1];
        h = h * 1000003u + k[2];
        return static_cast<std::size_t>(h);
    }
};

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

DelaunayResult delaunay3dImpl(const std::vector<Pt3>& points,
                              const std::vector<std::array<std::uint32_t, 3>>& constrainedFaces) {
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
    // Edge -> incident live tets and vertex -> incident faces, maintained
    // only for constrained calls (the unconstrained insertion paths never
    // query them). The formation flips below look these up constantly;
    // without the vertex index every fill search would scan all faces.
    const bool maintainEdges = !constrainedFaces.empty();
    std::size_t aliveCount = 0; // live tets (tets[] is append-only with dead entries)
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> edgeTets;
    std::unordered_map<std::uint32_t, std::vector<FaceKey>> facesAtVertex;
    auto edgeKeyOf = [](std::uint32_t a, std::uint32_t b) {
        if (a > b) std::swap(a, b);
        return (static_cast<std::uint64_t>(a) << 32) | b;
    };
    auto registerTet = [&](std::uint32_t ti) {
        ++aliveCount;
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
            if (maintainEdges)
                for (const auto vert : key) facesAtVertex[vert].push_back(key);
        }
        if (maintainEdges) {
            const auto& v = tets[ti].v;
            for (int i = 0; i < 4; ++i)
                for (int j = i + 1; j < 4; ++j)
                    edgeTets[edgeKeyOf(v[static_cast<std::size_t>(i)],
                                       v[static_cast<std::size_t>(j)])]
                        .push_back(ti);
        }
    };
    auto unregisterTet = [&](std::uint32_t ti) {
        --aliveCount;
        std::array<FaceKey, 4> keys;
        faceKeysOf(tets[ti].v, keys);
        if (maintainEdges)
            for (const auto& key : keys)
                for (const auto vert : key) {
                    const auto vit = facesAtVertex.find(vert);
                    if (vit == facesAtVertex.end()) continue;
                    auto& vec = vit->second;
                    const auto pos = std::find(vec.begin(), vec.end(), key);
                    if (pos != vec.end()) vec.erase(pos);
                    if (vec.empty()) facesAtVertex.erase(vit);
                }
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
        if (maintainEdges) {
            const auto& v = tets[ti].v;
            for (int i = 0; i < 4; ++i)
                for (int j = i + 1; j < 4; ++j) {
                    const auto eit = edgeTets.find(edgeKeyOf(
                        v[static_cast<std::size_t>(i)], v[static_cast<std::size_t>(j)]));
                    if (eit == edgeTets.end()) continue;
                    auto& vec = eit->second;
                    vec.erase(std::remove(vec.begin(), vec.end(), ti), vec.end());
                    if (vec.empty()) edgeTets.erase(eit);
                }
        }
    };
    registerTet(0);

    // Constrained faces (sorted keys), validated against the jittered
    // working points and deduplicated. A face becomes active once all
    // three vertices have been inserted (activation index = largest
    // vertex index): from then on, conflict cavities may not cross it,
    // so the face stays a face of the tessellation unless a later point
    // cannot be inserted under it (see the per-point fallback below).
    std::unordered_map<FaceKey, std::uint32_t, FaceKeyHash> constraintActivate;
    constraintActivate.reserve(constrainedFaces.size() * 2 + 1);
    std::uint32_t minActivate = UINT32_MAX;
    for (const auto& f : constrainedFaces) {
        if (f[0] >= n || f[1] >= n || f[2] >= n) continue;
        if (f[0] == f[1] || f[1] == f[2] || f[0] == f[2]) continue;
        const FaceKey key = faceKey(f[0], f[1], f[2]);
        if (constraintActivate.count(key)) continue;
        const Pt3& pa = pts[key[0]];
        const Pt3& pb = pts[key[1]];
        const Pt3& pc = pts[key[2]];
        const long double ux = static_cast<long double>(pb[0]) - pa[0];
        const long double uy = static_cast<long double>(pb[1]) - pa[1];
        const long double uz = static_cast<long double>(pb[2]) - pa[2];
        const long double vx = static_cast<long double>(pc[0]) - pa[0];
        const long double vy = static_cast<long double>(pc[1]) - pa[1];
        const long double vz = static_cast<long double>(pc[2]) - pa[2];
        const long double cx = uy * vz - uz * vy;
        const long double cy = uz * vx - ux * vz;
        const long double cz = ux * vy - uy * vx;
        if (cx * cx + cy * cy + cz * cz == 0.0L) continue; // collinear: never a face
        const std::uint32_t act = std::max({f[0], f[1], f[2]});
        constraintActivate.emplace(key, act);
        minActivate = std::min(minActivate, act);
    }
    res.constraintsTotal = constraintActivate.size();
    auto isActiveConstraint = [&](const FaceKey& key, std::uint32_t pi) {
        const auto it = constraintActivate.find(key);
        return it != constraintActivate.end() && it->second < pi;
    };
    // Formation flips may never delete a face that has activated (<= pi):
    // those are the constraints being enforced right now, including ones
    // completing at this very point. Phase 2 passes pi = n, protecting all.
    auto isProtectedFace = [&](const FaceKey& key, std::uint32_t pi) {
        const auto it = constraintActivate.find(key);
        return it != constraintActivate.end() && it->second <= pi;
    };

    std::uint32_t hint = 0;              // a tet near the last insertion
    std::vector<std::uint32_t> marks;    // per-tet visit stamp (no per-point clear)
    std::uint32_t generation = 0;
    // Per-point scratch, hoisted so the insertion loop does not reallocate
    // the cavity/boundary vectors for every point.
    std::vector<std::uint32_t> queue;
    std::vector<std::uint32_t> conflict;
    std::vector<FaceKey> boundary;
    std::vector<std::uint32_t> boundaryOpp; // cavity-side apex per boundary face
    queue.reserve(64);
    conflict.reserve(64);
    boundary.reserve(64);
    boundaryOpp.reserve(64);

    // ---- Formation flips (phase 2, after the last insertion) -------------
    // A constrained face may never form during insertion (a piercing
    // edge, or the other diagonal of a cocircular quad). These flips
    // create such faces locally over the finished tessellation. Logic
    // mirrors front_recovery.cpp (2-3 flips, segment recovery, 3-2 last
    // resort), adapted to the live RawTet / faceTets / edgeTets
    // bookkeeping and protected-face rules above. They deliberately do
    // NOT run at each face's activation moment: circumsphere cavities
    // grown afterwards over the locally non-Delaunay region are no
    // longer star-shaped, cascading into skipped points (measured).
    auto sub3 = [](const Pt3& a, const Pt3& b) {
        return Pt3{a[0] - b[0], a[1] - b[1], a[2] - b[2]};
    };
    auto dot3 = [](const Pt3& a, const Pt3& b) {
        return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
    };
    auto cross3 = [](const Pt3& a, const Pt3& b) {
        return Pt3{a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2],
                   a[0] * b[1] - a[1] * b[0]};
    };
    auto apexOfTet = [](const RawTet& t, const FaceKey& face) {
        for (const std::uint32_t v : t.v)
            if (v != face[0] && v != face[1] && v != face[2]) return v;
        return UINT32_MAX;
    };
    auto segmentCrossesFace = [&](const Pt3& a, const Pt3& b, const FaceKey& face) {
        const Pt3& p0 = pts[face[0]];
        const Pt3& p1 = pts[face[1]];
        const Pt3& p2 = pts[face[2]];
        const Pt3 nrm = cross3(sub3(p1, p0), sub3(p2, p0));
        const double da = dot3(sub3(a, p0), nrm);
        const double db = dot3(sub3(b, p0), nrm);
        if (!(da * db < 0.0)) return false;
        const double t = da / (da - db);
        const Pt3 x{a[0] + t * (b[0] - a[0]), a[1] + t * (b[1] - a[1]),
                    a[2] + t * (b[2] - a[2])};
        auto sameSide = [&](const Pt3& u0, const Pt3& u1, const Pt3& q) {
            const Pt3 u = sub3(u1, u0);
            return dot3(cross3(u, sub3(x, u0)), cross3(u, sub3(q, u0))) > 0.0;
        };
        return sameSide(p0, p1, p2) && sameSide(p1, p2, p0) && sameSide(p2, p0, p1);
    };
    auto replaceTetsInternal = [&](const std::vector<std::uint32_t>& removed,
                                   const std::vector<std::array<std::uint32_t, 4>>& added) {
        for (const std::uint32_t ti : removed) {
            tets[ti].alive = false;
            unregisterTet(ti);
        }
        for (const auto& nt : added) {
            RawTet t{nt, true};
            fixOrientation(t, pts);
            const auto idx = static_cast<std::uint32_t>(tets.size());
            tets.push_back(t);
            registerTet(idx);
            hint = idx;
        }
    };
    // 2-3 flip of `face` (two incident tets, apexes d and e): valid when
    // edge (d,e) crosses the face interior and every new tet is positive.
    auto tryFlip23 = [&](const FaceKey& face, std::uint32_t pi) {
        if (isProtectedFace(face, pi)) return false;
        const auto it = faceTets.find(face);
        if (it == faceTets.end() || it->second.n != 2) return false;
        const std::uint32_t t0 = it->second.t[0];
        const std::uint32_t t1 = it->second.t[1];
        const std::uint32_t d = apexOfTet(tets[t0], face);
        const std::uint32_t e = apexOfTet(tets[t1], face);
        if (d == UINT32_MAX || e == UINT32_MAX) return false;
        if (!segmentCrossesFace(pts[d], pts[e], face)) return false;
        const std::uint32_t a = face[0], b = face[1], c = face[2];
        std::vector<std::array<std::uint32_t, 4>> next;
        next.reserve(3);
        for (auto nt : {std::array<std::uint32_t, 4>{a, b, d, e},
                        std::array<std::uint32_t, 4>{b, c, d, e},
                        std::array<std::uint32_t, 4>{c, a, d, e}}) {
            long double vol = orient3d(pts[nt[0]], pts[nt[1]], pts[nt[2]], pts[nt[3]]);
            if (vol < 0.0L) {
                std::swap(nt[1], nt[2]);
                vol = -vol;
            }
            if (!(vol > 0.0L)) return false;
            next.push_back(nt);
        }
        replaceTetsInternal({t0, t1}, next);
        return true;
    };
    auto edgeExistsInternal = [&](std::uint32_t a, std::uint32_t b) {
        return a == b || edgeTets.count(edgeKeyOf(a, b)) != 0;
    };
    // Segment recovery by 2-3 flips of the faces the segment pierces.
    // The pierced faces are found by walking the segment tet-to-tet from
    // a (visibility walk), not by scanning every face: a global scan per
    // flip made stubborn faces cost minutes on large meshes.
    auto recoverEdgeInternal = [&](std::uint32_t a, std::uint32_t b, std::uint32_t pi) {
        if (edgeExistsInternal(a, b)) return true;
        const Pt3& pa = pts[a];
        const Pt3& pb = pts[b];
        auto tetHasVert = [](const std::array<std::uint32_t, 4>& v, std::uint32_t x) {
            return v[0] == x || v[1] == x || v[2] == x || v[3] == x;
        };
        for (int iter = 0; iter < 128; ++iter) {
            if (edgeExistsInternal(a, b)) return true;
            // Walk: first tet incident to a whose opposite face the
            // segment pierces, then across pierced faces to a tet at b.
            std::vector<std::uint32_t> startTets;
            {
                const auto vit = facesAtVertex.find(a);
                if (vit == facesAtVertex.end()) return false;
                for (const auto& face : vit->second) {
                    const auto fit = faceTets.find(face);
                    if (fit == faceTets.end()) continue;
                    for (std::uint8_t k = 0; k < fit->second.n; ++k) {
                        const std::uint32_t ti = fit->second.t[k];
                        if (std::find(startTets.begin(), startTets.end(), ti) ==
                            startTets.end())
                            startTets.push_back(ti);
                    }
                }
            }
            FaceKey pierced{};
            std::uint32_t prevTet = UINT32_MAX;
            bool havePierced = false;
            for (const auto ti : startTets) {
                if (!tets[ti].alive) continue;
                const auto& v = tets[ti].v;
                if (tetHasVert(v, b)) return true; // edge (a,b) is a tet edge
                std::array<std::uint32_t, 3> opp{};
                int k = 0;
                for (const auto vert : v)
                    if (vert != a) opp[static_cast<std::size_t>(k++)] = vert;
                const FaceKey oppKey = faceKey(opp[0], opp[1], opp[2]);
                if (segmentCrossesFace(pa, pb, oppKey)) {
                    pierced = oppKey;
                    prevTet = ti;
                    havePierced = true;
                    break;
                }
            }
            if (!havePierced) return edgeExistsInternal(a, b);
            std::vector<FaceKey> crossed;
            for (std::size_t step = 0; step < tets.size() + 16; ++step) {
                crossed.push_back(pierced);
                const auto fit = faceTets.find(pierced);
                if (fit == faceTets.end() || fit->second.n != 2) break;
                const std::uint32_t t0 = fit->second.t[0];
                const std::uint32_t t1 = fit->second.t[1];
                if (t0 != prevTet && t1 != prevTet) break;
                const std::uint32_t nextTet = (t0 == prevTet) ? t1 : t0;
                if (tetHasVert(tets[nextTet].v, b)) break; // reached b's star
                bool advanced = false;
                std::array<FaceKey, 4> keys;
                faceKeysOf(tets[nextTet].v, keys);
                for (const auto& key : keys) {
                    if (key == pierced) continue;
                    if (segmentCrossesFace(pa, pb, key)) {
                        pierced = key;
                        prevTet = nextTet;
                        advanced = true;
                        break;
                    }
                }
                if (!advanced) break;
            }
            if (crossed.empty()) return false;
            bool applied = false;
            for (const auto& face : crossed)
                if (tryFlip23(face, pi)) {
                    applied = true;
                    break;
                }
            if (!applied) break;
        }
        return edgeExistsInternal(a, b);
    };
    // 3-2 flip around edge (a,b): the three incident tets become the two
    // tets sharing the outer triangle. Valid only when segment (a,b)
    // pierces that triangle (otherwise the new tets would leave the
    // union), every new tet is positive, and no deleted internal face
    // is protected. With `target` set, only a flip creating exactly
    // that face is applied (formation last resort).
    auto flip32General = [&](std::uint32_t a, std::uint32_t b, std::uint32_t pi,
                             const FaceKey* target) {
        const auto eit = edgeTets.find(edgeKeyOf(a, b));
        if (eit == edgeTets.end()) return false;
        const std::vector<std::uint32_t> incident = eit->second;
        if (incident.size() != 3) return false;
        std::vector<std::uint32_t> outer;
        for (const auto ti : incident)
            for (const auto v : tets[ti].v)
                if (v != a && v != b &&
                    std::find(outer.begin(), outer.end(), v) == outer.end())
                    outer.push_back(v);
        if (outer.size() != 3) return false;
        const FaceKey outerFace = faceKey(outer[0], outer[1], outer[2]);
        if (target && outerFace != *target) return false;
        if (!segmentCrossesFace(pts[a], pts[b], outerFace)) return false;
        for (const auto p : outer)
            if (isProtectedFace(faceKey(a, b, p), pi)) return false;
        std::vector<std::array<std::uint32_t, 4>> next;
        next.reserve(2);
        for (auto nt : {std::array<std::uint32_t, 4>{a, outer[0], outer[1], outer[2]},
                        std::array<std::uint32_t, 4>{b, outer[0], outer[1], outer[2]}}) {
            long double vol = orient3d(pts[nt[0]], pts[nt[1]], pts[nt[2]], pts[nt[3]]);
            if (vol < 0.0L) {
                std::swap(nt[1], nt[2]);
                vol = -vol;
            }
            if (!(vol > 0.0L)) return false;
            next.push_back(nt);
        }
        replaceTetsInternal(incident, next);
        return true;
    };
    auto recoverFaceInternal = [&](const FaceKey& target, std::uint32_t pi) {
        if (faceTets.count(target)) return true;
        // Direct 2-3 fill: a face holding one target vertex whose two
        // apexes are the other two target vertices.
        auto fillSearch = [&]() {
            std::vector<FaceKey> candidates;
            for (int xi = 0; xi < 3; ++xi) {
                const std::uint32_t x = target[static_cast<std::size_t>(xi)];
                const std::uint32_t y = target[static_cast<std::size_t>((xi + 1) % 3)];
                const std::uint32_t z = target[static_cast<std::size_t>((xi + 2) % 3)];
                const auto vit = facesAtVertex.find(x);
                if (vit == facesAtVertex.end()) continue;
                for (const auto& face : vit->second) {
                    const auto fit = faceTets.find(face);
                    if (fit == faceTets.end() || fit->second.n != 2) continue;
                    const std::uint32_t d = apexOfTet(tets[fit->second.t[0]], face);
                    const std::uint32_t e = apexOfTet(tets[fit->second.t[1]], face);
                    if ((d == y && e == z) || (d == z && e == y))
                        candidates.push_back(face);
                }
            }
            std::sort(candidates.begin(), candidates.end());
            candidates.erase(std::unique(candidates.begin(), candidates.end()),
                             candidates.end());
            for (const auto& face : candidates)
                if (tryFlip23(face, pi)) return true;
            return false;
        };
        if (fillSearch()) return true;
        bool edgesRecovered = true;
        for (int e = 0; e < 3; ++e)
            if (!recoverEdgeInternal(target[static_cast<std::size_t>(e)],
                                     target[static_cast<std::size_t>((e + 1) % 3)], pi))
                edgesRecovered = false;
        if (edgesRecovered && fillSearch()) return true;
        // Last resort: merge the three tets around an edge whose outer
        // vertices are exactly the target triangle. Candidate edges are
        // enumerated locally: each incident tet of the flip edge holds
        // two target vertices, so it appears among the tets incident to
        // a target edge (no whole-mesh scan).
        {
            std::vector<std::pair<std::uint32_t, std::uint32_t>> candEdges;
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t x = target[static_cast<std::size_t>(e)];
                const std::uint32_t y = target[static_cast<std::size_t>((e + 1) % 3)];
                const auto eit = edgeTets.find(edgeKeyOf(x, y));
                if (eit == edgeTets.end()) continue;
                for (const auto ti : eit->second) {
                    if (!tets[ti].alive) continue;
                    const auto v = tets[ti].v;
                    for (int i = 0; i < 4; ++i)
                        for (int j = i + 1; j < 4; ++j) {
                            std::uint32_t a = v[static_cast<std::size_t>(i)];
                            std::uint32_t b = v[static_cast<std::size_t>(j)];
                            if (std::find(target.begin(), target.end(), a) != target.end() ||
                                std::find(target.begin(), target.end(), b) != target.end())
                                continue;
                            if (a > b) std::swap(a, b);
                            candEdges.emplace_back(a, b);
                        }
                }
            }
            std::sort(candEdges.begin(), candEdges.end());
            candEdges.erase(std::unique(candEdges.begin(), candEdges.end()), candEdges.end());
            for (const auto& [a, b] : candEdges)
                if (flip32General(a, b, pi, &target)) return true;
        }
        return faceTets.count(target) != 0;
    };
    // Point-in-tet test for the location fallback scan below.
    auto tetContainsPoint = [&](std::uint32_t ti, const Pt3& pt) {
        const auto& v = tets[ti].v;
        for (int f = 0; f < 4; ++f) {
            std::array<std::uint32_t, 3> face{};
            std::uint32_t opp = 0;
            int k = 0;
            for (int j = 0; j < 4; ++j) {
                if (j != f) face[static_cast<std::size_t>(k++)] = v[static_cast<std::size_t>(j)];
                else opp = v[static_cast<std::size_t>(j)];
            }
            const long double s = orient3d(pts[face[0]], pts[face[1]], pts[face[2]], pt);
            const long double s0 = orient3d(pts[face[0]], pts[face[1]], pts[face[2]], pts[opp]);
            if (s * s0 < 0.0L) return false;
        }
        return true;
    };
    for (std::uint32_t pi = 0; pi < n; ++pi) {
        queue.clear();
        conflict.clear();
        boundary.clear();
        boundaryOpp.clear();
        const Pt3& p = pts[pi];
        // Point location by walking: cross the face p is outside of, using
        // the tet's positive orientation (orient3d(face, p) < 0 means outside).
        std::uint32_t cur = hint < tets.size() && tets[hint].alive ? hint : 0;
        // Visibility walks can cycle in locally non-Delaunay regions
        // (phase-2 flips run only after insertion, but truncated
        // cavities during insertion can still stall a walk), and
        // tets.size() includes every dead entry ever appended: bound
        // by live count and an absolute cap, then fall back to a
        // containing-tet scan below.
        const std::size_t walkLimit =
            std::min<std::size_t>(4 * aliveCount + 16, 4096);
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
            for (std::uint8_t k2 = 0; k2 < ft.n; ++k2) {
                const std::uint32_t nb = ft.t[k2];
                if (nb != cur && tets[nb].alive) next = nb;
            }
            if (next == std::uint32_t(-1)) break;
            cur = next;
        }
        // Locate the containing tet robustly: the walk may have stalled
        // or cycled in a non-Delaunay patch. A containing tet is always
        // in conflict (its ball contains the tet), so seeding cavities
        // from it avoids the whole-mesh first-conflict scans below.
        // Recent tets are scanned first (hint locality: consecutive
        // points are usually neighbours).
        if (!tets[cur].alive || !tetContainsPoint(cur, p)) {
            for (std::size_t idx = tets.size(); idx-- > 0;) {
                const auto ti = static_cast<std::uint32_t>(idx);
                if (tets[ti].alive && tetContainsPoint(ti, p)) {
                    cur = ti;
                    break;
                }
            }
        }

        auto inConflict = [&](std::uint32_t ti) {
            return insphere(pts[tets[ti].v[0]], pts[tets[ti].v[1]], pts[tets[ti].v[2]],
                            pts[tets[ti].v[3]], p) > 0.0;
        };
        // Conflict cavity growth from the located tet. With
        // blockConstraints, growth stops at active constrained faces, so
        // the cavity boundary includes them and the fan below recreates
        // them. Fills conflict/boundary/boundaryOpp; false when empty.
        auto growCavity = [&](bool blockConstraints) {
            conflict.clear();
            boundary.clear();
            boundaryOpp.clear();
            queue.clear();
            if (marks.size() < tets.size()) marks.resize(tets.size(), 0);
            ++generation;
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
                    if (blockConstraints && isActiveConstraint(key, pi)) continue;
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
            if (conflict.empty()) return false;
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
                    if (internal) continue;
                    boundary.push_back(key);
                    std::uint32_t opp = UINT32_MAX;
                    for (const std::uint32_t v : tets[ti].v)
                        if (v != key[0] && v != key[1] && v != key[2]) opp = v;
                    boundaryOpp.push_back(opp);
                }
            }
            return true;
        };
        // The fan over the cavity boundary partitions the cavity iff the
        // cavity is star-shaped w.r.t. p: p must lie on the cavity side of
        // every boundary face plane (same side as that face's cavity apex)
        // and the fan volumes must add up to the cavity volume. A cavity
        // truncated by constrained faces can fail this (the Bowyer-Watson
        // star-shapedness guarantee only holds for the unconstrained
        // conflict region); callers then fall back per point below.
        auto cavityValid = [&]() {
            long double cavityVol = 0.0L;
            for (const std::uint32_t ti : conflict) {
                const auto& v = tets[ti].v;
                cavityVol += std::abs(orient3d(pts[v[0]], pts[v[1]], pts[v[2]], pts[v[3]]));
            }
            if (!(cavityVol > 0.0L)) return false;
            long double fanVol = 0.0L;
            for (std::size_t bi = 0; bi < boundary.size(); ++bi) {
                const FaceKey& key = boundary[bi];
                const std::uint32_t opp = boundaryOpp[bi];
                if (opp == UINT32_MAX) return false;
                const long double sp =
                    orient3d(pts[key[0]], pts[key[1]], pts[key[2]], p);
                const long double so =
                    orient3d(pts[key[0]], pts[key[1]], pts[key[2]], pts[opp]);
                if (!(sp * so > 0.0L)) return false; // coplanar or wrong side
                fanVol += std::abs(sp);
            }
            return std::abs(fanVol - cavityVol) <= 1e-7L * cavityVol;
        };

        // Insertion order per point: constrained Bowyer-Watson cavity
        // (cannot cross active faces), then the unconstrained cavity.
        // A point whose cavities both fail validation is skipped: in a
        // Delaunay mesh the unconstrained cavity is always star-shaped,
        // so failures only occur at constrained truncations, and
        // inserting anyway (e.g. by tet split) leaves a non-Delaunay
        // patch that invalidates later cavities in a cascade (measured
        // on the thick-prism case: thousands of split insertions,
        // front-face survival collapsing, recovery storming for
        // minutes). Skipping keeps the mesh Delaunay for the next point.
        const bool tryConstrained =
            !constraintActivate.empty() && pi > minActivate;
        bool inserted = false;
        auto applyFan = [&]() {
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
            inserted = true;
        };
        if (tryConstrained) {
            if (growCavity(true) && cavityValid()) applyFan();
        }
        if (!inserted) {
            if (growCavity(false) && cavityValid()) applyFan();
        }
        if (!inserted) ++res.skippedPoints;
    }

    // Phase 2 - formation flips for faces that never formed during
    // insertion. Doing this after the last point is in (rather than at
    // each face's activation moment) keeps every Bowyer-Watson cavity
    // valid: formation flips leave the mesh locally non-Delaunay, and
    // circumsphere cavities grown over such a region are no longer
    // star-shaped, which cascades into skipped points and fallback
    // cavities crossing formed faces. No insertions remain to poison
    // here. Faces are attempted in activation order; every constrained
    // face is protected (pi = n), so a formation flip never deletes
    // another constrained face. Faces no flip sequence can form stay
    // absent for the caller's own recovery.
    if (maintainEdges) {
        std::vector<FaceKey> missing;
        for (const auto& [key, act] : constraintActivate) {
            (void)act;
            if (!faceTets.count(key)) missing.push_back(key);
        }
        std::sort(missing.begin(), missing.end(), [&](const FaceKey& a, const FaceKey& b) {
            const std::uint32_t aa = constraintActivate.at(a);
            const std::uint32_t ab = constraintActivate.at(b);
            return aa != ab ? aa < ab : a < b;
        });
        // Retry rounds: forming one face can make a neighbouring missing
        // face flippable, mirroring the recovery loop in front_recovery.
        const std::size_t maxRounds =
            std::min<std::size_t>(4 * missing.size() + 100, 32);
        for (std::size_t round = 0; round < maxRounds; ++round) {
            bool progress = false;
            const bool reverse = (round % 2) == 1;
            for (std::size_t mi = 0; mi < missing.size(); ++mi) {
                const FaceKey& key = missing[reverse ? missing.size() - 1 - mi : mi];
                if (faceTets.count(key)) continue;
                if (recoverFaceInternal(key, static_cast<std::uint32_t>(n))) progress = true;
            }
            if (!progress) break;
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
    // Constraint survival in the final tessellation (before any caller
    // recovery flips): count faces present among tet faces.
    {
        std::unordered_map<FaceKey, std::uint8_t, FaceKeyHash> present;
        present.reserve(res.tets.size() * 2 + 1);
        for (const auto& t : res.tets) {
            std::array<FaceKey, 4> keys;
            faceKeysOf(t.v, keys);
            for (const auto& key : keys) present[key] = 1;
        }
        std::size_t kept = 0;
        for (const auto& [key, act] : constraintActivate) {
            (void)act;
            if (present.count(key)) ++kept;
        }
        res.constraintsKept = kept;
    }
    res.ok = true;
    return res;
}

} // namespace

DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points) {
    return delaunay3dImpl(points, {});
}

DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points,
                          const std::vector<std::array<std::uint32_t, 3>>& constrainedFaces) {
    return delaunay3dImpl(points, constrainedFaces);
}

} // namespace meshgen
