#include "fvm/Momentum.h"
#include "fvm/FaceState.h"
#include "fvm/Gradient.h"

#include "fvm/SSTConstants.h"
#include "fvm/Validation.h"
#include "fvm/SlopeLimiter.h"
#include "mesh/BoundaryUtils.h"
#include <algorithm>
#include <stdexcept>

namespace fvm {

template<std::size_t Dim>
Momentum<Dim>::Momentum(const Mesh<Dim>& mesh, double rho, double nu)
    : mesh_(mesh), rho_(rho), nu_(nu), limiter_(mesh) {}

template<std::size_t Dim>
void Momentum<Dim>::ensureWorkspace_(std::size_t n) const {
    if (!workspaceInitialized_ || diagSum_.size() != n) {
        diagSum_.resize(n);
        diagInc_.resize(n);
        triplets_.reserve(n * (2 * Dim + 1));
        workspaceInitialized_ = true;
    }
}

template<std::size_t Dim>
void Momentum<Dim>::buildMomentumScatterMap_(SparseMatrix& A, std::size_t d) const {
    const std::size_t nt = triplets_.size();
    auto& pos = momTripletPos_[d];
    pos.resize(nt);
    const int* outer = A.outerIndexPtr();
    const int* inner = A.innerIndexPtr();
    for (std::size_t t = 0; t < nt; ++t) {
        int col = static_cast<int>(triplets_[t].col());
        int row = static_cast<int>(triplets_[t].row());
        const int* lb = std::lower_bound(inner + outer[col], inner + outer[col + 1], row);
        int p = (lb < inner + outer[col + 1] && *lb == row) ? static_cast<int>(lb - inner) : -1;
        pos[t] = p;
    }
    const std::size_t n = mesh_.nCells();
    auto& dpos = momDiagPos_[d];
    dpos.assign(n, -1);
    for (std::size_t i = 0; i < n; ++i) {
        int col = static_cast<int>(i);
        int row = static_cast<int>(i);
        for (int k = outer[col]; k < outer[col + 1]; ++k) {
            if (inner[k] == row) { dpos[i] = k; break; }
        }
    }
}

template<std::size_t Dim>
void Momentum<Dim>::updateMomentumValues_(SparseMatrix& A, std::size_t d) const {
    auto& pos = momTripletPos_[d];
    if (pos.size() != triplets_.size()) {
        buildMomentumScatterMap_(A, d);
        return;
    }
    double* vals = A.valuePtr();
    for (std::size_t t = 0; t < triplets_.size(); ++t) {
        int p = pos[t];
        if (p >= 0) vals[p] = triplets_[t].value();
    }
}

template<std::size_t Dim>
void Momentum<Dim>::computeDCoeffAndRelax(SparseMatrix& A, Eigen::VectorXd& b,
                                          const std::vector<char>& dirichletMask,
                                          const Field<Dim>& velocityOld,
                                          double alpha,
                                          std::vector<double>& dCoeff,
                                          bool simplec) const {
    const std::size_t n = mesh_.nCells();
    dCoeff.resize(n);
    A.makeCompressed();
    double* vals = A.valuePtr();
    const int* outer = A.outerIndexPtr();
    const int* inner = A.innerIndexPtr();

    // ColMajor: scan the column's outer/inner range rather than binary-searching coeffs.
    auto getDiag = [&](std::size_t i, int& posOut) -> double {
        for (int k = outer[i]; k < outer[i + 1]; ++k) {
            if (inner[k] == static_cast<int>(i)) {
                posOut = k;
                return vals[k];
            }
        }
        posOut = -1;
        return A.coeff(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(i));
    };

    std::vector<double> rowOffSum(n, 0.0);
    {
        const double* vals = A.valuePtr();
        const int* outer = A.outerIndexPtr();
        const int* inner = A.innerIndexPtr();
        for (Eigen::Index j = 0; j < static_cast<Eigen::Index>(n); ++j) {
            for (int k = outer[j]; k < outer[j + 1]; ++k) {
                int r = inner[k];
                if (r != j) rowOffSum[static_cast<std::size_t>(r)] += std::abs(vals[k]);
            }
        }
    }
    std::vector<int> diagPos(n, -1);
    const double* volPtr = mesh_.cellVolumePtr();
    for (std::size_t i = 0; i < n; ++i) {
        int p = -1;
        double aP = getDiag(i, p);
        diagPos[i] = p;
        double vol = volPtr[i];
        if (simplec) {
            double sumOff = (i < rowOffSum.size()) ? rowOffSum[i] : 0.0;
            double denom = aP - sumOff;
            if (denom < simplexMinDenomRatio * aP) denom = simplexMinDenomRatio * aP;
            dCoeff[i] = (denom > minFaceDist) ? vol * alpha / denom : 0.0;
        } else {
            dCoeff[i] = (aP > minFaceDist) ? vol / aP : 0.0;
        }
        if (!dirichletMask.empty() && dirichletMask[i]) dCoeff[i] = 0.0;
    }

    const double relax = (1.0 - alpha) / alpha;
    const double invAlpha = 1.0 / alpha;
    if (relax <= 1e-14) return;   // alpha == 1: nothing to do
    for (std::size_t i = 0; i < n; ++i) {
        if (!dirichletMask.empty() && dirichletMask[i]) continue;
        int p = diagPos[i];
        double aP;
        if (p >= 0) aP = vals[p];
        else aP = A.coeff(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(i));
        if (aP > 1e-15) {
            b(static_cast<Eigen::Index>(i)) += relax * aP * velocityOld[i];
            if (p >= 0) vals[p] = aP / alpha;
            else A.coeffRef(static_cast<Eigen::Index>(i), static_cast<Eigen::Index>(i)) = aP / alpha;
        }
    }
}

template<std::size_t Dim>
double Momentum<Dim>::nuEff_(std::size_t P, std::size_t N,
                             const Field<Dim>* nutField) const {
    double nuEff = nu_;
    if (nutField) {
        nuEff += 0.5 * ((*nutField)[P] + (*nutField)[N]);
    }
    return nuEff;
}

template<std::size_t Dim>
void Momentum<Dim>::assembleWithConvection(
    std::size_t d,
    const VectorField<Dim>& velocity,
    const std::array<Field<Dim>, Dim>& pressureGrad,
    const Field<Dim>& source,
    const std::vector<char>& dirichletMask,
    const std::vector<double>& dirichletValues,
    SparseMatrix& A,
    Eigen::VectorXd& b,
    Field<Dim>& diag,
    ConvectionScheme scheme,
    const Field<Dim>* nutField,
    const std::array<Field<Dim>, Dim>* phiGrad,
    const std::vector<double>* faceVolFlux,
    const MomentumBCs& bcs,
    const TransientParams<Dim>& tp) {

    const std::size_t n = mesh_.nCells();
    const std::size_t nF = mesh_.nFaces();
    const bool hasMask = !dirichletMask.empty();
    const bool hasSource = source.size() > 0;
    validateDirichlet(n, dirichletMask, dirichletValues);

    const bool useSOU = (scheme == ConvectionScheme::SecondOrderUpwind);
    if (useSOU && phiGrad == nullptr)
        throw std::invalid_argument(
            "Momentum::assembleWithConvection: second order upwind needs the cell gradient");
    const std::vector<char>* maskPtr = hasMask ? &dirichletMask : nullptr;
    const std::vector<double>* valuesPtr = hasMask ? &dirichletValues : nullptr;
    if (useSOU) limiter_.prepare(velocity[d], *phiGrad, maskPtr, valuesPtr);

    ensureWorkspace_(n);

    ensureWorkspace_(n);
    diagSum_.fill(0.0);
    diagInc_.fill(0.0);
    triplets_.clear();

    A.resize(n, n);
    b.resize(n);
    b.setZero();
    if (diag.size() != n) diag = Field<Dim>(mesh_, 0.0);
    else diag.assign(0.0);

    const Field<Dim>& dpdx = pressureGrad[d];
    const double* areaPtr = mesh_.faceAreaPtr();
    const double* distPtr = mesh_.faceDistPtr();
    const double* volPtr = mesh_.cellVolumePtr();
    const std::size_t* ownerPtr = mesh_.ownerPtr();
    const std::size_t* neighborPtr = mesh_.neighborPtr();

    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = ownerPtr[f];
        const std::size_t N = neighborPtr[f];
        if (N == std::size_t(-1)) {
            const double dist = distPtr[f];
            if (dist > minFaceDist) {
                const double area = areaPtr[f];
                const double* fn = mesh_.faceNormalPtr(f);
                const double* xP = mesh_.cellCenterPtr(P);
                const double* xF = mesh_.faceCenterPtr(f);
                double dotSfd = 0.0;
                for (std::size_t dd = 0; dd < Dim; ++dd)
                    dotSfd += fn[dd] * (xF[dd] - xP[dd]);

                const bool hasFaceEntry = bcs.faceBC &&
                                          f < bcs.faceBC->size();
                const bool hasFaceBC =
                    hasFaceEntry &&
                    (*bcs.faceBC)[f].type != VelocityBCType::NoSlip;
                const BoundaryFaceState<Dim> faceState =
                    hasFaceEntry ? boundaryFaceState<Dim>(velocity, P, fn, (*bcs.faceBC)[f])
                                 : BoundaryFaceState<Dim>{};

                // Face-based slip handling (exact normal) — supersedes cell-based bcs.slipWallMask shim
                bool isSlipFace = false;
                bool isOutletFace = false;
                if (hasFaceBC) {
                    const auto t = (*bcs.faceBC)[f].type;
                    if (isSlipVelocityBC(t)) {
                        const std::size_t maxD = dominantNormalComponent<Dim>(fn);
                        isSlipFace = (d != maxD);
                    } else if (isOutflowVelocityBC(t)) {
                        isOutletFace = true;
                    }
                } else {
                    isSlipFace = (bcs.slipWallMask && !bcs.slipWallMask->empty() && (*bcs.slipWallMask)[P]);
                }
                if (!isSlipFace && !isOutletFace) {
                    const double diffCoeff = rho_ * nuEff_(P, P, nutField) * area * dotSfd / (dist * dist);
                    diagSum_[P] += diffCoeff;
                    if (hasFaceBC) {
                        const auto t = (*bcs.faceBC)[f].type;
                        if (t == VelocityBCType::NoSlip || isPrescribedVelocityBC(t)) {
                            if (!(hasMask && dirichletMask[P])) {
                                b(P) += diffCoeff * faceState.velocity[d];
                            }
                        }
                    }
                }

                if (!(hasMask && dirichletMask[P])) {
                    double un = 0.0;
                    if (hasFaceEntry) {
                        un = faceState.normalVelocity;
                    } else {
                        for (std::size_t dd = 0; dd < Dim; ++dd) {
                            double uFace = velocity[dd][P];
                            prescribedValue(bcs.dirichletMaskAll, bcs.dirichletValsAll, dd, P, uFace);
                            un += uFace * fn[dd];
                        }
                    }
                    double F = rho_ * un * area;
                    if (F >= 0.0) {
                        diagInc_[P] += F;
                        if (useSOU) {
                            const double corr =
                                limiter_.correction(P, f);
                            b(P) -= F * corr;
                        }
                    } else {
                        double phiUpwind = velocity[d][P];
                        if (hasFaceBC) {
                            phiUpwind = (faceState.kind == FaceVelocityKind::Outflow)
                                            ? faceState.inflowVelocity[d]
                                            : faceState.velocity[d];
                        } else {
                            prescribedValue(bcs.dirichletMaskAll, bcs.dirichletValsAll, d, P, phiUpwind);
                        }
                        b(P) -= F * phiUpwind;
                        if (hasFaceBC) diagInc_[P] += -F;
                    }
                }
            }
            continue;
        }

        const double dist = distPtr[f];
        const double area = areaPtr[f];
        const double* fn = mesh_.faceNormalPtr(f);
        const double* xP = mesh_.cellCenterPtr(P);
        const double* xN = mesh_.cellCenterPtr(N);

        double delta[Dim];
        for (std::size_t dd = 0; dd < Dim; ++dd)
            delta[dd] = xN[dd] - xP[dd];

        double dotSfd = 0.0;
        for (std::size_t dd = 0; dd < Dim; ++dd)
            dotSfd += fn[dd] * delta[dd];

        const double nuEffPN = nuEff_(P, N, nutField);
        bool negativeDiffusion = (dotSfd < 0.0);
        double absDotSfd = negativeDiffusion ? -dotSfd : dotSfd;
        double diffCoeff = rho_ * nuEffPN * area * absDotSfd / (dist * dist);

        // shortcut: momentum keeps the legacy cross-term sign; flipping it breaks skewed-mesh mass balance, upgrade when Rhie-Chow is revisited.
        double correction = 0.0;
        if (phiGrad != nullptr) {
            double dot_f_dhat = absDotSfd / dist;
            for (std::size_t dd = 0; dd < Dim; ++dd) {
                double Sf_nonorth_dd = area * fn[dd] - area * dot_f_dhat * delta[dd] / dist;
                correction += rho_ * nuEffPN * (*phiGrad)[dd][P] * Sf_nonorth_dd;
            }
            correction *= nonOrthCorrectionFactor;
        }

        if (negativeDiffusion) {
            diagSum_[P] += diffCoeff;
            diagSum_[N] += diffCoeff;
            if (!(hasMask && dirichletMask[P])) {
                b(P) += diffCoeff * (hasMask && dirichletMask[N] ? dirichletValues[N] : 0.0);
                if (phiGrad != nullptr) b(P) -= correction;
            }
            if (!(hasMask && dirichletMask[N])) {
                b(N) += diffCoeff * (hasMask && dirichletMask[P] ? dirichletValues[P] : 0.0);
                if (phiGrad != nullptr) b(N) += correction;
            }
        } else {
            diagSum_[P] += diffCoeff;
            diagSum_[N] += diffCoeff;

            if (!(hasMask && dirichletMask[P])) {
                if (hasMask && dirichletMask[N]) {
                    b(P) += diffCoeff * dirichletValues[N];
                } else {
                    triplets_.emplace_back(P, N, -diffCoeff);
                }
                if (phiGrad != nullptr) b(P) -= correction;
            }

            if (!(hasMask && dirichletMask[N])) {
                if (hasMask && dirichletMask[P]) {
                    b(N) += diffCoeff * dirichletValues[P];
                } else {
                    triplets_.emplace_back(N, P, -diffCoeff);
                }
                if (phiGrad != nullptr) b(N) += correction;
            }
        }

        {
            double w = mesh_.faceWeight(f);
            const auto face = interpolateFaceVelocity(
                velocity, P, N, w, bcs.dirichletMaskAll, bcs.dirichletValsAll);
            double un = dotNormal(face, fn);
            double F = (faceVolFlux != nullptr) ? rho_ * (*faceVolFlux)[f]
                                                : rho_ * un * area;
            const bool isUpwindBase = (scheme == ConvectionScheme::Upwind ||
                                       scheme == ConvectionScheme::SecondOrderUpwind);
            auto addConvFluxUnified = [&](double flux, std::size_t from, std::size_t to) {
                if (isUpwindBase) {
                    if (flux >= 0.0) {
                        diagInc_[from] += flux;
                    } else {
                        const double inflow = -flux;
                        diagInc_[from] += inflow;
                        b(from) += inflow * velocity[d][from];
                        if (hasMask && dirichletMask[to])
                            b(from) -= flux * dirichletValues[to];
                        else if (!(hasMask && dirichletMask[from]))
                            triplets_.emplace_back(from, to, flux);
                    }
                } else {
                    // Central
                    diagInc_[from] += 0.5 * flux;
                    if (hasMask && dirichletMask[to]) b(from) -= 0.5 * flux * dirichletValues[to];
                    else if (!(hasMask && dirichletMask[from])) triplets_.emplace_back(from, to, 0.5 * flux);
                }
            };
            addConvFluxUnified(F, P, N);
            addConvFluxUnified(-F, N, P);

            if (useSOU) {
                const bool upIsP = (F >= 0.0);
                const std::size_t upCell = upIsP ? P : N;
                const std::size_t downCell = upIsP ? N : P;
                const bool upPrescribed = hasMask && dirichletMask[upCell];
                const bool downPrescribed = hasMask && dirichletMask[downCell];
                const double fluxMag = std::abs(F);
                const double corr =
                    limiter_.correction(upCell, f);

                if (corr != 0.0 && fluxMag > 0.0) {
                    if (!upPrescribed) b(upCell) -= fluxMag * corr;
                    if (!downPrescribed) b(downCell) += fluxMag * corr;
                }
            }
        }
    }

