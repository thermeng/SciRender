#include "core/camera_math.h"

#include <algorithm>
#include <cmath>

#include <glm/gtc/matrix_transform.hpp>

double easeInOutCubic(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t < 0.5 ? 4.0 * t * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0;
}

namespace {

// Rotation taking OpenGL camera space (looks down -Z, up +Y) into world space
// such that the camera's forward axis lands on `forward` with the nearest
// orientation to `upHint`. Matches the gluLookAt basis construction.
glm::dquat frameQuat(const glm::dvec3& forward, const glm::dvec3& upHint) {
    const glm::dvec3 f = glm::normalize(forward);
    glm::dvec3 s = glm::cross(f, upHint);
    double sLen = glm::length(s);
    if (sLen < 1e-9) {
        // upHint parallel to view direction: pick any fallback perpendicular.
        const glm::dvec3 alt = (std::abs(f.y) < 0.9) ? glm::dvec3(0, 1, 0) : glm::dvec3(1, 0, 0);
        s = glm::cross(f, alt);
        sLen = glm::length(s);
    }
    s /= sLen;
    const glm::dvec3 u = glm::normalize(glm::cross(s, f));
    return glm::dquat(glm::dmat3(s, u, -f));  // columns: right, up, backward
}

}  // namespace

CameraPose interpolatePose(const CameraPose& a, const CameraPose& b, double t) {
    t = std::clamp(t, 0.0, 1.0);

    const glm::dquat qa = frameQuat(a.focal - a.pos, a.up);
    const glm::dquat qb = frameQuat(b.focal - b.pos, b.up);
    const glm::dquat q = glm::slerp(qa, qb, t);  // shortest-arc

    CameraPose out;
    out.focal = glm::mix(a.focal, b.focal, t);
    // Blend orbit radii separately: identical for snap transitions (distance is
    // preserved), still sensible if a future caller animates a dolly.
    const double dist = glm::mix(glm::length(a.focal - a.pos), glm::length(b.focal - b.pos), t);
    out.pos = out.focal - (q * glm::dvec3(0, 0, -1)) * dist;
    out.up = q * glm::dvec3(0, 1, 0);
    return out;
}

namespace {

bool isFiniteMat4(const glm::dmat4& m) {
    for (int c = 0; c < 4; ++c) {
        for (int r = 0; r < 4; ++r) {
            if (!std::isfinite(m[c][r])) return false;
        }
    }
    return true;
}

}  // namespace

Ray screenRay(const glm::dmat4& view, const glm::dmat4& proj, const glm::dvec4& viewport,
              double xPx, double yPxTopLeft) {
    if (viewport[2] <= 0.0 || viewport[3] <= 0.0) return {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    if (!std::isfinite(xPx) || !std::isfinite(yPxTopLeft)) return {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    for (int i = 0; i < 4; ++i) {
        if (!std::isfinite(viewport[i])) return {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    }
    if (!isFiniteMat4(view) || !isFiniteMat4(proj)) return {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};

    const double yBottom = viewport[1] + viewport[3] - yPxTopLeft;
    const glm::dvec3 winNear(xPx, yBottom, 0.0);
    const glm::dvec3 winFar(xPx, yBottom, 1.0);

    const glm::dvec3 nearPt = glm::unProject(winNear, view, proj, viewport);
    const glm::dvec3 farPt = glm::unProject(winFar, view, proj, viewport);

    const glm::dvec3 dir = farPt - nearPt;
    const double len = glm::length(dir);
    if (!std::isfinite(len) || len <= 0.0) return {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
    return {nearPt, dir / len};
}

glm::mat4 computeCameraProjection(const Camera& camera, const glm::dvec3& worldCenter,
                                  double worldRadius, bool orthographic, double orthoRefDist,
                                  int deviceW, int deviceH, double& nearP, double& farP) {
    const double sceneR = std::max(worldRadius, 1e-4);
    const glm::dvec3 camPos(camera.position);
    const double distToCenter = glm::length(camPos - worldCenter);
    const double camDist = camera.distance;
    if (orthographic) {
        nearP = std::max(0.01, camDist * 0.001);
        farP = distToCenter + sceneR * 1.5 + 250.0;
    } else {
        nearP = std::max(0.01, camDist * 0.001);
        farP = distToCenter + sceneR + 250.0;
    }
    if (farP <= nearP + 1.0) farP = nearP + 100.0;

    const float aspect = (deviceH > 0) ? static_cast<float>(deviceW) / static_cast<float>(deviceH) : 1.0f;
    if (orthographic) {
        const double orthoRef = orthoRefDist > 0.0 ? orthoRefDist : std::max(camera.distance, 1e-6);
        const float d = static_cast<float>(camera.distance / orthoRef);
        const float effR = std::max(static_cast<float>(worldRadius), 0.01f);
        const float half = std::max(effR * d, 0.01f);
        const float n = static_cast<float>(nearP);
        const float f = static_cast<float>(farP);
        const float r = half * aspect;
        const float t = half;
        glm::mat4 p(1.0f);
        p[0][0] = 2.0f / (r + r);
        p[1][1] = 2.0f / (t + t);
        p[2][2] = -1.0f / (f - n);
        p[2][3] = -n / (f - n);
        p[3][3] = 1.0f;
        return p;
    }

    const float n = static_cast<float>(nearP);
    const float f = static_cast<float>(farP);
    const float fov = glm::radians(45.0f);
    const float tanHalf = std::tan(fov * 0.5f);
    const float r = 1.0f / (aspect * tanHalf);
    const float t = 1.0f / tanHalf;
    glm::mat4 p(1.0f);
    p[0][0] = r;
    p[1][1] = t;
    p[2][2] = f / (n - f);
    p[2][3] = -1.0f;
    p[3][2] = n * f / (n - f);
    p[3][3] = 0.0f;
    return p;
}
