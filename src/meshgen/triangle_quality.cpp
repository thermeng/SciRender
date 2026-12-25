#include "meshgen/triangle_quality.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace meshgen {

TriangleMetrics triangleMetrics(const std::array<double, 3>& a,
                                const std::array<double, 3>& b,
                                const std::array<double, 3>& c) {
    TriangleMetrics m;
    const geom::Pt ab = geom::sub(b, a);
    const geom::Pt bc = geom::sub(c, b);
    const geom::Pt ca = geom::sub(a, c);
    const double ab2 = geom::dot3(ab, ab);
    const double bc2 = geom::dot3(bc, bc);
    const double ca2 = geom::dot3(ca, ca);

    // Area: half the cross-product length.
    m.area = 0.5 * geom::len3(geom::cross3(ab, geom::sub(c, a)));

    // 2r/R: r = area / semiperimeter, R = abc / (4 area).
    const double abL = std::sqrt(ab2), bcL = std::sqrt(bc2), caL = std::sqrt(ca2);
    if (abL > 0.0 && bcL > 0.0 && caL > 0.0 && m.area > 0.0) {
        const double r = 2.0 * m.area / (abL + bcL + caL);
        const double R = abL * bcL * caL / (4.0 * m.area);
        m.quality2rR = R > 0.0 ? std::clamp(2.0 * r / R, 0.0, 1.0) : 0.0;
    }

    // Smallest interior angle.
    m.minAngleDeg = triangleMinAngleDeg(a, b, c);
    return m;
}

SurfaceQualityReport assessSurfaceQuality(const SurfaceMesh& s,
                                                 double minFaceQuality) {
    SurfaceQualityReport r;
    r.faces = s.tris.size();
    if (r.faces == 0) return r;
    const double threshold = (std::isfinite(minFaceQuality) && minFaceQuality > 0.0)
                                ? minFaceQuality
                                : 0.0;
    double sum = 0.0;
    for (const auto& t : s.tris) {
        const double q = triangleMetrics(s.verts[t[0]], s.verts[t[1]], s.verts[t[2]]).quality2rR;
        r.histogram.add(q);
        sum += q;
        if (q < threshold) ++r.subQuality;
    }
    r.worst = r.histogram.worst();
    r.mean = sum / static_cast<double>(r.faces);
    return r;
}

double triangleQuality2rR(const std::array<double, 3>& a,
                                const std::array<double, 3>& b,
                                const std::array<double, 3>& c) {
    return triangleMetrics(a, b, c).quality2rR;
}
} // namespace meshgen
