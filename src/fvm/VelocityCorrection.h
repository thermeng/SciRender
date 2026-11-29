#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/FaceState.h"
#include "fvm/SIMPLETypes.h"
#include <array>
#include <cstddef>
#include <vector>

namespace fvm {

// Velocity correction: u_P = u*_P - d_P grad(p').
template<std::size_t Dim>
inline void correctVelocity(
    const Mesh<Dim>& mesh,
    const VectorField<Dim>& uStar,
    const std::array<Field<Dim>, Dim>& pPrimeGrad,
    const std::array<std::vector<double>, Dim>& dCoeff,
    const std::vector<std::vector<char>>& dirichletMask,
    const std::vector<std::vector<double>>& dirichletVals,
    VectorField<Dim>& velocity,
    const std::vector<FaceVelocityBC>* faceBC = nullptr
) {
    for (std::size_t d = 0; d < Dim; ++d) {
        #pragma omp parallel for schedule(static)
        for (std::size_t i = 0; i < mesh.nCells(); ++i) {
            if (dirichletMask[d][i]) velocity[d][i] = dirichletVals[d][i];
            else velocity[d][i] = uStar[d][i] - dCoeff[d][i] * pPrimeGrad[d][i];
        }
    }

    if (faceBC) {
        for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
            if (mesh.neighbor(f) != std::size_t(-1)) continue;
            if (f >= faceBC->size()) continue;
            if ((*faceBC)[f].type == VelocityBCType::NoSlip) continue;
            auto t = (*faceBC)[f].type;
            if (isSlipVelocityBC(t)) {
                std::size_t P = mesh.owner(f);
                const auto& n = mesh.faceNormal(f);
                double un = 0.0;
                for (std::size_t d = 0; d < Dim; ++d) un += velocity[d][P] * n[d];
                for (std::size_t d = 0; d < Dim; ++d) velocity[d][P] -= un * n[d];
            }
        }
    }
}

} // namespace fvm
