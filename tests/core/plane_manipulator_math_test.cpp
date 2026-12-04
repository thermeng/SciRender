#include "core/plane_manipulator_math.h"
#include <doctest/doctest.h>
#include <glm/glm.hpp>
#include <glm/gtc/constants.hpp>
#include <glm/gtc/matrix_transform.hpp>
#include <cmath>

TEST_CASE("core.plane_manipulator.basis_orthonormal") {
    auto b = plane_manipulator::makeBasis({0.0, 0.0, 1.0});
    CHECK(glm::length(b.n - glm::dvec3(0,0,1)) < 1e-9);
    CHECK(std::abs(glm::dot(b.u, b.n)) < 1e-9);
    CHECK(std::abs(glm::dot(b.v, b.n)) < 1e-9);
    CHECK(std::abs(glm::dot(b.u, b.v)) < 1e-9);
    CHECK(std::abs(glm::length(b.u) - 1.0) < 1e-9);
    CHECK(std::abs(glm::length(b.v) - 1.0) < 1e-9);
}

TEST_CASE("core.plane_manipulator.slide_origin") {
    glm::dvec3 o = plane_manipulator::slideOrigin({1,2,3}, {0,1,0}, 2.5);
    CHECK(glm::length(o - glm::dvec3(1,4.5,3)) < 1e-9);
}

TEST_CASE("core.plane_manipulator.tilt_normal") {
    // Tilt +Z normal by 90deg around +X -> -Y
    glm::dvec3 n = plane_manipulator::tiltNormal({0,0,1}, {1,0,0}, glm::half_pi<double>());
    CHECK(glm::length(n - glm::dvec3(0,-1,0)) < 1e-6);
    CHECK(std::abs(glm::length(n) - 1.0) < 1e-9);
}

TEST_CASE("core.plane_manipulator.invalid_normal_guard") {
    CHECK_FALSE(plane_manipulator::validPlaneNormal({0,0,0}));
    CHECK_FALSE(plane_manipulator::validPlaneNormal({NAN,0,1}));
    CHECK(plane_manipulator::validPlaneNormal({0,0,2}));
}

TEST_CASE("core.plane_manipulator.tilt_invalid_axis_no_nan") {
    const glm::dvec3 normal{0.0, 0.0, 1.0};
    const glm::dvec3 zeroAxis{0.0, 0.0, 0.0};
    const glm::dvec3 nanAxis{NAN, 0.0, 0.0};
    const glm::dvec3 badNormal{0.0, 0.0, 0.0};

    const glm::dvec3 r1 = plane_manipulator::tiltNormal(normal, zeroAxis, 0.5);
    CHECK(std::isfinite(r1.x));
    CHECK(std::isfinite(r1.y));
    CHECK(std::isfinite(r1.z));
    CHECK(std::abs(glm::length(r1) - 1.0) < 1e-9);

    const glm::dvec3 r2 = plane_manipulator::tiltNormal(normal, nanAxis, 0.5);
    CHECK(std::isfinite(r2.x));
    CHECK(std::isfinite(r2.y));
    CHECK(std::isfinite(r2.z));
    CHECK(std::abs(glm::length(r2) - 1.0) < 1e-9);

    const glm::dvec3 r3 = plane_manipulator::tiltNormal(badNormal, {1.0, 0.0, 0.0}, 0.5);
    CHECK(std::isfinite(r3.x));
    CHECK(std::isfinite(r3.y));
    CHECK(std::isfinite(r3.z));
    CHECK(std::abs(glm::length(r3) - 1.0) < 1e-9);
}

TEST_CASE("core.plane_manipulator.basis_parallel_normal_stable") {
    const glm::dvec3 normals[] = {
        {0.0, 0.0, 1.0},
        {0.0, 0.0, -1.0},
        {0.0, 1.0, 0.0},
        {0.0, -1.0, 0.0},
        {1e-12, 1e-12, 1.0},
        {1e-12, 1.0, 1e-12},
    };
    for (const glm::dvec3& n : normals) {
        const auto b = plane_manipulator::makeBasis(n);
        CHECK(std::isfinite(b.n.x));
        CHECK(std::isfinite(b.n.y));
        CHECK(std::isfinite(b.n.z));
        CHECK(std::isfinite(b.u.x));
        CHECK(std::isfinite(b.u.y));
        CHECK(std::isfinite(b.u.z));
        CHECK(std::isfinite(b.v.x));
        CHECK(std::isfinite(b.v.y));
        CHECK(std::isfinite(b.v.z));
        CHECK(std::abs(glm::length(b.n) - 1.0) < 1e-9);
        CHECK(std::abs(glm::length(b.u) - 1.0) < 1e-9);
        CHECK(std::abs(glm::length(b.v) - 1.0) < 1e-9);
        CHECK(std::abs(glm::dot(b.u, b.n)) < 1e-9);
        CHECK(std::abs(glm::dot(b.v, b.n)) < 1e-9);
        CHECK(std::abs(glm::dot(b.u, b.v)) < 1e-9);
    }
}

