#pragma once

// Triangle-soup surface input for the mesher (STL converted by callers).

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace meshgen {

struct SurfaceMesh {
    std::vector<std::array<double, 3>> verts;
    std::vector<std::array<std::uint32_t, 3>> tris;
};

// True when every triangle index refers to an existing vertex. Public
// entry points that dereference triangle indices check this first:
// malformed input must fail cleanly, never segfault.
inline bool triangleIndicesValid(const SurfaceMesh& s) {
    for (const auto& t : s.tris)
        for (const auto idx : t)
            if (idx >= s.verts.size()) return false;
    return true;
}

// Bounding-box diagonal (0 for an empty surface).
inline double bboxDiagonal(const SurfaceMesh& s) {
    if (s.verts.empty()) return 0.0;
    std::array<double, 3> mn = s.verts[0], mx = s.verts[0];
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) {
            mn[d] = std::min(mn[d], v[d]);
            mx[d] = std::max(mx[d], v[d]);
        }
    double d2 = 0.0;
    for (int d = 0; d < 3; ++d) {
        const double e = mx[d] - mn[d];
        d2 += e * e;
    }
    return std::sqrt(d2);
}

// Signed volume of one triangle's cone to the origin (long double
// accumulation inside the callers that sum it).
inline double triSignedVolume(const SurfaceMesh& s, std::uint32_t ti) {
    const auto& t = s.tris[ti];
    const auto& a = s.verts[t[0]];
    const auto& b = s.verts[t[1]];
    const auto& c = s.verts[t[2]];
    const long double v6 = static_cast<long double>(a[0]) * (b[1] * c[2] - b[2] * c[1]) +
                          static_cast<long double>(a[1]) * (b[2] * c[0] - b[0] * c[2]) +
                          static_cast<long double>(a[2]) * (b[0] * c[1] - b[1] * c[0]);
    return static_cast<double>(v6 / 6.0L);
}

// Signed volume enclosed by the given triangles (or all of them).
inline double signedVolume(const SurfaceMesh& s, const std::vector<std::uint32_t>& tris) {
    long double v = 0.0L;
    for (const auto ti : tris) v += static_cast<long double>(triSignedVolume(s, ti));
    return static_cast<double>(v);
}

inline double signedVolume(const SurfaceMesh& s) {
    std::vector<std::uint32_t> all(s.tris.size());
    for (std::uint32_t i = 0; i < all.size(); ++i) all[i] = i;
    return signedVolume(s, all);
}

} // namespace meshgen
