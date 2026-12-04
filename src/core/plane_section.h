#pragma once

// Exact plane sections through unstructured 3D volume meshes.
//
// Cuts every volume cell with an infinite plane (origin + unit normal) and emits
// the exact cross-section as triangles carrying interpolated scalars/vectors.
// Replaces the voxel/ray-marched slice for meshes that volume::eligible() accepts;
// structured grids, image data and 2D meshes keep that path.
//
// Qt-free and GL-free: the renderer runs this on a worker thread.

#include "core/mesh_loader.h"
#include "core/post_fields.h"

#include <glm/glm.hpp>

#include <string>

namespace plane_section {

// volume::eligible(mesh): hydrated 3D volume cells with three positive extents.
bool canExtract(const RenderMesh& volumeMesh);

struct Result {
    RenderMesh mesh;              // triangle soup; empty when the plane misses the mesh
    float scalarMin = 0.0f;       // range of `mesh.scalars` (feeds the per-axis colourbar)
    float scalarMax = 1.0f;
};

struct Plane {
    glm::dvec3 origin{0.0, 0.0, 0.0};
    glm::dvec3 normal{1.0, 0.0, 0.0}; // unit length
};

// scalarField: "" inherits the active scalar. A field that resolves nowhere
// still emits geometry, just uncoloured.
//
// The plane is nudged slightly along its normal by 1e-6 of the mesh bounds
// diagonal to avoid exact interior-face degeneracy.
Result extract(const RenderMesh& volumeMesh, const Plane& plane,
               const std::string& scalarField,
               const postfields::ComputedSnapshot* snap);

} // namespace plane_section