    for (std::size_t P = 0; P < n; ++P) {
        diagSum_[P] += diagInc_[P];
        if (hasMask && dirichletMask[P]) {
            triplets_.emplace_back(P, P, diagSum_[P]);
            b(P) = diagSum_[P] * dirichletValues[P];
            diag[P] = diagSum_[P];
        } else {
            triplets_.emplace_back(P, P, diagSum_[P]);
            diag[P] = diagSum_[P];
            if (hasSource) {
                b(P) += source[P] * volPtr[P];
            }
            b(P) -= volPtr[P] * dpdx[P];
        }
    }

    {
        std::size_t patternHash = 0xcbf29ce484222325ULL;
        auto mix = [&patternHash](std::size_t v) {
            patternHash ^= v;
            patternHash *= 0x100000001b3ULL;
        };
        mix(n);
        mix(triplets_.size());
        mix(static_cast<std::size_t>(scheme));
        mix(phiGrad ? 1u : 0u);
        if (hasMask) {
            for (std::size_t i = 0; i < n; ++i) mix(dirichletMask[i] ? 1u : 0u);
        }

        if (d < momPatternHash_.size() && momPatternBuilt_[d] && patternHash == momPatternHash_[d]) {
            if (A.rows() == static_cast<Eigen::Index>(n) && A.cols() == static_cast<Eigen::Index>(n) &&
                A.nonZeros() == static_cast<Eigen::Index>(triplets_.size()) &&
                momTripletPos_[d].size() == triplets_.size()) {
                updateMomentumValues_(A, d);
            } else {
                A.resize(n, n);
                A.setFromTriplets(triplets_.begin(), triplets_.end());
                A.makeCompressed();
                buildMomentumScatterMap_(A, d);
            }
        } else {
            A.resize(n, n);
            A.setFromTriplets(triplets_.begin(), triplets_.end());
            A.makeCompressed();
            if (d < momPatternHash_.size()) {
                momPatternHash_[d] = patternHash;
                momPatternBuilt_[d] = true;
                buildMomentumScatterMap_(A, d);
            }
        }
    }

