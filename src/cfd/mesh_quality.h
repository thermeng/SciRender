#pragma once

#include "mesh/Mesh.h"
#include <cstddef>
#include <string>
#include <vector>

namespace cfd {

enum class QualityLevel { Pass, Warn, Fail };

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

    // Skewness is the distance from the face centre to the owner-neighbour
    // segment, normalised by the centre distance (the standard definition).
    double maxSkewness = 0.0;
    double meanSkewness = 0.0;
    std::size_t facesOverSkew1 = 0;
    std::size_t facesOverSkew4 = 0;

    // Largest owner/neighbour volume ratio over interior faces.
    double maxVolumeRatio = 0.0;
    std::size_t facesOverVolumeRatio5 = 0;

    // Longest edge over shortest edge of the same cell.
    double maxAspectRatio = 0.0;
    std::size_t cellsOverAspect100 = 0;

    // 3D-only metrics. has3dMetrics is false in 2D and both stay at defaults.
    double maxConcavity = 0.0;
    std::size_t facesOverConcave80 = 0;
    double minDeterminant = 1.0;
    std::size_t cellsUnderDeterminant001 = 0;
    std::size_t worstDeterminantCell = 0;
    bool has3dMetrics = false;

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

// checkMesh-style acceptance limits. A mesh only fails on `Fail` rows; `Warn`
// rows are reported but never veto generation.
struct MeshQualityLimits {
    double maxNonOrtho = 65.0;
    double maxSkewness = 4.0;
    double maxConcavity = 80.0;
    double minDeterminant = 0.001;
    double minFaceWeight = 0.02;
    double maxVolumeRatio = 100.0;
    double gradingVolumeRatio = 8.0;
    double maxAspectRatio = 1000.0;
    double minVolumeRel = 1e-13;
};

struct MetricVerdict {
    const char* name; // "non-orthogonality", "skewness", ...
    double value;
    double limit;
    QualityLevel level;
};

struct MeshQualityVerdict {
    std::vector<MetricVerdict> metrics;
    QualityLevel overall = QualityLevel::Pass;
    const MetricVerdict* worst = nullptr; // first failing metric, or null
};

MeshQualityVerdict evaluateQuality(const MeshQualityReport& report,
                                   const MeshQualityLimits& limits = {});

} // namespace cfd
