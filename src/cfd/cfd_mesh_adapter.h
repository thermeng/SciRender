#pragma once
#include <memory>
#include <string>
#include <vector>
#include "io/mesh_loader.h"

namespace fvm {
template<std::size_t Dim> class Mesh;
}

namespace cfd {

struct PatchInfo { std::string name; std::size_t faceCount = 0; };

struct MeshLoadResult {
    int dim = 2;
    std::shared_ptr<const fvm::Mesh<2>> mesh2;
    std::shared_ptr<const fvm::Mesh<3>> mesh3;
    std::vector<PatchInfo> patches;
    std::shared_ptr<const RenderMesh> renderMesh;
    std::string error;
};

MeshLoadResult loadMesh(const std::string& path);

// Wrap an in-memory volume mesh in the app's load result (patches plus the
// render mesh) so generated meshes travel the same path as loaded files.
MeshLoadResult adoptMesh(std::shared_ptr<const fvm::Mesh<3>> mesh);

// Whole-cell display geometry of a volume mesh for crinkle clipping: every
// face once, with its owner cell(s) and the cell AABBs. Null only when the
// mesh has no faces.
std::shared_ptr<RenderMesh::VolumeFaces> buildVolumeDisplayFaces(const fvm::Mesh<3>& mesh);

} // namespace cfd