    if (!tp.hasTime || tp.dt <= 0.0 || tp.dt > 1e14 || !tp.oldTime) return;

    ImplicitTimeCoeffs tc;
    if (tp.timeScheme == TimeScheme::BDF2 && tp.oldTimePrev != nullptr) {
        tc = implicitTimeCoeffs(tp.dt, tp.dtPrev);
    }
    const bool useBDF2 = tc.secondOrder;
    if (!useBDF2 && tp.dt > 0.0) {
        tc.c0 = 1.0 / tp.dt;
    }

    A.makeCompressed();
    double* vals = A.valuePtr();
    const int* outer = A.outerIndexPtr();
    const int* inner = A.innerIndexPtr();
    if (d < momDiagPos_.size() && momDiagPos_[d].size() == n) {
        auto& dpos = momDiagPos_[d];
        for (std::size_t i = 0; i < n; ++i) {
            if (!dirichletMask.empty() && dirichletMask[i]) continue;
            double vol = mesh_.cellVolume(i);
            const double coeff = tc.c0 * rho_ * vol;
            const double rhs = useBDF2
                ? rho_ * vol * (tc.cOld * (*tp.oldTime)[i] + tc.cOldPrev * (*tp.oldTimePrev)[i])
                : coeff * (*tp.oldTime)[i];
            int p = dpos[i];
            if (p >= 0) vals[p] += coeff;
            b(static_cast<Eigen::Index>(i)) += rhs;
            diag[i] += coeff;
        }
    } else {
        for (std::size_t i = 0; i < n; ++i) {
            if (!dirichletMask.empty() && dirichletMask[i]) continue;
            double vol = mesh_.cellVolume(i);
            const double coeff = tc.c0 * rho_ * vol;
            const double rhs = useBDF2
                ? rho_ * vol * (tc.cOld * (*tp.oldTime)[i] + tc.cOldPrev * (*tp.oldTimePrev)[i])
                : coeff * (*tp.oldTime)[i];
            int col = static_cast<int>(i);
            for (int k = outer[col]; k < outer[col+1]; ++k) {
                if (inner[k] == col) { vals[k] += coeff; break; }
            }
            b(static_cast<Eigen::Index>(i)) += rhs;
            diag[i] += coeff;
        }
    }
}

template class Momentum<2>;
template class Momentum<3>;

} // namespace fvm
