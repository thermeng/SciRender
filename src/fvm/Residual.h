#pragma once

#include "mesh/Mesh.h"
#include "mesh/BoundaryUtils.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/FaceState.h"
#include "fvm/RhieChow.h"
#include "fvm/SIMPLETypes.h"
#include <array>
#include <cstddef>
#include <vector>
#include <cmath>
#include <algorithm>
#include <utility>
#include <cstdlib>

namespace fvm {

struct ResidualResult {
    double continuity;
    double momU;
    double momV;
    double momW;
};

template<std::size_t Dim>
inline ResidualResult computeResiduals(
    const Mesh<Dim>& mesh,
    const VectorField<Dim>& velocity,
    const VectorField<Dim>& velocityOld,
    const std::array<Field<Dim>, Dim>& diag,
    Field<Dim>& divBuffer,
    const std::vector<std::vector<char>>& dirichletMask,
    const std::vector<std::vector<double>>& dirichletVals,
    const std::vector<FaceVelocityBC>* faceBC = nullptr,
    const std::array<std::vector<double>, Dim>* dCoeff = nullptr,
    const Field<Dim>* pressure = nullptr,
    const std::array<Field<Dim>, Dim>* pressureGrad = nullptr,
    const std::vector<char>* pMask = nullptr,
    const std::vector<double>* faceVolFlux = nullptr,
    const Field<Dim>* pPrime = nullptr) {

    const std::size_t nF = mesh.nFaces();
    const std::size_t n = mesh.nCells();
    const double* volPtr = mesh.cellVolumePtr();
    std::vector<char> emptyMask;
    const std::vector<char>& maskRef = pMask ? *pMask : emptyMask;
    // Mask is empty before the first solve; use uncorrected divergence then.
    const bool rhieChowActive = maskRef.size() == n;
    // Exclude only fully prescribed cells; boundary owners stay in the residual.
    std::vector<char> prescribed(n, 0);
    for (std::size_t i = 0; i < n; ++i) {
        bool all = true;
        for (std::size_t d = 0; d < Dim; ++d) {
            if (d >= dirichletMask.size()) { all = false; break; }
            const auto& m = dirichletMask[d];
            if (i >= m.size() || !m[i]) { all = false; break; }
        }
        prescribed[i] = all ? 1 : 0;
    }
    for (std::size_t i = 0; i < n; ++i) divBuffer[i] = 0.0;
    double sumFlux = 0.0;
    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = mesh.owner(f);
        const std::size_t N = mesh.neighbor(f);
        const double* fn = mesh.faceNormalPtr(f);
        double area = mesh.faceArea(f);
        const bool hasBC = faceBC && f < faceBC->size() && (*faceBC)[f].type != VelocityBCType::NoSlip;
        double flux;
        if (faceVolFlux != nullptr) {
            flux = (*faceVolFlux)[f];
            if (pPrime != nullptr && N != std::size_t(-1) && dCoeff) {
                const double* xP = mesh.cellCenterPtr(P);
                const double* xN = mesh.cellCenterPtr(N);
                double dotSfd = 0.0;
                for (std::size_t d = 0; d < Dim; ++d)
                    dotSfd += fn[d] * (xN[d] - xP[d]);
                const double w = mesh.faceWeight(f);
                double dFace = 0.0;
                for (std::size_t d = 0; d < Dim; ++d) {
                    const double dP = (*dCoeff)[d][P];
                    const double dN = (*dCoeff)[d][N];
                    dFace += ((1.0 - w) * dP + w * dN) * fn[d] * fn[d];
                }
                const double dist = mesh.faceDist(f);
                const double normalFactor = (dist > 1e-30) ? dotSfd / (dist * dist) : 0.0;
                flux -= dFace * area * normalFactor * ((*pPrime)[N] - (*pPrime)[P]);
            }
            if (N == kNoNeighbor && hasBC &&
                (*faceBC)[f].type == VelocityBCType::PressureOutlet &&
                dCoeff && pressure) {
                const double* xP = mesh.cellCenterPtr(P);
                const double* xF = mesh.faceCenterPtr(f);
                double dn = 0.0;
                for (std::size_t d = 0; d < Dim; ++d)
                    dn += fn[d] * (xF[d] - xP[d]);
                if (dn > 1e-30) {
                    double dFace = 0.0;
                    for (std::size_t d = 0; d < Dim; ++d)
                        dFace += (*dCoeff)[d][P] * fn[d] * fn[d];
                    const double dist = mesh.faceDist(f);
                    const double normalFactor = (dist > 1e-30) ? dn / (dist * dist) : 0.0;
                    flux += area * dFace * normalFactor *
                            ((*pressure)[P] - (*faceBC)[f].pressureValue);
                }
            }
        } else {
            double un;
            if (N == kNoNeighbor && hasBC) {
                un = boundaryFaceState<Dim>(velocity, P, fn, (*faceBC)[f]).normalVelocity;
                // Matches the pressure term PressureCorrection adds to its RHS.
                if (faceBC && f < faceBC->size() &&
                    (*faceBC)[f].type == VelocityBCType::PressureOutlet &&
                    dCoeff && pressure) {
                    const double* xP = mesh.cellCenterPtr(P);
                    const double* xF = mesh.faceCenterPtr(f);
                    double dn = 0.0;
                    for (std::size_t d = 0; d < Dim; ++d)
                        dn += fn[d] * (xF[d] - xP[d]);
                    if (dn > 1e-30) {
                        double dFace = 0.0;
                        for (std::size_t d = 0; d < Dim; ++d)
                            dFace += (*dCoeff)[d][P] * fn[d] * fn[d];
                        const double dist = mesh.faceDist(f);
                        const double normalFactor = (dist > 1e-30) ? dn / (dist * dist) : 0.0;
                        // Add (not subtract): higher cell pressure drives outflow.
                        un += dFace * normalFactor * ((*pressure)[P] - (*faceBC)[f].pressureValue);
                    }
                }
            } else {
                const double w = (N == kNoNeighbor) ? 0.0 : mesh.faceWeight(f);
                un = dotNormal(interpolateFaceVelocity(velocity, P, N, w,
                                                       &dirichletMask, &dirichletVals), fn);
            }
            if (rhieChowActive && N != std::size_t(-1) && dCoeff && pressure && pressureGrad) {
                un += rhieChowCorrection(mesh, f, *dCoeff, *pressure, *pressureGrad, maskRef);
            }
            flux = un * area;
        }
        sumFlux += std::abs(flux);
        divBuffer[P] += flux;
        if (N != std::size_t(-1)) {
            divBuffer[N] -= flux;
        }
    }
    for (std::size_t i = 0; i < n; ++i) divBuffer[i] /= volPtr[i];

