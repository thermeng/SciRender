// Dynamic plane-section list model: RenderRenderState::slicePlanes.
#include "render/foundation/renderer.h"

#include <doctest/doctest.h>

TEST_CASE("core.plane_section.model.defaults") {
    PlaneSection p;
    CHECK(p.enabled);
    CHECK(p.preset == 0);
    CHECK(glm::all(glm::equal(p.origin, glm::vec3(0.0f))));
    CHECK(glm::all(glm::equal(p.normal, glm::vec3(1.0f, 0.0f, 0.0f))));
    CHECK(p.field.empty());
    CHECK(p.opacity == doctest::Approx(1.0f)); // struct default (renderer.h); stale 0.35 expectation pre-dated Qt-free ungating
    CHECK_FALSE(p.showColorbar);

    RenderRenderState state;
    CHECK(state.slicePlanes.empty());
    CHECK_FALSE(state.anySlicePlaneEnabled());
}

TEST_CASE("core.plane_section.model.add_remove_count") {
    RenderRenderState state;
    CHECK(state.slicePlanes.empty());
    CHECK_FALSE(state.anySlicePlaneEnabled());

    PlaneSection enabledX;     // default: enabled, X preset
    PlaneSection disabledY;    // enabled by default, then switched off
    disabledY.enabled = false;
    disabledY.preset = 1;      // Y
    state.slicePlanes.push_back(enabledX);
    state.slicePlanes.push_back(disabledY);

    CHECK(state.slicePlanes.size() == 2);
    CHECK(state.anySlicePlaneEnabled()); // enabledX is enabled

    state.slicePlanes[0].enabled = false;
    CHECK_FALSE(state.anySlicePlaneEnabled()); // none enabled

    state.slicePlanes.clear();
    CHECK(state.slicePlanes.empty());
    CHECK_FALSE(state.anySlicePlaneEnabled());
}
