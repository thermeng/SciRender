#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/FaceState.h"
#include "fvm/Gradient.h"
#include "fvm/SIMPLETypes.h"
#include <Eigen/Dense>
#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace fvm {

template<std::size_t Dim>
inline void correctVelocity(
    const Mesh<Dim>& mesh,
    const VectorField<Dim>& uStar,
    const Field<Dim>& pPrime,
    const std::array<std::vector<double>, Dim>& dCoeff,
    const std::vector<std::vector<char>>& dirichletMask,
    const std::vector<std::vector<double>>& dirichletVals,
    std::array<Field<Dim>, Dim>& dpdx,
    VectorField<Dim>& velocity,
    const std::vector<FaceVelocityBC>* faceBC = nullptr,
    double maxUnlimitedSpeed = 20.0,   // growth limiting only applies above this speed
    double maxGrowthRate = 0.15,       // max per-iteration growth rate (e.g. 0.15 = 15%)
    Gradient<Dim>* reusableGradient = nullptr,  // caller-owned LS workspace
    bool skipGradientCompute = false,  // caller already filled dpdx (face-based gradient)
    bool reconstructFromFaceFlux = false  // derive u from corrected face fluxes
) {

    if (!skipGradientCompute) {
        Gradient<Dim> localGradient(mesh, GradientScheme::LeastSquares);
        Gradient<Dim>& gradient = reusableGradient ? *reusableGradient : localGradient;
        for (auto& g : dpdx)
            if (g.size() != mesh.nCells()) g = Field<Dim>(mesh, 0.0);
        gradient.compute(pPrime, dpdx);
    }

    if (reconstructFromFaceFlux) {
        #pragma omp parallel for schedule(static)
        for (std::size_t P = 0; P < mesh.nCells(); ++P) {
            bool prescribed = false;
            for (std::size_t d = 0; d < Dim; ++d)
                if (dirichletMask[d][P]) prescribed = true;
            if (prescribed) {
                for (std::size_t d = 0; d < Dim; ++d) velocity[d][P] = dirichletVals[d][P];
                continue;
            }
            std::array<double, Dim> corr{};
            const double* xP = mesh.cellCenterPtr(P);
            for (std::size_t f : mesh.cellFaces(P)) {
                const std::size_t N = mesh.neighbor(f);
                if (N == std::size_t(-1)) continue;
                const double* fn = mesh.faceNormalPtr(f);
                const double* xN = mesh.cellCenterPtr(N);
                const double* xF = mesh.faceCenterPtr(f);
                const double w = mesh.faceWeight(f);
                double dFace = 0.0, dotSfd = 0.0;
                for (std::size_t d = 0; d < Dim; ++d) {
                    dFace += ((1.0 - w) * dCoeff[d][P] + w * dCoeff[d][N]) * fn[d] * fn[d];
                    dotSfd += fn[d] * (xN[d] - xP[d]);
                }
                const double dist = mesh.faceDist(f);
                if (!(dist > 1e-30) || !(dFace * dotSfd > 0.0)) continue;
                const double c = dFace * mesh.faceArea(f) * dotSfd / (dist * dist) *
                                 (pPrime[P] - pPrime[N]);
                for (std::size_t d = 0; d < Dim; ++d) corr[d] += c * (xF[d] - xP[d]);
            }
            const double invV = 1.0 / mesh.cellVolume(P);
            for (std::size_t d = 0; d < Dim; ++d)
                velocity[d][P] = uStar[d][P] + corr[d] * invV;
        }
    } else {
    for (std::size_t d = 0; d < Dim; ++d) {
        #pragma omp parallel for schedule(static)
        for (std::size_t i = 0; i < mesh.nCells(); ++i) {
            if (dirichletMask[d][i]) velocity[d][i] = dirichletVals[d][i];
            else velocity[d][i] = uStar[d][i] - dCoeff[d][i] * dpdx[d][i];
        }
    }
    }

    if (maxGrowthRate >= 0.0) {
        #pragma omp parallel for schedule(static)
        for (std::size_t i = 0; i < mesh.nCells(); ++i) {
            bool isDirichlet = false;
            for (std::size_t d = 0; d < Dim; ++d)
                if (dirichletMask[d][i]) { isDirichlet = true; break; }
            if (isDirichlet) continue;

            double newSpeed2 = 0.0, oldSpeed2 = 0.0;
            for (std::size_t d = 0; d < Dim; ++d) {
                newSpeed2 += velocity[d][i] * velocity[d][i];
                oldSpeed2  += uStar[d][i] * uStar[d][i];
            }
            double newSpeed = std::sqrt(newSpeed2);
            double oldSpeed = std::sqrt(oldSpeed2);

            if (oldSpeed > maxUnlimitedSpeed && oldSpeed > 0.0) {
                double maxAllowedSpeed = oldSpeed * (1.0 + maxGrowthRate);
                if (newSpeed > maxAllowedSpeed) {
                    double scale = maxAllowedSpeed / newSpeed;
                    for (std::size_t d = 0; d < Dim; ++d)
                        velocity[d][i] *= scale;
                }
            }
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

