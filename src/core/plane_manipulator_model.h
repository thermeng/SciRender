#pragma once
// Pure-glm manipulator model: handle hit-testing and slide/tilt application.
// No Qt, no OpenGL. Screen coords use top-left Y (Qt convention); viewport is
// GLM-style (x, y, w, h) with bottom-left origin, as glm::project expects.
//
// applySlide signature choice: ray-free screen-delta form
//   applySlide(state, screenDeltaAlongAxis, worldPerPixel)
// It is deterministic and unit-testable without a drag ray context. The caller
// (viewport drag state machine) computes screenDeltaAlongAxis as the signed
// pixel delta projected onto the slide axis on screen, and worldPerPixel from
// camera distance / projection scale. This keeps the model pure and avoids
// coupling to drag-start ray state.

#include "core/plane_manipulator_math.h"

#include <glm/glm.hpp>

enum class PlaneManipHandle { None, Slide, TiltU, TiltV };

struct PlaneManipState {
    glm::dvec3 origin{0.0};
    glm::dvec3 normal{0.0, 0.0, 1.0};
    double handleScale{1.0}; // world units; caller computes from bounds/camera distance
};

namespace plane_manipulator {

// Deterministic handle geometry (world-units relative to handleScale).
inline constexpr double kSlideStart = 0.72;   // offset past ring to avoid overlap
inline constexpr double kSlideLength = 1.0;   // along normal from kSlideStart
inline constexpr double kRingRadius = 0.6;    // tilt ring radius
inline constexpr int kRingSegments = 48;      // polyline samples for ring

// Visual constants shared by the overlay (draw) and the hit-test (pick), so
// thickness and grab area cannot drift apart.
inline constexpr double kPickRadiusPx = 14.0;
inline constexpr double kHandleWidthPx = 3.0;
inline constexpr double kHandleHoverWidthPx = 4.5;
inline constexpr double kHandleActiveWidthPx = 6.0;
inline constexpr double kOutlineWidthPx = 2.5;
inline constexpr double kHaloWidthPx = 4.0;
inline constexpr double kAxisGuideWidthPx = 1.5;
inline constexpr double kPivotTickPx = 7.0;

// Screen-space distance test against projected handle geometry.
// Returns closest handle within pickRadiusPx, or None. Deterministic.
PlaneManipHandle hitTest(const PlaneManipState& s, const glm::dmat4& view, const glm::dmat4& proj,
                         const glm::dvec4& viewport, double xPx, double yPxTopLeft,
                         double pickRadiusPx);

// Move origin along normal by screenDeltaAlongAxis * worldPerPixel. Deterministic.
glm::dvec3 applySlide(const PlaneManipState& s, double screenDeltaAlongAxis, double worldPerPixel);

// Tilt normal by radians around the axis implied by handle:
//   TiltU -> rotate around basis.v (moves normal in the n/u plane)
//   TiltV -> rotate around basis.u (moves normal in the n/v plane)
// Returns a unit normal; returns s.normal unchanged for None/Slide/invalid.
glm::dvec3 applyTilt(const PlaneManipState& s, PlaneManipHandle handle, double radians);

} // namespace plane_manipulator
