#pragma once

// Viewport-side contract for anything the plane manipulator can edit.
// ViewportWidget depends only on this interface; each page owns its own
// draft/commit policy (staged Update for Plane Section, live settings for the
// streamline seed plane).

#include "core/plane_geometry.h"

namespace sidebar {

class PlaneManipulatorTarget {
public:
    virtual ~PlaneManipulatorTarget() = default;

    // The target is valid and visible right now.
    virtual bool canManipulate() const = 0;
    // Current plane (origin on the plane, non-zero normal).
    virtual PlaneGeometry plane() const = 0;
    // Live during a drag; must not commit expensive work.
    virtual void setDraftPlane(const PlaneGeometry& plane) = 0;
    // Drag released: apply the final plane.
    virtual void commitPlane() = 0;
};

} // namespace sidebar