    double maxDiv = 0.0;
    double sumAbsDivVol = 0.0;
    double totalVol = 0.0;
    #pragma omp parallel for reduction(max:maxDiv) reduction(+:sumAbsDivVol,totalVol) schedule(static)
    for (std::size_t i = 0; i < n; ++i) {
        if (prescribed[i]) continue;
        double ad = std::abs(divBuffer[i]);
        if (ad > maxDiv) maxDiv = ad;
        sumAbsDivVol += ad * volPtr[i];
        totalVol += volPtr[i];
    }
    double contResid = 0.0;
    if (sumFlux > 1e-30) {
        contResid = sumAbsDivVol / sumFlux;
    } else {
        double maxUmag = 0.0;
        for (std::size_t i = 0; i < n; ++i) if (!prescribed[i]) {
            double um2 = 0.0;
            for (std::size_t d = 0; d < Dim; ++d) um2 += velocity[d][i]*velocity[d][i];
            double um = std::sqrt(um2);
            if (um > maxUmag) maxUmag = um;
        }
        if (maxUmag < 1e-30) maxUmag = 1.0;
        double charLen = (totalVol>0)? std::pow(totalVol, 1.0/static_cast<double>(Dim)):1.0;
        contResid = maxDiv * charLen / maxUmag;
    }

    double maxUChange = 0.0, maxVChange = 0.0, maxWChange = 0.0;
    double maxU = 0.0, maxV = 0.0, maxW = 0.0;
    #pragma omp parallel for reduction(max:maxUChange,maxVChange,maxWChange,maxU,maxV,maxW) schedule(static)
    for (std::size_t i = 0; i < n; ++i) {
        if (prescribed[i]) continue;
        double du = std::abs(velocity[0][i] - velocityOld[0][i]);
        if (du > maxUChange) maxUChange = du;
        double dv = std::abs(velocity[1][i] - velocityOld[1][i]);
        if (dv > maxVChange) maxVChange = dv;
        double au = std::abs(velocity[0][i]);
        if (au > maxU) maxU = au;
        double av = std::abs(velocity[1][i]);
        if (av > maxV) maxV = av;
        if constexpr (Dim == 3) {
            double dw = std::abs(velocity[2][i] - velocityOld[2][i]);
            if (dw > maxWChange) maxWChange = dw;
            double aw = std::abs(velocity[2][i]);
            if (aw > maxW) maxW = aw;
        }
    }
    double momScale = maxU;
    if (maxV > momScale) momScale = maxV;
    if constexpr (Dim==3) if (maxW > momScale) momScale = maxW;
    if (momScale < 1e-30) momScale = 1e-30;

    ResidualResult res;
    res.continuity = contResid;
    // Iteration-progress diagnostic, not a linear residual.
    res.momU = maxUChange / momScale;
    res.momV = maxVChange / momScale;
    if constexpr (Dim == 3) res.momW = maxWChange / momScale;
    else res.momW = 0.0;
    return res;
}

} // namespace fvm
