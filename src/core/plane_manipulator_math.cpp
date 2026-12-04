#include "core/plane_manipulator_math.h"

#include <glm/gtc/quaternion.hpp>

#include <cmath>

namespace plane_manipulator {

bool validPlaneNormal(const glm::dvec3& n) {
    if (!std::isfinite(n.x) || !std::isfinite(n.y) || !std::isfinite(n.z)) return false;
    return glm::length(n) > 1e-8;
}

Basis makeBasis(const glm::dvec3& normal) {
    Basis b;
    if (!validPlaneNormal(normal)) return b;
    b.n = glm::normalize(normal);
    const glm::dvec3 ref = (std::abs(b.n.z) < 0.9999999) ? glm::dvec3(0, 0, 1)
                                                          : glm::dvec3(0, 1, 0);
    b.u = glm::normalize(glm::cross(ref, b.n));
    b.v = glm::cross(b.n, b.u);
    return b;
}

glm::dvec3 slideOrigin(const glm::dvec3& origin, const glm::dvec3& normal, double distance) {
    if (!validPlaneNormal(normal)) return origin;
    if (!std::isfinite(distance)) return origin;
    return origin + glm::normalize(normal) * distance;
}

glm::dvec3 tiltNormal(const glm::dvec3& normal, const glm::dvec3& axis, double radians) {
    const glm::dvec3 n = validPlaneNormal(normal) ? glm::normalize(normal) : glm::dvec3(0, 0, 1);
    if (!validPlaneNormal(normal) || !validPlaneNormal(axis) || !std::isfinite(radians)) return n;
    const glm::dquat q = glm::angleAxis(radians, glm::normalize(axis));
    const glm::dvec3 r = q * n;
    return validPlaneNormal(r) ? glm::normalize(r) : n;
}

ViewBasis makeViewBasis(const glm::dmat4& view) {
    ViewBasis b;
    // glm is column-major: the camera's world-space axes are the view rotation's rows.
    b.right = glm::dvec3(view[0][0], view[1][0], view[2][0]);
    b.up = glm::dvec3(view[0][1], view[1][1], view[2][1]);
    if (!validPlaneNormal(b.right) || !validPlaneNormal(b.up)) {
        b.right = glm::dvec3(1, 0, 0);
        b.up = glm::dvec3(0, 1, 0);
        return b;
    }
    b.right = glm::normalize(b.right);
    b.up = glm::normalize(b.up);
    return b;
}

double worldPerPixel(const glm::dmat4& mvp, const glm::dvec3& p, double projScaleY,
                     int viewportH) {
    if (!(projScaleY > 0.0) || viewportH <= 0) return 0.0;
    const double clipW = (mvp * glm::dvec4(p, 1.0)).w;
    if (!std::isfinite(clipW) || clipW <= 0.0) return 0.0;
    // NDC span 2 over projScaleY*H pixels; multiply by w to undo the perspective divide.
    return 2.0 * clipW / (projScaleY * static_cast<double>(viewportH));
}

bool screenRibbon(const glm::dmat4& mvp, const glm::dvec3& a, const glm::dvec3& b,
                  const ViewBasis& basis, double widthPx, double projScaleY, int viewportH,
                  glm::dvec3 out[6]) {
    if (!(widthPx > 0.0)) return false;
    const glm::dvec3 d = b - a;
    glm::dvec2 dir(glm::dot(d, basis.right), glm::dot(d, basis.up));
    const double dirLen = glm::length(dir);
    if (!(dirLen > 1e-9)) return false; // zero-length or edge-on: nothing to widen
    dir /= dirLen;
    const glm::dvec3 perp = basis.right * (-dir.y) + basis.up * dir.x;

    const double wppA = worldPerPixel(mvp, a, projScaleY, viewportH);
    const double wppB = worldPerPixel(mvp, b, projScaleY, viewportH);
    if (!(wppA > 0.0) || !(wppB > 0.0)) return false;
    const double halfA = 0.5 * widthPx * wppA;
    const double halfB = 0.5 * widthPx * wppB;

    out[0] = a + perp * halfA;
    out[1] = a - perp * halfA;
    out[2] = b + perp * halfB;
    out[3] = a - perp * halfA;
    out[4] = b + perp * halfB;
    out[5] = b - perp * halfB;
    return true;
}

} // namespace plane_manipulator
