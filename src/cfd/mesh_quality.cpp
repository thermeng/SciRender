#include "cfd/mesh_quality.h"

#include <algorithm>
#include <cmath>
#include <sstream>

namespace cfd {

namespace {

constexpr double kPi = 3.14159265358979323846;

} // namespace

template<std::size_t Dim>
MeshQualityReport analyzeMesh(const fvm::Mesh<Dim>& mesh) {
    MeshQualityReport r;
    r.dim = Dim;
    r.cells = mesh.nCells();
    r.faces = mesh.nFaces();

    double volumeSum = 0.0;
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        const double v = mesh.cellVolume(i);
        r.minVolume = std::min(r.minVolume == 0.0 ? v : r.minVolume, v);
        r.maxVolume = std::max(r.maxVolume, v);
        volumeSum += v;
        if (!(v > 0.0) || !std::isfinite(v)) ++r.nonPositiveVolumes;
    }
    if (r.cells > 0) r.meanVolume = volumeSum / static_cast<double>(r.cells);

    double angleSum = 0.0;
    std::size_t interior = 0;
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        if (mesh.neighbor(f) == std::size_t(-1)) {
            ++r.boundaryFaces;
            continue;
        }
        ++interior;
        const auto P = mesh.owner(f);
        const auto N = mesh.neighbor(f);
        const auto fn = mesh.faceNormal(f);
        const auto xP = mesh.cellCenter(P);
        const auto xN = mesh.cellCenter(N);
        double dot = 0.0, dist2 = 0.0;
        for (std::size_t k = 0; k < Dim; ++k) {
            const double dk = xN[k] - xP[k];
            dot += fn[k] * dk;
            dist2 += dk * dk;
        }
        if (dot <= 0.0) ++r.facesWithNonPositiveProjection;
        if (dist2 > 0.0) {
            const double angle = std::acos(std::min(1.0, std::abs(dot) / std::sqrt(dist2)))
                                 * 180.0 / kPi;
            angleSum += angle;
            if (angle > r.maxNonOrthogonality) {
                r.maxNonOrthogonality = angle;
                r.worstFace = f;
                r.worstCell = P;
            }
            if (angle > 30.0) ++r.facesOver30;
            if (angle > 45.0) ++r.facesOver45;
            if (angle > 60.0) ++r.facesOver60;
        }
        const double dist = mesh.faceDist(f);
        if (dist > 1e-30)
            r.maxFaceNormalFactor = std::max(r.maxFaceNormalFactor, dot / (dist * dist));
        const double w = mesh.faceWeight(f);
        r.minFaceWeight = std::min(r.minFaceWeight, w);
        r.maxFaceWeight = std::max(r.maxFaceWeight, w);
    }
    if (interior > 0) r.meanNonOrthogonality = angleSum / static_cast<double>(interior);
    return r;
}

template MeshQualityReport analyzeMesh<2>(const fvm::Mesh<2>&);
template MeshQualityReport analyzeMesh<3>(const fvm::Mesh<3>&);

std::string MeshQualityReport::format() const {
    std::ostringstream o;
    o << "Mesh quality report (" << dim << "D)\n"
      << "  cells                  " << cells << "\n"
      << "  faces                  " << faces << "  (interior " << faces - boundaryFaces
      << ", boundary " << boundaryFaces << ")\n"
      << "  cell volume            min " << minVolume << "  mean " << meanVolume
      << "  max " << maxVolume << "  non-positive " << nonPositiveVolumes << "\n"
      << "  non-orthogonality      max " << maxNonOrthogonality << " deg  mean "
      << meanNonOrthogonality << " deg\n"
      << "    faces over 30/45/60  " << facesOver30 << " / " << facesOver45 << " / "
      << facesOver60 << "\n"
      << "    worst face/cell      " << worstFace << " / " << worstCell << "\n"
      << "  face normal projection  non-positive " << facesWithNonPositiveProjection
      << "  max factor " << maxFaceNormalFactor << "\n"
      << "  face weight            [" << minFaceWeight << ", " << maxFaceWeight << "]\n";
    return o.str();
}

} // namespace cfd
