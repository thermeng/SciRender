#pragma once

// Solid normalization for multi-shell watertight STL: local orientation
// repair, containment-tree classification (solid/cavity/nested solid),
// per-shell orientation so normals point into the fluid, material-volume
// consistency, and parent/sibling proximity refusal for touching/overlap.
//
// Valid input is a watertight, manifold triangle soup. Open/non-manifold
// components are reported and refuse; they are never silently reoriented.
// The implementation uses ray-parity point tests and BVH proximity queries,
// not all-pairs triangle tests.

#include "meshgen/classify3d.h"
#include "meshgen/edge_key.h"
#include "meshgen/surface.h"
#include "meshgen/surface_repair.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace meshgen {

namespace normalization_detail {

using EdgeKey = std::uint64_t;

using geom::edgeKey;

struct Comp {
    std::vector<std::uint32_t> tris;
    std::vector<std::array<double, 3>> verts; // positions, remapped per component
    std::vector<std::array<double, 3>> samples;
    double signedVolume = 0.0;
    std::array<double, 3> interiorPoint{0.0, 0.0, 0.0};
    bool open = false;
    std::size_t parent = std::numeric_limits<std::size_t>::max();
    int depth = -1;
};

using ::meshgen::triSignedVolume;

using ::meshgen::signedVolume;

void triNormalArea(const SurfaceMesh& s, std::uint32_t ti,
                         std::array<double, 3>& n, double& area);

inline std::array<double, 3> centroid(const SurfaceMesh& s, std::uint32_t ti) {
    const auto& t = s.tris[ti];
    std::array<double, 3> p{0.0, 0.0, 0.0};
    for (int k = 0; k < 3; ++k)
        for (int d = 0; d < 3; ++d) p[d] += s.verts[t[static_cast<std::size_t>(k)]][d];
    for (int d = 0; d < 3; ++d) p[d] /= 3.0;
    return p;
}

} // namespace normalization_detail

struct NormalizationReport {
    std::size_t shells = 0;
    std::size_t localFlipped = 0;
    std::size_t componentsFlipped = 0;
    std::size_t cavities = 0;
    std::size_t nestedSolids = 0;
    std::size_t openComponents = 0;
    double materialVolume = 0.0;
    double signedVolumeSum = 0.0;
    bool ok = false;
    std::string error;
};

bool normalizeShells(SurfaceMesh& s, const RepairLimits& limits,
                           NormalizationReport& report);

} // namespace meshgen
