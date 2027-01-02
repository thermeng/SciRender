#include "cfd/mesh_quality.h"

#include <algorithm>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace cfd {

namespace {

constexpr double kPi = 3.14159265358979323846;

QualityLevel levelForMax(double value, double limit) {
    if (!std::isfinite(value)) return QualityLevel::Fail;
    if (value > limit) return QualityLevel::Fail;
    if (value > limit / 1.25) return QualityLevel::Warn;
    return QualityLevel::Pass;
}

QualityLevel levelForMin(double value, double limit) {
    if (!std::isfinite(value)) return QualityLevel::Fail;
    if (value < limit) return QualityLevel::Fail;
    if (value < limit * 1.25) return QualityLevel::Warn;
    return QualityLevel::Pass;
}

const char* levelName(QualityLevel level) {
    switch (level) {
    case QualityLevel::Fail: return "FAIL";
    case QualityLevel::Warn: return "WARN";
    case QualityLevel::Pass: break;
    }
    return "PASS";
}

std::string withThousands(std::size_t v) {
    std::string s = std::to_string(v);
    for (int i = static_cast<int>(s.size()) - 3; i > 0; i -= 3) s.insert(static_cast<std::size_t>(i), ",");
    return s;
}

std::string fixed(double v, int decimals) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(decimals) << v;
    return o.str();
}

std::string scientific(double v, int decimals) {
    std::ostringstream o;
    o << std::scientific << std::setprecision(decimals) << v;
    return o.str();
}

std::string metricLabel(const MetricVerdict& m) {
    const std::string name = m.name;
    if (name == "non-orthogonality") return "Non-orthogonality (max)";
    if (name == "skewness") return "Skewness (max)";
    if (name == "concavity") return "Concavity (max)";
    if (name == "determinant") return "Cell determinant (min)";
    if (name == "face weight") return "Face weight (min)";
    if (name == "volume ratio") return "Volume ratio (max)";
    if (name == "aspect ratio") return "Cell aspect ratio (max)";
    if (name == "min volume/mean") return "Min volume / mean";
    return name;
}

std::string metricNumber(const char* name, double v) {
    const std::string key = name;
    if (key == "non-orthogonality" || key == "concavity")
        return fixed(v, 2) + " deg";
    if (key == "determinant" || key == "min volume/mean")
        return scientific(v, 4);
    if (key == "face weight") return fixed(v, 3);
    if (key == "volume ratio") return fixed(v, 1);
    if (key == "aspect ratio") return fixed(v, 3);
    return fixed(v, 3);
}

std::string metricValue(const MetricVerdict& m) {
    return metricNumber(m.name, m.value);
}

std::string metricLimit(const MetricVerdict& m) {
    return metricNumber(m.name, m.limit);
}

const char* ansiLevel(QualityLevel level) {
    switch (level) {
    case QualityLevel::Fail: return "\x1b[31m";
    case QualityLevel::Warn: return "\x1b[33m";
    case QualityLevel::Pass: break;
    }
    return "\x1b[32m";
}

void addMetric(MeshQualityVerdict& v, const char* name, double value, double limit,
               QualityLevel level) {
    v.metrics.push_back(MetricVerdict{name, value, limit, level});
    if (level == QualityLevel::Fail && v.worst == nullptr) v.worst = &v.metrics.back();
    if (level == QualityLevel::Fail) v.overall = QualityLevel::Fail;
    else if (level == QualityLevel::Warn && v.overall == QualityLevel::Pass)
        v.overall = QualityLevel::Warn;
}

} // namespace

