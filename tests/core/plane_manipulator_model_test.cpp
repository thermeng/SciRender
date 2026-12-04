#include "core/plane_manipulator_model.h"

#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/matrix_transform.hpp>

#include <cmath>

namespace {
glm::dmat4 makeView() {
    return glm::lookAt(glm::dvec3(0.0, 0.0, 5.0), glm::dvec3(0.0, 0.0, 0.0),
                       glm::dvec3(0.0, 1.0, 0.0));
}

glm::dmat4 makeProj() {
    return glm::perspective(glm::radians(60.0), 800.0 / 600.0, 0.1, 100.0);
}

glm::dvec4 makeViewport() { return glm::dvec4(0.0, 0.0, 800.0, 600.0); }

glm::dvec2 projectTopLeft(const glm::dvec3& world, const glm::dmat4& view, const glm::dmat4& proj,
                          const glm::dvec4& vp) {
    const glm::dvec3 win = glm::project(world, view, proj, vp);
    return {win.x, vp[1] + vp[3] - win.y};
}
} // namespace

TEST_CASE("core.plane_manipulator.hit_slide_axis") {
    const glm::dmat4 view = makeView();
    const glm::dmat4 proj = makeProj();
    const glm::dvec4 vp = makeViewport();

    PlaneManipState s;
    s.origin = {0.0, 0.0, 0.0};
    s.normal = {0.0, 1.0, 0.0}; // slide handle goes up along +Y
    s.handleScale = 1.0;

    // Pick a point well along the slide axis, past the tilt-ring radius.
    const glm::dvec2 onAxis =
        projectTopLeft(s.origin + s.normal * (s.handleScale * 1.2), view, proj, vp);

    const PlaneManipHandle hit =
        plane_manipulator::hitTest(s, view, proj, vp, onAxis.x, onAxis.y, 12.0);
    CHECK(hit == PlaneManipHandle::Slide);
}

TEST_CASE("core.plane_manipulator.hit_miss") {
    const glm::dmat4 view = makeView();
    const glm::dmat4 proj = makeProj();
    const glm::dvec4 vp = makeViewport();

    PlaneManipState s;
    s.origin = {0.0, 0.0, 0.0};
    s.normal = {0.0, 1.0, 0.0};
    s.handleScale = 1.0;

    // Far corner, well away from all handles.
    const PlaneManipHandle hit = plane_manipulator::hitTest(s, view, proj, vp, 10.0, 10.0, 8.0);
    CHECK(hit == PlaneManipHandle::None);
}

TEST_CASE("core.plane_manipulator.apply_slide") {
    PlaneManipState s;
    s.origin = {1.0, 2.0, 3.0};
    s.normal = {0.0, 0.0, 1.0};
    s.handleScale = 1.0;

    const glm::dvec3 o = plane_manipulator::applySlide(s, 10.0, 0.5); // 5 world units
    CHECK(glm::length(o - glm::dvec3(1.0, 2.0, 8.0)) < 1e-9);
}

TEST_CASE("core.plane_manipulator.apply_tilt_keeps_unit") {
    PlaneManipState s;
    s.origin = {0.0, 0.0, 0.0};
    s.normal = {0.0, 0.0, 1.0};
    s.handleScale = 1.0;

    const glm::dvec3 n =
        plane_manipulator::applyTilt(s, PlaneManipHandle::TiltU, glm::radians(30.0));
    CHECK(std::abs(glm::length(n) - 1.0) < 1e-9);
    // TiltU rotates in n/u plane around v; normal should move away from +Z.
    CHECK(glm::dot(n, glm::dvec3(0.0, 0.0, 1.0)) < 1.0 - 1e-6);
}

TEST_CASE("core.plane_manipulator.hit_small_viewport_safe") {
    const glm::dmat4 view = makeView();
    const glm::dmat4 proj = makeProj();

    PlaneManipState s;
    s.origin = {0.0, 0.0, 0.0};
    s.normal = {0.0, 1.0, 0.0};
    s.handleScale = 1.0;

    CHECK(plane_manipulator::hitTest(s, view, proj, glm::dvec4(0, 0, 0, 0), 0.0, 0.0, 8.0) ==
          PlaneManipHandle::None);
    CHECK(plane_manipulator::hitTest(s, view, proj, glm::dvec4(0, 0, 1, 1), 0.5, 0.5, 8.0) ==
          PlaneManipHandle::None);
    CHECK(plane_manipulator::hitTest(s, view, proj, glm::dvec4(0, 0, -1, 10), 0.0, 0.0, 8.0) ==
          PlaneManipHandle::None);
}
