#pragma once

// Shared triangle-quality metric and histogram for the surface remesher.
//
// Quality is 2r/R (inscribed radius / circumscribed radius), the metric used
// by surface-remesher logs: 1 = equilateral, 0 = degenerate. The histogram
// bins follow the usual remesher log bands (<0.001 ... <1.0). This header is
// header-only, Qt-free, and reports quality; callers decide whether to gate
// on it.

#include "meshgen/geometry_common.h"
#include "meshgen/surface.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>

namespace meshgen {

using Pt = geom::Pt;

// Per-triangle metrics in one shot: 2r/R quality, smallest interior angle
// (degrees) and area. Shared by the remesher, the aligned template and the
// repair code so each metric has exactly one implementation.
struct TriangleMetrics {
    double quality2rR = 0.0;
    double minAngleDeg = 0.0;
    double area = 0.0;
};
TriangleMetrics triangleMetrics(const std::array<double, 3>& a,
                                const std::array<double, 3>& b,
                                const std::array<double, 3>& c);

inline double triangleArea(const std::array<double, 3>& a,
                           const std::array<double, 3>& b,
                           const std::array<double, 3>& c) {
    return triangleMetrics(a, b, c).area;
}

// Smallest interior angle (degrees) of a triangle. One implementation shared
// by the remesher, the aligned template and the repair code. Inline end to
// end: the hot guards call this millions of times, so it must not route
// through the out-of-line triangleMetrics (which also pays for 2r/R and area).
inline double triangleMinAngleDeg(const std::array<double, 3>& a,
                                  const std::array<double, 3>& b,
                                  const std::array<double, 3>& c) {
    return std::min({geom::angleAtDeg(a, b, c), geom::angleAtDeg(b, a, c),
                     geom::angleAtDeg(c, a, b)});
}
inline double triMinAngleDeg(const std::array<double, 3>& a,
                             const std::array<double, 3>& b,
                             const std::array<double, 3>& c) {
    return triangleMinAngleDeg(a, b, c);
}

// 2r/R for the triangle (a,b,c). Returns 0 for degenerate/zero-area input and
// clamps round-off to [0,1]. O(1).
double triangleQuality2rR(const std::array<double, 3>& a,
                                const std::array<double, 3>& b,
                                const std::array<double, 3>& c);

// 13-bin histogram: <0.001, <0.01, <0.05, <0.1, <0.2, ..., <0.9,
// <1.0 (the last bin includes 1.0 and any round-off above 1).
struct QualityHistogram {
    static constexpr int kBins = 13;

    std::array<std::size_t, kBins> counts{};
    std::size_t total = 0;
    double minQ = std::numeric_limits<double>::infinity();

    void add(double q) {
        ++total;
        if (std::isfinite(q)) minQ = std::min(minQ, q);
        int bin = 0;
        if (q < 0.001) bin = 0;
        else if (q < 0.01) bin = 1;
        else if (q < 0.05) bin = 2;
        else if (q < 0.1) bin = 3;
        else if (q < 0.2) bin = 4;
        else if (q < 0.3) bin = 5;
        else if (q < 0.4) bin = 6;
        else if (q < 0.5) bin = 7;
        else if (q < 0.6) bin = 8;
        else if (q < 0.7) bin = 9;
        else if (q < 0.8) bin = 10;
        else if (q < 0.9) bin = 11;
        else bin = 12;
        counts[static_cast<std::size_t>(bin)] += 1;
    }

    double worst() const { return std::isfinite(minQ) ? minQ : 0.0; }
};

struct SurfaceQualityReport {
    std::size_t faces = 0;
    double worst = 0.0;
    double mean = 0.0;
    std::size_t subQuality = 0; // faces with q < minFaceQuality
    QualityHistogram histogram{};
};

// Assess a surface's triangle quality. O(F), deterministic, no mutation.
// `minFaceQuality` is a reporting threshold (0 = no sub-quality faces); this
// function never returns an ok/ failure flag.
SurfaceQualityReport assessSurfaceQuality(const SurfaceMesh& s,
                                                 double minFaceQuality);

} // namespace meshgen