MeshQualityVerdict evaluateQuality(const MeshQualityReport& report,
                                   const MeshQualityLimits& limits) {
    MeshQualityVerdict v;
    addMetric(v, "non-orthogonality", report.maxNonOrthogonality, limits.maxNonOrtho,
              levelForMax(report.maxNonOrthogonality, limits.maxNonOrtho));
    addMetric(v, "skewness", report.maxSkewness, limits.maxSkewness,
              levelForMax(report.maxSkewness, limits.maxSkewness));

    // Concavity and determinant are only meaningful on 3D cells; in 2D they
    // are reported for completeness and always pass.
    const auto concavity = report.has3dMetrics
                               ? levelForMax(report.maxConcavity, limits.maxConcavity)
                               : QualityLevel::Pass;
    addMetric(v, "concavity", report.maxConcavity, limits.maxConcavity, concavity);
    const auto determinant = report.has3dMetrics
                                 ? levelForMin(report.minDeterminant, limits.minDeterminant)
                                 : QualityLevel::Pass;
    addMetric(v, "determinant", report.minDeterminant, limits.minDeterminant, determinant);

    addMetric(v, "face weight", report.minFaceWeight, limits.minFaceWeight,
              levelForMin(report.minFaceWeight, limits.minFaceWeight));

    // Octree 2:1 grading is 8: warn there, fail only above the true limit.
    QualityLevel ratio = QualityLevel::Pass;
    if (report.maxVolumeRatio > limits.maxVolumeRatio) ratio = QualityLevel::Fail;
    else if (report.maxVolumeRatio >= limits.gradingVolumeRatio) ratio = QualityLevel::Warn;
    addMetric(v, "volume ratio", report.maxVolumeRatio, limits.maxVolumeRatio, ratio);

    addMetric(v, "aspect ratio", report.maxAspectRatio, limits.maxAspectRatio,
              levelForMax(report.maxAspectRatio, limits.maxAspectRatio));

    const double volumeRel =
        report.meanVolume > 0.0 ? report.minVolume / report.meanVolume : 1.0;
    addMetric(v, "min volume/mean", volumeRel, limits.minVolumeRel,
              levelForMin(volumeRel, limits.minVolumeRel));
    return v;
}

