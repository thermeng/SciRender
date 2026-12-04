#pragma once
#include <glm/glm.hpp>
namespace plane_manipulator {
struct Basis { glm::dvec3 n{0,0,1}; glm::dvec3 u{1,0,0}; glm::dvec3 v{0,1,0}; };

// Camera screen axes in world space, for building camera-facing ribbons.
struct ViewBasis { glm::dvec3 right{1,0,0}; glm::dvec3 up{0,1,0}; };
ViewBasis makeViewBasis(const glm::dmat4& view);

// World units per screen pixel at world point p. 0 when the inputs are unusable.
double worldPerPixel(const glm::dmat4& mvp, const glm::dvec3& p, double projScaleY,
                     int viewportH);

// 6 world-space vertices (2 triangles) for a camera-facing ribbon of widthPx
// between a and b. Returns false and writes nothing when the segment projects
// to ~0 px or the viewport/projection is degenerate.
bool screenRibbon(const glm::dmat4& mvp, const glm::dvec3& a, const glm::dvec3& b,
                  const ViewBasis& basis, double widthPx, double projScaleY, int viewportH,
                  glm::dvec3 out[6]);

bool validPlaneNormal(const glm::dvec3& n);
Basis makeBasis(const glm::dvec3& normal);
glm::dvec3 slideOrigin(const glm::dvec3& origin, const glm::dvec3& normal, double distance);
glm::dvec3 tiltNormal(const glm::dvec3& normal, const glm::dvec3& axis, double radians);
}
