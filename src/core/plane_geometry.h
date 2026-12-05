#pragma once

// Shared world-space plane value and the normalized-offset mapping used by the
// seed-plane slider. Qt-free and GL-free so the render core, the UI and the
// CPU tests can all use the same definition.

#include <glm/glm.hpp>

#include <cmath>

struct PlaneGeometry {
    glm::vec3 origin{0.0f};
    glm::vec3 normal{0.0f, 0.0f, 1.0f};
};

namespace plane_geometry {

inline bool finiteVec(const glm::vec3& v) {
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z);
}

inline bool validNormal(const glm::vec3& n) {
    return finiteVec(n) && glm::length(n) > 1e-8f;
}

inline bool valid(const PlaneGeometry& p) {
    return finiteVec(p.origin) && validNormal(p.normal);
}

// Unit-normal copy; invalid input falls back to a valid default plane so the
// value can always be passed to the manipulator and the seeder.
inline PlaneGeometry normalized(const PlaneGeometry& p) {
    PlaneGeometry out;
    out.origin = finiteVec(p.origin) ? p.origin : glm::vec3(0.0f);
    out.normal = validNormal(p.normal) ? glm::normalize(p.normal) : glm::vec3(0.0f, 0.0f, 1.0f);
    return out;
}

// Supported width of the bbox along the plane normal: |nx|*sx + |ny|*sy + |nz|*sz.
inline float extentAlong(const glm::vec3& normal, const glm::vec3& bmin, const glm::vec3& bmax) {
    if (!validNormal(normal) || !finiteVec(bmin) || !finiteVec(bmax)) return 0.0f;
    const glm::vec3 n = glm::normalize(normal);
    const glm::vec3 size = bmax - bmin;
    return std::abs(n.x) * std::abs(size.x) + std::abs(n.y) * std::abs(size.y) +
           std::abs(n.z) * std::abs(size.z);
}

// 0 at the bbox face behind the normal, 0.5 at the bbox center, 1 at the face
// ahead of it. Unclamped: the caller clamps for a 0..1 slider.
inline float normalizedOffset(const PlaneGeometry& p, const glm::vec3& bmin, const glm::vec3& bmax) {
    if (!valid(p)) return 0.5f;
    const float extent = extentAlong(p.normal, bmin, bmax);
    if (!(extent > 1e-9f)) return 0.5f;
    const glm::vec3 center = 0.5f * (bmin + bmax);
    const glm::vec3 n = glm::normalize(p.normal);
    return 0.5f + glm::dot(p.origin - center, n) / extent;
}

// Inverse of normalizedOffset along the normal line through the bbox center.
inline glm::vec3 originAtOffset(const glm::vec3& normal, const glm::vec3& bmin, const glm::vec3& bmax,
                                float t) {
    const glm::vec3 center = 0.5f * (bmin + bmax);
    if (!validNormal(normal) || !std::isfinite(t)) return center;
    const glm::vec3 n = glm::normalize(normal);
    return center + n * ((t - 0.5f) * extentAlong(n, bmin, bmax));
}

} // namespace plane_geometry