template<std::size_t Dim>
MeshQualityReport analyzeMesh(const fvm::Mesh<Dim>& mesh) {
    MeshQualityReport r;
    r.dim = Dim;
    r.cells = mesh.nCells();
    r.faces = mesh.nFaces();
    const auto& verts = mesh.vertices();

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
    double skewSum = 0.0;
    std::size_t skewFaces = 0;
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

        // Skewness: distance from the face centre to the owner-neighbour
        // segment, normalised by that segment's length.
        if (dist2 > 0.0) {
            const auto Cf = mesh.faceCenter(f);
            double t = 0.0;
            for (std::size_t k = 0; k < Dim; ++k) t += (Cf[k] - xP[k]) * (xN[k] - xP[k]);
            t /= dist2;
            t = std::clamp(t, 0.0, 1.0);
            double off2 = 0.0;
            for (std::size_t k = 0; k < Dim; ++k) {
                const double proj = xP[k] + t * (xN[k] - xP[k]);
                off2 += (Cf[k] - proj) * (Cf[k] - proj);
            }
            const double skew = std::sqrt(off2) / std::sqrt(dist2);
            skewSum += skew;
            ++skewFaces;
            r.maxSkewness = std::max(r.maxSkewness, skew);
            if (skew > 1.0) ++r.facesOverSkew1;
            if (skew > 4.0) ++r.facesOverSkew4;
        }

        // Neighbour volume ratio.
        const double vP = mesh.cellVolume(P);
        const double vN = mesh.cellVolume(N);
        const double vMin = std::min(vP, vN);
        if (vMin > 0.0) {
            const double ratio = std::max(vP, vN) / vMin;
            r.maxVolumeRatio = std::max(r.maxVolumeRatio, ratio);
            if (ratio > 5.0) ++r.facesOverVolumeRatio5;
        }
    }
    if (interior > 0) r.meanNonOrthogonality = angleSum / static_cast<double>(interior);
    if (skewFaces > 0) r.meanSkewness = skewSum / static_cast<double>(skewFaces);

    // 3D-only metrics: face concavity and cell determinant quality.
    if constexpr (Dim == 3) {
        r.has3dMetrics = true;
        if (mesh.isUnstructured()) {
            for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
                const auto& loop = mesh.faceVertices(f);
                if (loop.size() < 3) continue;

                // Newell normal of the (possibly non-planar) face.
                double n[3] = {0.0, 0.0, 0.0};
                for (std::size_t e = 0; e < loop.size(); ++e) {
                    const auto& a = verts[loop[e]];
                    const auto& b = verts[loop[(e + 1) % loop.size()]];
                    n[0] += (a[1] - b[1]) * (a[2] + b[2]);
                    n[1] += (a[2] - b[2]) * (a[0] + b[0]);
                    n[2] += (a[0] - b[0]) * (a[1] + b[1]);
                }
                const double nLen = std::sqrt(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
                if (nLen < 1e-300) continue;

                double worst = 0.0;
                for (std::size_t e = 0; e < loop.size(); ++e) {
                    const auto& prev = verts[loop[(e + loop.size() - 1) % loop.size()]];
                    const auto& cur = verts[loop[e]];
                    const auto& next = verts[loop[(e + 1) % loop.size()]];
                    double e1[3], e2[3];
                    for (int k = 0; k < 3; ++k) {
                        e1[k] = cur[k] - prev[k];
                        e2[k] = next[k] - cur[k];
                    }
                    const double l1 = std::sqrt(e1[0] * e1[0] + e1[1] * e1[1] + e1[2] * e1[2]);
                    const double l2 = std::sqrt(e2[0] * e2[0] + e2[1] * e2[1] + e2[2] * e2[2]);
                    if (l1 < 1e-300 || l2 < 1e-300) continue;
                    const double cx = e1[1] * e2[2] - e1[2] * e2[1];
                    const double cy = e1[2] * e2[0] - e1[0] * e2[2];
                    const double cz = e1[0] * e2[1] - e1[1] * e2[0];
                    const double cLen = std::sqrt(cx * cx + cy * cy + cz * cz);
                    const double dot = e1[0] * e2[0] + e1[1] * e2[1] + e1[2] * e2[2];
                    const double turn = std::atan2(cLen, dot) * 180.0 / kPi;
                    const double sign = (cx * n[0] + cy * n[1] + cz * n[2]) >= 0.0 ? 1.0 : -1.0;
                    worst = std::max(worst, -sign * turn);
                }
                r.maxConcavity = std::max(r.maxConcavity, worst);
                if (worst > 80.0) ++r.facesOverConcave80;
            }

            // Normalised determinant of each centre-fan tetrahedron: the cell
            // value is the smallest over its face triangles. The fan apex is
            // the face centroid, not the first loop vertex: collinear vertices
            // inserted to align a neighbouring loop (octree level transitions)
            // make a corner fan degenerate and would report a perfect hex as 0.
            for (std::size_t i = 0; i < mesh.nCells(); ++i) {
                const auto xp = mesh.cellCenter(i);
                double cellMin = 1.0;
                for (const auto f : mesh.cellFaces(i)) {
                    const auto& loop = mesh.faceVertices(f);
                    if (loop.size() < 3) continue;
                    std::array<double, Dim> cf{};
                    for (const auto v : loop)
                        for (std::size_t k = 0; k < Dim; ++k) cf[k] += verts[v][k];
                    for (std::size_t k = 0; k < Dim; ++k) cf[k] /= static_cast<double>(loop.size());
                    for (std::size_t t = 0; t < loop.size(); ++t) {
                        double d[3][3];
                        for (int k = 0; k < 3; ++k) {
                            d[0][k] = cf[k] - xp[k];
                            d[1][k] = verts[loop[t]][k] - xp[k];
                            d[2][k] = verts[loop[(t + 1) % loop.size()]][k] - xp[k];
                        }
                        const double l0 = std::sqrt(d[0][0] * d[0][0] + d[0][1] * d[0][1] + d[0][2] * d[0][2]);
                        const double l1 = std::sqrt(d[1][0] * d[1][0] + d[1][1] * d[1][1] + d[1][2] * d[1][2]);
                        const double l2 = std::sqrt(d[2][0] * d[2][0] + d[2][1] * d[2][1] + d[2][2] * d[2][2]);
                        if (l0 < 1e-300 || l1 < 1e-300 || l2 < 1e-300) continue;
                        const double det =
                            d[0][0] * (d[1][1] * d[2][2] - d[1][2] * d[2][1]) -
                            d[0][1] * (d[1][0] * d[2][2] - d[1][2] * d[2][0]) +
                            d[0][2] * (d[1][0] * d[2][1] - d[1][1] * d[2][0]);
                        cellMin = std::min(cellMin, std::abs(det) / (l0 * l1 * l2));
                    }
                }
                if (cellMin < r.minDeterminant) {
                    r.minDeterminant = cellMin;
                    r.worstDeterminantCell = i;
                }
                if (cellMin < 0.001) ++r.cellsUnderDeterminant001;
            }
        }
    }

    // Aspect ratio: longest edge over shortest edge inside one cell. Only
    // explicit-topology meshes expose face loops; a structured mesh's edges
    // are exactly its per-cell spacings.
    for (std::size_t i = 0; i < mesh.nCells(); ++i) {
        double minEdge = 0.0, maxEdge = 0.0;
        if (mesh.isUnstructured()) {
            for (const auto f : mesh.cellFaces(i)) {
                const auto& loop = mesh.faceVertices(f);
                for (std::size_t e = 0; e < loop.size(); ++e) {
                    const auto a = loop[e];
                    const auto b = loop[(e + 1) % loop.size()];
                    double d2 = 0.0;
                    for (std::size_t k = 0; k < Dim; ++k) {
                        const double dk = verts[b][k] - verts[a][k];
                        d2 += dk * dk;
                    }
                    const double len = std::sqrt(d2);
                    if (len < 1e-300) continue;
                    minEdge = (minEdge == 0.0) ? len : std::min(minEdge, len);
                    maxEdge = std::max(maxEdge, len);
                }
            }
        } else {
            for (std::size_t d = 0; d < Dim; ++d) {
                const double len = mesh.dx(d, i);
                if (len < 1e-300) continue;
                minEdge = (minEdge == 0.0) ? len : std::min(minEdge, len);
                maxEdge = std::max(maxEdge, len);
            }
        }
        if (minEdge > 0.0) {
            const double aspect = maxEdge / minEdge;
            r.maxAspectRatio = std::max(r.maxAspectRatio, aspect);
            if (aspect > 100.0) ++r.cellsOverAspect100;
        }
    }
    return r;
}

