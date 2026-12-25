#pragma once

// Shared 3D geometry primitives for the surface remesher. Every meshgen
// detail namespace uses these instead of redefining its own Pt/vector ops.

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace meshgen {
namespace geom {

using Pt = std::array<double, 3>;

inline Pt sub(const Pt& a, const Pt& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
inline Pt add(const Pt& a, const Pt& b) { return {a[0] + b[0], a[1] + b[1], a[2] + b[2]}; }
inline Pt scale(const Pt& a, double t) { return {a[0] * t, a[1] * t, a[2] * t}; }
inline Pt lerp(const Pt& a, const Pt& b, double t) {
    return {a[0] + (b[0] - a[0]) * t, a[1] + (b[1] - a[1]) * t, a[2] + (b[2] - a[2]) * t};
}
inline double dot3(const Pt& a, const Pt& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
inline Pt cross3(const Pt& a, const Pt& b) {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}
inline double len3(const Pt& a) { return std::sqrt(dot3(a, a)); }

inline Pt triNormal(const Pt& a, const Pt& b, const Pt& c) {
    return cross3(sub(b, a), sub(c, a));
}

// Interior angle at p between segments p->x and p->y, in degrees.
inline double angleAtDeg(const Pt& p, const Pt& x, const Pt& y) {
    const Pt u = sub(x, p), v = sub(y, p);
    const double lu = len3(u), lv = len3(v);
    if (lu <= 0.0 || lv <= 0.0) return 0.0;
    return std::acos(std::clamp(dot3(u, v) / (lu * lv), -1.0, 1.0)) * 180.0 /
           3.14159265358979323846;
}

// Median of a copy of the values (empty -> 0).
inline double median(std::vector<double> v) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

// Cleans a face loop of a cell built by extrusion: drops consecutive repeats
// and the closing repeat, and returns false when fewer than three distinct
// vertices remain (the face collapsed and the cell does not have it). Shared
// by the boundary-layer builder and its prism subdivision so both drop
// exactly the same faces.
template <typename Id>
inline bool cleanFaceLoop(std::vector<Id>& loop) {
    std::vector<Id> clean;
    for (const Id v : loop)
        if (clean.empty() || clean.back() != v) clean.push_back(v);
    if (clean.size() > 1 && clean.front() == clean.back()) clean.pop_back();
    std::vector<Id> uniq = clean;
    std::sort(uniq.begin(), uniq.end());
    uniq.erase(std::unique(uniq.begin(), uniq.end()), uniq.end());
    if (uniq.size() < 3) return false;
    loop = std::move(clean);
    return true;
}

} // namespace geom
} // namespace meshgen
