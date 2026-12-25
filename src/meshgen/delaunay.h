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
    bool ok = false;
    std::string error;
};

// Tetrahedralizes `points`. Duplicate points are kept as separate indices but
// one of them is skipped. Returns ok=false only for degenerate input (fewer
// than 4 points or all coplanar).
DelaunayResult delaunay3d(const std::vector<std::array<double, 3>>& points);

} // namespace meshgen
