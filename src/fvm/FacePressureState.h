#pragma once

#include "mesh/Mesh.h"
#include <array>
#include <cstddef>
#include <vector>

namespace fvm {

// Face-pressure operator notation:
//   aBar_P = mean over momentum components of a_P^v      (dCoeff = V/a_P^v)
//   alpha.a = A_f / (n_f . d)                            
//   dFace   = (V_P + V_N)/(aBar_P + aBar_N)              
//   Q_f     = dFace * alpha.a                            (rho and alpha are 1)
//   cross   = gradBar.a - (gradBar.d) * alpha.a          
template<std::size_t Dim>
struct FacePressureState {
    std::vector<double> aBar;      // nCells
    std::vector<double> dFace;     // nFaces, 0 for boundary/degenerate
    std::vector<double> alphaDotA; // nFaces
    std::vector<double> q;         // nFaces
};

template<std::size_t Dim>
inline FacePressureState<Dim> computeFacePressureState(
    const Mesh<Dim>& mesh,
    const std::array<std::vector<double>, Dim>& dCoeff) {
    FacePressureState<Dim> s;
    s.aBar.assign(mesh.nCells(), 0.0);
    s.dFace.assign(mesh.nFaces(), 0.0);
    s.alphaDotA.assign(mesh.nFaces(), 0.0);
    s.q.assign(mesh.nFaces(), 0.0);
    const double* vol = mesh.cellVolumePtr();

    for (std::size_t P = 0; P < mesh.nCells(); ++P) {
        double sum = 0.0;
        for (std::size_t d = 0; d < Dim; ++d) {
            const double dc = dCoeff[d][P];
            sum += (dc > 0.0) ? vol[P] / dc : 0.0;
        }
        s.aBar[P] = sum / static_cast<double>(Dim);
    }

    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        const std::size_t P = mesh.owner(f);
        const std::size_t N = mesh.neighbor(f);
        if (N == std::size_t(-1)) continue;
        const auto fn = mesh.faceNormalPtr(f);
        const auto xP = mesh.cellCenterPtr(P);
        const auto xN = mesh.cellCenterPtr(N);
        double dot = 0.0;
        for (std::size_t d = 0; d < Dim; ++d)
            dot += fn[d] * (xN[d] - xP[d]);
        if (!(dot > 1e-30)) continue;
        const double denom = s.aBar[P] + s.aBar[N];
        if (!(denom > 0.0)) continue;
        const double df = (vol[P] + vol[N]) / denom;
        const double area = mesh.faceArea(f);
        const double ada = area / dot;
        s.dFace[f] = df;
        s.alphaDotA[f] = ada;
        s.q[f] = df * ada;
    }
    return s;
}

// Cross-diffusion contribution, dotted with the face area.
template<std::size_t Dim>
inline double crossDiffusionFace(
    const Mesh<Dim>& mesh, std::size_t f,
    const FacePressureState<Dim>& s,
    const std::array<Field<Dim>, Dim>& grad) {
    const std::size_t P = mesh.owner(f);
    const std::size_t N = mesh.neighbor(f);
    const double* fn = mesh.faceNormalPtr(f);
    const auto xP = mesh.cellCenterPtr(P);
    const auto xN = mesh.cellCenterPtr(N);
    double gradA = 0.0, gradD = 0.0;
    for (std::size_t d = 0; d < Dim; ++d) {
        const double g = 0.5 * (grad[d][P] + grad[d][N]);
        gradA += g * fn[d] * mesh.faceArea(f);
        gradD += g * (xN[d] - xP[d]);
    }
    return gradA - gradD * s.alphaDotA[f];
}

} // namespace fvm
