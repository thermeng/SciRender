#pragma once
// Pure camera-pose interpolation for animated view transitions (fly-to-face).
// GLM-only: no Qt, no OpenGL — safe to compile into unit tests.
//
// Poses are interpolated as (orientation, focal point) pairs: orientation via
// quaternion slerp of look-at frames, focal linearly. Camera position is then
// reconstructed along the slerped forward axis at the blended orbit distance,
// which keeps |pos - focal| pulse-free and never lets the up vector collapse
// into the view direction mid-flight (the classic failure of lerping viewUp).

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "core/Camera.h"

struct CameraPose {
    glm::dvec3 pos;
    glm::dvec3 focal;
    glm::dvec3 up;
};

// Smoothstep-style ease with zero first derivatives at both ends (C1).
double easeInOutCubic(double t);

// Interpolate between two poses at parameter t in [0,1]. Endpoints are exact
// when both inputs carry an orthonormalized up vector perpendicular to their
// view direction (Camera maintains this invariant via orthogonalizeViewUp()).
CameraPose interpolatePose(const CameraPose& a, const CameraPose& b, double t);

struct Ray {
    glm::dvec3 origin;
    glm::dvec3 direction;
};

// World ray through a screen pixel. viewport is (x, y, w, h) in pixels with
// origin bottom-left as GLM expects; yPxTopLeft uses Qt/top-left convention.
// Direction normalized; invalid matrices/viewport return zero direction.
Ray screenRay(const glm::dmat4& view, const glm::dmat4& proj, const glm::dvec4& viewport,
              double xPx, double yPxTopLeft);

// Camera projection shared by renderer and viewport manipulator drag math.
// orthoRefDist is the reference camera distance captured when entering ortho.
glm::mat4 computeCameraProjection(const Camera& camera, const glm::dvec3& worldCenter,
                                  double worldRadius, bool orthographic, double orthoRefDist,
                                  int deviceW, int deviceH, double& nearP, double& farP);
