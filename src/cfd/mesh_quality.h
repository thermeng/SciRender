#pragma once

#include "mesh/Mesh.h"
#include <cstddef>
#include <string>

namespace cfd {

// Mesh quality report shared by the UI button, the CLI and the automatic
// non-orthogonal-correction policy. All angles are in degrees.
struct MeshQualityReport {
    std::size_t dim = 0;
    std::size_t cells = 0;
    std::size_t faces = 0;
    std::size_t boundaryFaces = 0;

    double minVolume = 0.0;
    double maxVolume = 0.0;
    double meanVolume = 0.0;
    std::size_t nonPositiveVolumes = 0;

    double maxNonOrthogonality = 0.0;
    double meanNonOrthogonality = 0.0;
    std::size_t facesOver30 = 0;
    std::size_t facesOver45 = 0;
    std::size_t facesOver60 = 0;
    std::size_t facesWithNonPositiveProjection = 0;

    double minFaceWeight = 1.0;
    double maxFaceWeight = 0.0;
    double maxFaceNormalFactor = 0.0;
    std::size_t worstCell = 0;
    std::size_t worstFace = 0;

    std::string format() const;
};

template<std::size_t Dim>
MeshQualityReport analyzeMesh(const fvm::Mesh<Dim>& mesh);

extern template MeshQualityReport analyzeMesh<2>(const fvm::Mesh<2>&);
extern template MeshQualityReport analyzeMesh<3>(const fvm::Mesh<3>&);

} // namespace cfd
