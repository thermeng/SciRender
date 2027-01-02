#pragma once

// 3D Delaunay tetrahedralization by incremental insertion (Bowyer-Watson)
// with a super-tetrahedron and deterministic point order. Pure point set in,
// positively oriented tetrahedra out - it knows nothing about surfaces or
// solids; callers classify the result against their geometry.

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace meshgen {

struct DelaunayTet {
    std::array<std::uint32_t, 4> v{}; // positively oriented (orient3d > 0)
};

struct DelaunayResult {
    std::vector<DelaunayTet> tets;
    // Working coordinates actually tetrahedralized (same order as the input):
    // the deterministic tie-breaking perturbation is applied here, so callers
    // that build a mesh from the tets can use these positions to keep every
    // cell non-degenerate.
    std::vector<std::array<double, 3>> points;
    std::size_t skippedPoints = 0; // could not be inserted (degenerate)
    std::size_t constraintsKept = 0;  // constrained faces present in the result
    std::size_t constraintsTotal = 0; // constrained faces requested (valid ones)
    bool ok = false;
    std::string error;
};

// Tetrahedralizes `points`. Duplicate points are kept as separate indices but
// one of them is skipped. Returns ok=false only for degenerate input (fewer
// than 4 points or all coplanar).
DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points);

// Constrained variant: `constrainedFaces` (vertex
// triples referencing `points`) are enforced during insertion — conflict
// cavities never cross an active constrained face (active once all three
// vertices are inserted), so faces present after their vertices stay
// present unless a point insertion cannot be completed under the
// constraint (vertex star-shapedness fails), in which case that single
// insertion falls back to unconstrained Bowyer-Watson for that point.
// Faces that never formed during insertion are formed afterwards by
// local 2-3 / 3-2 flips over the finished tessellation (protected
// faces are never flipped away; attempted in activation order). This
// runs after the last insertion on purpose: flipping mid-insertion
// leaves the mesh locally non-Delaunay and breaks the circumsphere
// cavities of later points. Faces that no flip sequence can form (a
// piercing segment with no flippable cavity) stay absent for the
// caller's recovery to handle. `constraintsKept`/`constraintsTotal`
// report survival before any caller recovery flips.
DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points,
                          const std::vector<std::array<std::uint32_t, 3>>& constrainedFaces);

} // namespace meshgen