TEST_CASE("core.plane_manipulator.ribbon_constant_pixel_width") {
    using namespace plane_manipulator;
    const int vh = 600;
    const glm::dvec3 a(0.0, 0.0, 0.0), b(1.0, 0.0, 0.0);
    const glm::dvec3 eyeNear(0.0, 0.0, 5.0), eyeFar(0.0, 0.0, 10.0);

    auto measuredWidth = [&](const glm::dmat4& view, const glm::dmat4& proj, int i0 = 0, int i1 = 1) {
        const glm::dmat4 mvp = proj * view;
        ViewBasis vb = makeViewBasis(view);
        glm::dvec3 q[6];
        REQUIRE(screenRibbon(mvp, a, b, vb, 6.0, proj[1][1], vh, q));
        const glm::dvec4 vp(0.0, 0.0, 800.0, static_cast<double>(vh));
        glm::dvec3 p0 = glm::project(q[i0], view, proj, vp);
        glm::dvec3 p1 = glm::project(q[i1], view, proj, vp);
        return glm::length(glm::dvec2(p1.x - p0.x, p1.y - p0.y));
    };

    const glm::dmat4 persp = glm::perspective(glm::radians(45.0), 800.0 / 600.0, 0.1, 100.0);
    const glm::dmat4 ortho = glm::ortho(-4.0, 4.0, -3.0, 3.0, 0.1, 100.0);
    CHECK(measuredWidth(glm::lookAt(eyeNear, glm::dvec3(0.0), glm::dvec3(0, 1, 0)), persp) == doctest::Approx(6.0).epsilon(0.02));
    CHECK(measuredWidth(glm::lookAt(eyeFar, glm::dvec3(0.0), glm::dvec3(0, 1, 0)), persp) == doctest::Approx(6.0).epsilon(0.02));
    CHECK(measuredWidth(glm::lookAt(eyeNear, glm::dvec3(0.0), glm::dvec3(0, 1, 0)), ortho) == doctest::Approx(6.0).epsilon(0.02));

    // Both ends of the ribbon keep the requested width under perspective.
    const glm::dmat4 viewNear = glm::lookAt(eyeNear, glm::dvec3(0.0), glm::dvec3(0, 1, 0));
    CHECK(measuredWidth(viewNear, persp, 2, 5) == doctest::Approx(6.0).epsilon(0.02));
}

TEST_CASE("core.plane_manipulator.view_basis_from_view") {
    using namespace plane_manipulator;
    // Camera on +X looking at the origin, +Y up: screen right is world -Z.
    // Rows vs columns of the view rotation differ here, so a transposed
    // implementation (the documented footgun) cannot pass.
    const glm::dmat4 view = glm::lookAt(glm::dvec3(5, 0, 0), glm::dvec3(0), glm::dvec3(0, 1, 0));
    const ViewBasis vb = makeViewBasis(view);
    CHECK(glm::length(vb.right - glm::dvec3(0, 0, -1)) < 1e-9);
    CHECK(glm::length(vb.up - glm::dvec3(0, 1, 0)) < 1e-9);

    const glm::dvec3 forward = glm::normalize(glm::dvec3(0) - glm::dvec3(5, 0, 0));
    CHECK(std::abs(glm::dot(vb.right, forward)) < 1e-9);
    CHECK(std::abs(glm::dot(vb.up, forward)) < 1e-9);
    CHECK(std::abs(glm::dot(vb.right, vb.up)) < 1e-9);
}

TEST_CASE("core.plane_manipulator.ribbon_degenerate_segment") {
    using namespace plane_manipulator;
    const glm::dmat4 view = glm::lookAt(glm::dvec3(0, 0, 5), glm::dvec3(0), glm::dvec3(0, 1, 0));
    const glm::dmat4 mvp = glm::perspective(glm::radians(45.0), 800.0 / 600.0, 0.1, 100.0) * view;
    const ViewBasis vb = makeViewBasis(view);
    glm::dvec3 q[6];

    // Zero length: no quad.
    CHECK_FALSE(screenRibbon(mvp, glm::dvec3(0.0), glm::dvec3(0.0), vb, 6.0, 1.3, 600, q));
    // Points straight at the camera (projects to zero pixels): no quad.
    CHECK_FALSE(screenRibbon(mvp, glm::dvec3(0.0), glm::dvec3(0.0, 0.0, 3.0), vb, 6.0, 1.3, 600, q));
    // Degenerate viewport / projection scale: rejected, still no NaN.
    CHECK_FALSE(screenRibbon(mvp, glm::dvec3(0.0), glm::dvec3(1.0, 0.0, 0.0), vb, 6.0, 0.0, 600, q));
    CHECK_FALSE(screenRibbon(mvp, glm::dvec3(0.0), glm::dvec3(1.0, 0.0, 0.0), vb, 6.0, 1.3, 0, q));
}