template MeshQualityReport analyzeMesh<2>(const fvm::Mesh<2>&);
template MeshQualityReport analyzeMesh<3>(const fvm::Mesh<3>&);

std::string MeshQualityReport::format() const {
    const auto verdict = evaluateQuality(*this);
    std::ostringstream o;

    o << "\x1b[1mMesh quality report (" << dim << "D)\x1b[0m\n\n";

    o << "\x1b[1mSummary\x1b[0m\n"
      << "  " << std::left << std::setw(20) << "cells" << withThousands(cells) << "\n"
      << "  " << std::setw(20) << "faces" << withThousands(faces)
      << "  (interior " << withThousands(faces - boundaryFaces)
      << ", boundary " << withThousands(boundaryFaces) << ")\n"
      << "  " << std::setw(20) << "volume"
      << "min " << scientific(minVolume, 2)
      << "   mean " << fixed(meanVolume, 3)
      << "   max " << fixed(maxVolume, 3)
      << "   non-positive " << withThousands(nonPositiveVolumes) << "\n\n";

    o << "\x1b[1m" << std::left << std::setw(30) << "Quality checks"
      << std::setw(18) << "Value"
      << std::setw(16) << "Limit"
      << "Status\x1b[0m\n"
      << std::string(72, '-') << "\n";
    for (const auto& m : verdict.metrics) {
        o << std::left << std::setw(30) << metricLabel(m)
          << std::setw(18) << metricValue(m)
          << std::setw(16) << metricLimit(m)
          << ansiLevel(m.level) << levelName(m.level) << "\x1b[0m\n";
    }
    o << std::string(72, '-') << "\n";

    o << "\x1b[1mOverall verdict: " << ansiLevel(verdict.overall)
      << levelName(verdict.overall) << "\x1b[0m\n";
    std::vector<std::string> failing, warning;
    for (const auto& m : verdict.metrics) {
        if (m.level == QualityLevel::Fail) failing.push_back(metricLabel(m));
        else if (m.level == QualityLevel::Warn) warning.push_back(metricLabel(m));
    }
    if (!failing.empty()) {
        o << "  \x1b[31mFailing: ";
        for (std::size_t i = 0; i < failing.size(); ++i) o << (i ? ", " : "") << failing[i];
        o << "\x1b[0m\n";
    }
    if (!warning.empty()) {
        o << "  \x1b[33mWarning: ";
        for (std::size_t i = 0; i < warning.size(); ++i) o << (i ? ", " : "") << warning[i];
        o << "\x1b[0m\n";
    }

    o << "\n\x1b[1mDistribution details\x1b[0m\n"
      << "  Non-orthogonality (mean)       " << fixed(meanNonOrthogonality, 2) << " deg\n"
      << "  over 30 / 45 / 60 deg          " << withThousands(facesOver30) << " / "
      << withThousands(facesOver45) << " / " << withThousands(facesOver60) << "\n"
      << "  Skewness (mean)                " << fixed(meanSkewness, 3) << "\n"
      << "  over 1 / 4                     " << withThousands(facesOverSkew1) << " / "
      << withThousands(facesOverSkew4) << "\n"
      << "  Volume ratio over 5            " << withThousands(facesOverVolumeRatio5) << "\n"
      << "  Face weight range              [" << fixed(minFaceWeight, 3) << ", "
      << fixed(maxFaceWeight, 3) << "]\n"
      << "  Face normal projection         non-positive "
      << withThousands(facesWithNonPositiveProjection) << " | max factor "
      << fixed(maxFaceNormalFactor, 3) << "\n"
      << "  Worst face / cell              " << withThousands(worstFace) << " / "
      << withThousands(worstCell) << "\n";
    if (has3dMetrics) {
        o << "  Face concavity over 80 deg     " << withThousands(facesOverConcave80) << "\n"
          << "  Determinant under 0.001        " << withThousands(cellsUnderDeterminant001) << "\n"
          << "  Worst determinant cell         " << withThousands(worstDeterminantCell) << "\n";
    }
    return o.str();
}

} // namespace cfd
