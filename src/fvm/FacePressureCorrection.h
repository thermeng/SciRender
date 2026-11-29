#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "fvm/FacePressureState.h"
#include <array>
#include <cstddef>
#include <vector>

namespace fvm {

// Pressure-induced face flux: Q(p'_P-p'_N) minus the cross-diffusion term.
//   m'_f = Q_f (p'_P - p'_N) - d_f [gradBar.p' . a - (gradBar.p' . d) alpha.a]
template<std::size_t Dim>
struct FacePressureCorrection {
    std::vector<double> faceFluxDelta;
    std::vector<double> cellExplicitRhs;
};

template<std::size_t Dim>
inline FacePressureCorrection<Dim> computeFacePressureCorrection(
    const Mesh<Dim>& mesh,
    const std::array<std::vector<double>, Dim>& dCoeff,
    const Field<Dim>& pPrime,
    const std::array<Field<Dim>, Dim>& pPrimeGrad) {

    FacePressureCorrection<Dim> out;
    out.faceFluxDelta.assign(mesh.nFaces(), 0.0);
    out.cellExplicitRhs.assign(mesh.nCells(), 0.0);
    const auto state = computeFacePressureState(mesh, dCoeff);

    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        const std::size_t P = mesh.owner(f);
        const std::size_t N = mesh.neighbor(f);
        if (N == std::size_t(-1) || !(state.q[f] > 0.0)) continue;
        const double cross = crossDiffusionFace(mesh, f, state, pPrimeGrad);
        const double explicitFace = state.dFace[f] * cross;
        out.faceFluxDelta[f] = state.q[f] * (pPrime[P] - pPrime[N]) - explicitFace;
        out.cellExplicitRhs[P] += explicitFace;
        out.cellExplicitRhs[N] -= explicitFace;
    }
    return out;
}

} // namespace fvm
