#include "core/plane_manipulator_model.h"

#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <algorithm>
#include <cmath>
#include <limits>
#include <vector>

namespace plane_manipulator {
namespace {

bool projectToScreen(const glm::dvec3& world, const glm::dmat4& view, const glm::dmat4& proj,
                     const glm::dvec4& viewport, glm::dvec2& outTopLeft) {
    const glm::dvec3 win = glm::project(world, view, proj, viewport);
    // glm::project: win.z in [0,1] if in front; reject points behind/invalid.
    if (!std::isfinite(win.x) || !std::isfinite(win.y) || !std::isfinite(win.z))
        return false;
    if (win.z < 0.0 || win.z > 1.0)
        return false;
    // Convert GL bottom-left window coords to top-left screen coords.
    outTopLeft.x = win.x;
    outTopLeft.y = viewport[1] + viewport[3] - win.y;
    return true;
}

double distancePointToSegment(const glm::dvec2& p, const glm::dvec2& a, const glm::dvec2& b) {
    const glm::dvec2 ab = b - a;
    const double len2 = glm::dot(ab, ab);
    if (len2 <= 1e-18)
        return glm::length(p - a);
    double t = glm::dot(p - a, ab) / len2;
    t = std::clamp(t, 0.0, 1.0);
    return glm::length(p - (a + ab * t));
}

double distanceToPolyline(const glm::dvec2& p, const std::vector<glm::dvec2>& pts, bool closed) {
    if (pts.empty())
        return std::numeric_limits<double>::infinity();
    double best = std::numeric_limits<double>::infinity();
    const size_t n = pts.size();
    const size_t segs = closed ? n : (n > 0 ? n - 1 : 0);
    for (size_t i = 0; i < segs; ++i) {
        const glm::dvec2& a = pts[i];
        const glm::dvec2& b = pts[(i + 1) % n];
        best = std::min(best, distancePointToSegment(p, a, b));
    }
    return best;
}

} // namespace

PlaneManipHandle hitTest(const PlaneManipState& s, const glm::dmat4& view, const glm::dmat4& proj,
                         const glm::dvec4& viewport, double xPx, double yPxTopLeft,
                         double pickRadiusPx) {
    if (!validPlaneNormal(s.normal) || !(s.handleScale > 0.0) || !std::isfinite(pickRadiusPx) ||
        pickRadiusPx < 0.0) {
        return PlaneManipHandle::None;
    }
    if (viewport[2] < 2.0 || viewport[3] < 2.0 ||
        !std::isfinite(viewport[2]) || !std::isfinite(viewport[3]))
        return PlaneManipHandle::None;

    const Basis b = makeBasis(s.normal);
    const glm::dvec2 pick{xPx, yPxTopLeft};
    const double scale = s.handleScale;

    double bestDist = pickRadiusPx;
    PlaneManipHandle best = PlaneManipHandle::None;

    // Slide handle: segment along normal, offset outside rings to avoid overlap.
    {
        glm::dvec2 p0, p1;
        const glm::dvec3 start = s.origin + b.n * (kSlideStart * scale);
        const glm::dvec3 tip = s.origin + b.n * ((kSlideStart + kSlideLength) * scale);
        if (projectToScreen(start, view, proj, viewport, p0) &&
            projectToScreen(tip, view, proj, viewport, p1)) {
            const double d = distancePointToSegment(pick, p0, p1);
            if (d <= bestDist) {
                bestDist = d;
                best = PlaneManipHandle::Slide;
            }
        }
    }

    // Tilt rings: sample polyline in u/n (TiltU) and v/n (TiltV) planes.
    auto ringDist = [&](const glm::dvec3& axisA, const glm::dvec3& axisB) {
        std::vector<glm::dvec2> pts;
        pts.reserve(kRingSegments);
        for (int i = 0; i < kRingSegments; ++i) {
            const double a = (2.0 * glm::pi<double>() * static_cast<double>(i)) /
                             static_cast<double>(kRingSegments);
            const glm::dvec3 w = s.origin + (axisA * std::cos(a) + axisB * std::sin(a)) *
                                                  (kRingRadius * scale);
            glm::dvec2 sp;
            if (projectToScreen(w, view, proj, viewport, sp))
                pts.push_back(sp);
        }
        // If many points projected, treat as closed polyline; if sparse, still check.
        if (pts.size() < 2)
            return std::numeric_limits<double>::infinity();
        return distanceToPolyline(pick, pts, pts.size() == static_cast<size_t>(kRingSegments));
    };

    {
        const double d = ringDist(b.u, b.n); // u/n plane
        if (d < bestDist) {
            bestDist = d;
            best = PlaneManipHandle::TiltU;
        }
    }
    {
        const double d = ringDist(b.v, b.n); // v/n plane
        if (d < bestDist) {
            bestDist = d;
            best = PlaneManipHandle::TiltV;
        }
    }

    return best;
}

glm::dvec3 applySlide(const PlaneManipState& s, double screenDeltaAlongAxis, double worldPerPixel) {
    const double dist = screenDeltaAlongAxis * worldPerPixel;
    if (!std::isfinite(dist))
        return s.origin;
    return slideOrigin(s.origin, s.normal, dist);
}

glm::dvec3 applyTilt(const PlaneManipState& s, PlaneManipHandle handle, double radians) {
    if (!validPlaneNormal(s.normal) || !std::isfinite(radians))
        return s.normal;
    const Basis b = makeBasis(s.normal);
    glm::dvec3 axis{0.0};
    if (handle == PlaneManipHandle::TiltU)
        axis = b.v; // rotate in n/u plane around v
    else if (handle == PlaneManipHandle::TiltV)
        axis = b.u; // rotate in n/v plane around u
    else
        return glm::normalize(s.normal);
    return tiltNormal(s.normal, axis, radians);
}

} // namespace plane_manipulator
