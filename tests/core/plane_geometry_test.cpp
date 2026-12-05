// Pure plane-geometry helpers shared by the seed-plane widget and seeding.
// No Qt, no GL: the slider mapping and the bbox support width live here once.

#include "core/plane_geometry.h"

#include <doctest/doctest.h>

#include <glm/geometric.hpp>

#include <cmath>
#include <limits>

namespace {

constexpr float kEps = 1e-5f;

bool near(float a, float b) { return std::abs(a - b) <= kEps; }

} // namespace

TEST_CASE("core.plane_geometry.offset_roundtrip") {
    const glm::vec3 bmin(-1.0f, -2.0f, -3.0f);
    const glm::vec3 bmax(3.0f, 4.0f, 5.0f);
    const glm::vec3 normal = glm::normalize(glm::vec3(1.0f, 2.0f, 2.0f));

    for (float t : {0.0f, 0.25f, 0.5f, 1.0f}) {
        const glm::vec3 origin = plane_geometry::originAtOffset(normal, bmin, bmax, t);
        const PlaneGeometry p{origin, normal};
        CHECK(near(plane_geometry::normalizedOffset(p, bmin, bmax), t));
    }
}

TEST_CASE("core.plane_geometry.extent_axis_and_tilted") {
    const glm::vec3 bmin(0.0f, 0.0f, 0.0f);
    const glm::vec3 bmax(4.0f, 6.0f, 8.0f);

    CHECK(near(plane_geometry::extentAlong({1.0f, 0.0f, 0.0f}, bmin, bmax), 4.0f));
    CHECK(near(plane_geometry::extentAlong({0.0f, 1.0f, 0.0f}, bmin, bmax), 6.0f));
    CHECK(near(plane_geometry::extentAlong({0.0f, 0.0f, 1.0f}, bmin, bmax), 8.0f));

    // 45 degrees in XY: supported width is (sx + sy) / sqrt(2).
    const glm::vec3 diag = glm::normalize(glm::vec3(1.0f, 1.0f, 0.0f));
    CHECK(near(plane_geometry::extentAlong(diag, bmin, bmax), (4.0f + 6.0f) / std::sqrt(2.0f)));
}

TEST_CASE("core.plane_geometry.reject_invalid") {
    CHECK_FALSE(plane_geometry::valid(PlaneGeometry{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}}));
    CHECK_FALSE(plane_geometry::valid(PlaneGeometry{{0.0f, 0.0f, 0.0f},
                                                   {std::numeric_limits<float>::quiet_NaN(), 0.0f, 1.0f}}));
    CHECK_FALSE(plane_geometry::valid(PlaneGeometry{{std::numeric_limits<float>::infinity(), 0.0f, 0.0f},
                                                   {0.0f, 0.0f, 1.0f}}));
    CHECK(plane_geometry::valid(PlaneGeometry{{1.0f, 2.0f, 3.0f}, {0.0f, 0.0f, 2.0f}}));

    // Invalid input never produces NaN: normalize falls back to the default
    // plane, offset math falls back to the bbox center.
    const PlaneGeometry bad = plane_geometry::normalized(PlaneGeometry{{0.0f, 0.0f, 0.0f}, {0.0f, 0.0f, 0.0f}});
    CHECK(plane_geometry::valid(bad));
    CHECK(near(glm::length(bad.normal), 1.0f));

    const glm::vec3 bmin(-1.0f), bmax(1.0f);
    const glm::vec3 center = plane_geometry::originAtOffset({0.0f, 0.0f, 0.0f}, bmin, bmax, 0.5f);
    CHECK(near(center.x, 0.0f));
    CHECK(near(center.y, 0.0f));
    CHECK(near(center.z, 0.0f));
}
