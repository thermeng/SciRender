#pragma once

// Shared SurfaceMesh fixtures for the 3D mesher tests: welded indexed
// icosphere and finite cylinder (side + cap fans), both watertight.

#include "meshgen/surface.h"

#include <array>
#include <cmath>
#include <map>
#include <utility>
#include <vector>

namespace meshgen {
namespace fixtures {

inline SurfaceMesh icosphere(double r, int subdiv) {
    const double t = (1.0 + std::sqrt(5.0)) / 2.0;
    SurfaceMesh s;
    const double raw[12][3] = {
        {-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0},
        {0, -1, t}, {0, 1, t}, {0, -1, -t}, {0, 1, -t},
        {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
    for (auto& v : raw) {
        const double len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
        s.verts.push_back({r * v[0] / len, r * v[1] / len, r * v[2] / len});
    }
    const std::uint32_t faces[20][3] = {
        {0, 11, 5}, {0, 5, 1}, {0, 1, 7}, {0, 7, 10}, {0, 10, 11},
        {1, 5, 9}, {5, 11, 4}, {11, 10, 2}, {10, 7, 6}, {7, 1, 8},
        {3, 9, 4}, {3, 4, 2}, {3, 2, 6}, {3, 6, 8}, {3, 8, 9},
        {4, 9, 5}, {2, 4, 11}, {6, 2, 10}, {8, 6, 7}, {9, 8, 1}};
    for (auto& f : faces) s.tris.push_back({f[0], f[1], f[2]});

    for (int step = 0; step < subdiv; ++step) {
        std::map<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t> mid;
        auto midpoint = [&](std::uint32_t a, std::uint32_t b) {
            if (a > b) std::swap(a, b);
            auto it = mid.find({a, b});
            if (it != mid.end()) return it->second;
            const auto& pa = s.verts[a];
            const auto& pb = s.verts[b];
            const double mx = 0.5 * (pa[0] + pb[0]);
            const double my = 0.5 * (pa[1] + pb[1]);
            const double mz = 0.5 * (pa[2] + pb[2]);
            const double len = std::sqrt(mx * mx + my * my + mz * mz);
            const auto id = static_cast<std::uint32_t>(s.verts.size());
            s.verts.push_back({r * mx / len, r * my / len, r * mz / len});
            mid[{a, b}] = id;
            return id;
        };
        std::vector<std::array<std::uint32_t, 3>> next;
        next.reserve(s.tris.size() * 4);
        for (const auto& tri : s.tris) {
            const auto a = tri[0], b = tri[1], c = tri[2];
            const auto ab = midpoint(a, b);
            const auto bc = midpoint(b, c);
            const auto ca = midpoint(c, a);
            next.push_back({a, ab, ca});
            next.push_back({b, bc, ab});
            next.push_back({c, ca, bc});
            next.push_back({ab, bc, ca});
        }
        s.tris = std::move(next);
    }
    return s;
}

// Latitude/longitude sphere, the triangulation STL exporters emit (many
// triangles meeting at each ring vertex, poles as fans). Cut-cell clip
// bugs that need a surface vertex a hair off a cell plane only show up on
// this pattern, not on an icosphere.
inline SurfaceMesh uvSphere(double r, int nLon, int nLat) {
    SurfaceMesh s;
    const double pi = 3.14159265358979323846;
    std::vector<std::vector<std::uint32_t>> ring(static_cast<std::size_t>(nLat - 1));
    for (int j = 1; j < nLat; ++j) {
        const double th = pi * j / nLat;
        for (int i = 0; i < nLon; ++i) {
            const double ph = 2.0 * pi * i / nLon;
            ring[static_cast<std::size_t>(j - 1)]
                .push_back(static_cast<std::uint32_t>(s.verts.size()));
            s.verts.push_back({r * std::sin(th) * std::cos(ph),
                               r * std::sin(th) * std::sin(ph),
                               r * std::cos(th)});
        }
    }
    const auto north = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({0.0, 0.0, r});
    const auto south = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({0.0, 0.0, -r});
    auto at = [&](int j, int i) {
        return ring[static_cast<std::size_t>(j)][static_cast<std::size_t>((i + nLon) % nLon)];
    };
    for (int i = 0; i < nLon; ++i) {
        s.tris.push_back({north, at(0, i), at(0, i + 1)});                    // top fan
        s.tris.push_back({south, at(nLat - 2, i + 1), at(nLat - 2, i)});      // bottom fan
    }
    for (int j = 0; j + 1 < nLat - 1; ++j)
        for (int i = 0; i < nLon; ++i) {
            s.tris.push_back({at(j, i), at(j + 1, i), at(j + 1, i + 1)});
            s.tris.push_back({at(j, i), at(j + 1, i + 1), at(j, i + 1)});
        }
    return s;
}

inline SurfaceMesh finiteCylinder(double r, double z0, double z1, int nSeg) {
    SurfaceMesh s;
    const double twoPi = 2.0 * 3.14159265358979323846;
    std::vector<std::uint32_t> bot, top;
    for (int i = 0; i < nSeg; ++i) {
        const double a = twoPi * i / nSeg;
        bot.push_back(static_cast<std::uint32_t>(s.verts.size()));
        s.verts.push_back({r * std::cos(a), r * std::sin(a), z0});
    }
    for (int i = 0; i < nSeg; ++i) {
        const double a = twoPi * i / nSeg;
        top.push_back(static_cast<std::uint32_t>(s.verts.size()));
        s.verts.push_back({r * std::cos(a), r * std::sin(a), z1});
    }
    const auto botC = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({0.0, 0.0, z0});
    const auto topC = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({0.0, 0.0, z1});
    for (int i = 0; i < nSeg; ++i) {
        const int j = (i + 1) % nSeg;
        // Side quad (outward winding).
        s.tris.push_back({bot[i], bot[j], top[j]});
        s.tris.push_back({bot[i], top[j], top[i]});
        // Caps (bottom -Z, top +Z).
        s.tris.push_back({botC, bot[j], bot[i]});
        s.tris.push_back({topC, top[i], top[j]});
    }
    return s;
}

// Watertight torus (major R, minor r) with consistent outward winding.
inline SurfaceMesh torus(double R, double r, int seg, int ring) {
    SurfaceMesh s;
    const double twoPi = 2.0 * 3.14159265358979323846;
    for (int i = 0; i < seg; ++i)
        for (int j = 0; j < ring; ++j) {
            const double u = twoPi * i / seg;
            const double v = twoPi * j / ring;
            const double cu = std::cos(u), su = std::sin(u);
            const double cv = std::cos(v), sv = std::sin(v);
            s.verts.push_back({(R + r * cv) * cu, (R + r * cv) * su, r * sv});
        }
    auto idx = [&](int i, int j) {
        return static_cast<std::uint32_t>((i % seg) * ring + (j % ring));
    };
    for (int i = 0; i < seg; ++i)
        for (int j = 0; j < ring; ++j) {
            const auto a = idx(i, j);
            const auto b = idx(i + 1, j);
            const auto c = idx(i + 1, j + 1);
            const auto d = idx(i, j + 1);
            s.tris.push_back({a, b, c});
            s.tris.push_back({a, c, d});
        }
    return s;
}

// Closed axis-aligned box surface (12 tris, welded corners).
inline SurfaceMesh boxSurface(const std::array<double, 3>& mn,
                              const std::array<double, 3>& mx) {
    SurfaceMesh s;
    const double x0 = mn[0], y0 = mn[1], z0 = mn[2];
    const double x1 = mx[0], y1 = mx[1], z1 = mx[2];
    s.verts = {{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0},
               {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
    s.tris = {{0, 2, 1}, {0, 3, 2},  // bottom (-Z)
              {4, 5, 6}, {4, 6, 7},  // top (+Z)
              {0, 1, 5}, {0, 5, 4},  // front (-Y)
              {2, 3, 7}, {2, 7, 6},  // back (+Y)
              {0, 4, 7}, {0, 7, 3},  // left (-X)
              {1, 2, 6}, {1, 6, 5}}; // right (+X)
    return s;
}

} // namespace fixtures
} // namespace meshgen
