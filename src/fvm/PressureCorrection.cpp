#include "fvm/PressureCorrection.h"
#include "fvm/FacePressureCorrection.h"
#include "fvm/FacePressureState.h"
#include "fvm/SolverDiagnostics.h"
#include "fvm/FaceState.h"
#include "fvm/RhieChow.h"
#include "mesh/BoundaryUtils.h"

#include <array>
#include <chrono>
#include <iostream>
#include <cmath>
#include <limits>
#include <algorithm>
#include <tuple>

namespace fvm {

template<std::size_t Dim>
typename LinearSolverDispatcher<Dim>::Config
PressureCorrection<Dim>::solverConfig_(const Config& cfg) {
    typename LinearSolverDispatcher<Dim>::Config c;
    c.amgConfig = cfg.pressureAmg;
    c.amgAsSolver = !cfg.useAMGPreconditioner ||
                    cfg.pressureAmg.acceleration ==
                    cfd::AmgSettings::Acceleration::None;
    c.amgCycles = cfg.pressureAmgPreconditionerCycles;
    c.amgMaxResidual = cfg.pressureAmg.tolerance;
    c.labels[0] = "Pressure";
    return c;
}

template<std::size_t Dim>
PressureCorrection<Dim>::PressureCorrection(const Mesh<Dim>& mesh, const Config& config)
    : mesh_(mesh), config_(config),
      linearSolver_(mesh, solverConfig_(config)), divU_(mesh, 0.0) {}

template<std::size_t Dim>
PressureCorrection<Dim>::PressureCorrection(const Mesh<Dim>& mesh)
    : mesh_(mesh), config_{},
      linearSolver_(mesh, solverConfig_(config_)), divU_(mesh, 0.0) {}

template<std::size_t Dim>
void PressureCorrection<Dim>::refreshPressureGradient(const Field<Dim>& pressure) {
    if (pressureGradient_) {
        pressureGradient_->compute(pressure, pressureGrad_);
    } else {
        if (!gradientCalc_) {
            gradientCalc_ = std::make_unique<Gradient<Dim>>(mesh_, GradientScheme::LeastSquares);
            gradientCalc_->setLimitGradients(true);
            gradientCalc_->setLimiter(fvm::SlopeLimiterConfig{
                static_cast<fvm::LimiterKind>(config_.limiterKind),
                static_cast<fvm::LimiterAggregation>(config_.limiterAggregation),
                static_cast<fvm::LimiterSpan>(config_.limiterSpan),
                config_.limiterK,
                config_.cubicTransition});
            for (auto& g : pressureGrad_) g = Field<Dim>(mesh_, 0.0);
        }
        gradientCalc_->compute(pressure, pressureGrad_);
    }
}

template<std::size_t Dim>
void PressureCorrection<Dim>::solve(
    const VectorField<Dim>& uStar,
    const std::array<std::vector<double>, Dim>& dCoeff,
    const Field<Dim>& pressure,
    Field<Dim>& pPrime,
    const BCDiscretization& bc,
    const std::vector<double>* faceVolFlux,
    const std::atomic<bool>* cancel) {

    const std::size_t n = mesh_.nCells();
    const std::size_t nF = mesh_.nFaces();
    if (n == 0) return;

    const auto tSolveStart = std::chrono::steady_clock::now();

    // pPrime is the accumulated correction for this call; the explicit
    // non-orthogonal source is rebuilt from its gradient on every sweep.
    pPrime.assign(0.0);
    for (auto& g : pPrimeGrad_) g = Field<Dim>(mesh_, 0.0);

    if (!gradientCalc_) {
        gradientCalc_ = std::make_unique<Gradient<Dim>>(mesh_, GradientScheme::LeastSquares);
        gradientCalc_->setLimitGradients(true);
        gradientCalc_->setLimiter(fvm::SlopeLimiterConfig{
            static_cast<fvm::LimiterKind>(config_.limiterKind),
            static_cast<fvm::LimiterAggregation>(config_.limiterAggregation),
            static_cast<fvm::LimiterSpan>(config_.limiterSpan),
            config_.limiterK,
            config_.cubicTransition});
        for (auto& g : pressureGrad_) g = Field<Dim>(mesh_, 0.0);
    }

    const auto tGrad0 = std::chrono::steady_clock::now();
    refreshPressureGradient(pressure);

    const double gradSec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - tGrad0).count();
    const std::size_t* ownerPtr = mesh_.ownerPtr();
    const std::size_t* neighborPtr = mesh_.neighborPtr();
    const double* areaPtr = mesh_.faceAreaPtr();

    triplets_.clear();
    triplets_.reserve(n * (2 * Dim + 4));
    bVec_.resize(n);
    bVec_.setZero();

    if (pMask_.size() != n) pMask_.resize(n);
    if (pVals_.size() != n) pVals_.resize(n);
    if (isPressureOutlet_.size() != n) isPressureOutlet_.resize(n);
    for (std::size_t i = 0; i < n; ++i) {
        pMask_[i] = false;
        pVals_[i] = 0.0;
        isPressureOutlet_[i] = false;
    }
    for (std::size_t f = 0; f < mesh_.nFaces(); ++f) {
        if (mesh_.neighbor(f) != std::size_t(-1)) continue;
        if (f < bc.faceBCs().size() && bc.faceBCs()[f].type == VelocityBCType::PressureOutlet) {
            const std::size_t cell = mesh_.owner(f);
            if (cell < n) isPressureOutlet_[cell] = true;
        }
    }

    bool hasPressureOutlet = false;
    for (std::size_t i = 0; i < n; ++i) {
        if (isPressureOutlet_[i]) { hasPressureOutlet = true; break; }
    }
    const bool hasPressureDatum = (config_.pressureRefCell < n) || hasPressureOutlet;
    if (!hasPressureDatum) {
        std::size_t refCell = config_.pressureRefCell;
        if (refCell >= n) {
            double cx = 0.0, cy = 0.0, cz = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                const auto& c = mesh_.cellCenter(i);
                cx += c[0];
                cy += c[1];
                cz += c[2];
            }
            const double invN = 1.0 / static_cast<double>(n);
            cx *= invN;
            cy *= invN;
            cz *= invN;

            std::size_t bestCell = n;
            double bestDist2 = std::numeric_limits<double>::max();
            for (std::size_t i = 0; i < n; ++i) {
                const auto& c = mesh_.cellCenter(i);
                const double dx = c[0] - cx;
                const double dy = c[1] - cy;
                const double dz = c[2] - cz;
                const double dist2 = dx * dx + dy * dy + dz * dz;
                if (dist2 < bestDist2) {
                    bestDist2 = dist2;
                    bestCell = i;
                }
            }

            refCell = bestCell;
        }
        if (refCell < n && !pMask_[refCell]) { pMask_[refCell] = true; pVals_[refCell] = 0.0; }
    } else if (config_.pressureRefCell < n) {
        if (!pMask_[config_.pressureRefCell]) {
            pMask_[config_.pressureRefCell] = true;
            pVals_[config_.pressureRefCell] = 0.0;
        }
    }

    isolatedCellCount_ = 0;
    #pragma omp parallel for reduction(+:isolatedCellCount_) schedule(static)
    for (std::size_t i = 0; i < n; ++i) {
        if (pMask_[i])
            continue;
        bool hasInteriorFace = false;
        for (std::size_t f : mesh_.cellFaces(i)) {
            if (mesh_.neighbor(f) != std::size_t(-1)) { hasInteriorFace = true; break; }
        }
        if (!hasInteriorFace) {
            ++isolatedCellCount_;
            pMask_[i] = true;
            pVals_[i] = 0.0;
        }
    }
    if (isolatedCellCount_ > 0 && !isolatedCellsReported_) {
        isolatedCellsReported_ = true;
        std::cerr << "  Pressure: " << isolatedCellCount_
                  << " isolated cell(s) have no pressure equation; their mass"
                     " balance cannot be corrected\n";
    }

    const auto state = computeFacePressureState(mesh_, dCoeff);

    std::vector<double> divU(n, 0.0);
    #pragma omp parallel for schedule(dynamic)
    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = ownerPtr[f];
        const std::size_t N = neighborPtr[f];
        const double* fn = mesh_.faceNormalPtr(f);
        const double area = areaPtr[f];

        double flux;
        if (faceVolFlux != nullptr) {
            flux = (*faceVolFlux)[f];
            if (N == kNoNeighbor && bc.isPressureDirichletFace(f)) {
                const double* xP = mesh_.cellCenterPtr(P);
                const double* xF = mesh_.faceCenterPtr(f);
                double dn = 0.0;
                for (std::size_t d = 0; d < Dim; ++d)
                    dn += fn[d] * (xF[d] - xP[d]);
                if (dn > 1e-30) {
                    double dFace = 0.0;
                    for (std::size_t d = 0; d < Dim; ++d)
                        dFace += dCoeff[d][P] * fn[d] * fn[d];
                    const double dist = mesh_.faceDist(f);
                    const double normalFactor = (dist > 1e-30) ? dn / (dist * dist) : 0.0;
                    flux += area * dFace * normalFactor *
                            (pressure[P] - bc.faceBCs()[f].pressureValue);
                }
            }
        } else {
            double un = 0.0;
            const bool hasBC = bc.hasFaceBC(f);
            if (N == kNoNeighbor && hasBC) {
                un = boundaryFaceState<Dim>(uStar, P, fn, bc.faceBCs()[f]).normalVelocity;
                if (bc.isPressureDirichletFace(f)) {
                    const double* xP = mesh_.cellCenterPtr(P);
                    const double* xF = mesh_.faceCenterPtr(f);
                    double dn = 0.0;
                    for (std::size_t d = 0; d < Dim; ++d)
                        dn += fn[d] * (xF[d] - xP[d]);
                    if (dn > 1e-30) {
                        double dFace = 0.0;
                        for (std::size_t d = 0; d < Dim; ++d)
                            dFace += dCoeff[d][P] * fn[d] * fn[d];
                        const double dist = mesh_.faceDist(f);
                        const double normalFactor = (dist > 1e-30) ? dn / (dist * dist) : 0.0;
                        un += dFace * normalFactor * (pressure[P] - bc.faceBCs()[f].pressureValue);
                    }
                }
            } else {
                const double w = (N == kNoNeighbor) ? 0.0 : mesh_.faceWeight(f);
                un = dotNormal(interpolateFaceVelocity(uStar, P, N, w,
                                                       &bc.dirichletMask(), &bc.dirichletVals()), fn);
            }

            flux = un * area;
            if (N != std::size_t(-1) && state.q[f] > 0.0) {
                // Rhie-Chow: m*_f = a.(v0*+v1*)/2 - Q_f(p_N-p_P - gradBar.d)
                const double* vol = mesh_.cellVolumePtr();
                const double denom = vol[P] + vol[N];
                const auto xP = mesh_.cellCenterPtr(P);
                const auto xN = mesh_.cellCenterPtr(N);
                double gd = 0.0;
                for (std::size_t k = 0; k < Dim; ++k) {
                    const double g = (denom > 0.0)
                        ? (vol[P] * pressureGrad_[k][P] + vol[N] * pressureGrad_[k][N]) / denom
                        : 0.5 * (pressureGrad_[k][P] + pressureGrad_[k][N]);
                    gd += g * (xN[k] - xP[k]);
                }
                flux -= state.q[f] * ((pressure[N] - pressure[P]) - gd);
            }
        }
        #pragma omp atomic update
        divU[P] += flux;
        if (N != std::size_t(-1)) {
            #pragma omp atomic update
            divU[N] -= flux;
        }
    }
    const double divSec = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - tGrad0).count() - gradSec;
    for (std::size_t i = 0; i < n; ++i) divU_[i] = divU[i];

    if (rowAcc_.size() != n) {
        rowAcc_.assign(n, {});
    } else {
        for (auto& r : rowAcc_) r.clear();
    }
    for (auto& r : rowAcc_) r.reserve(2 * Dim + 2);

    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = ownerPtr[f];
        const std::size_t N = neighborPtr[f];
        if (N == std::size_t(-1)) continue;
        const double coeff = state.q[f];
        if (!(coeff > 0.0)) continue;
        rowAcc_[P].emplace_back(P, +coeff);
        rowAcc_[P].emplace_back(N, -coeff);
        rowAcc_[N].emplace_back(N, +coeff);
        rowAcc_[N].emplace_back(P, -coeff);
    }

    for (std::size_t f = 0; f < nF; ++f) {
        if (mesh_.neighbor(f) != std::size_t(-1)) continue;
        if (!bc.isPressureDirichletFace(f)) continue;
        const std::size_t P = ownerPtr[f];
        const double* fn = mesh_.faceNormalPtr(f);
        const double area = areaPtr[f];
        double dFace = 0.0;
        for (std::size_t d = 0; d < Dim; ++d)
            dFace += dCoeff[d][P] * fn[d] * fn[d];
        if (dFace == 0.0) continue;
        const auto& xP = mesh_.cellCenter(P);
        const auto& xF = mesh_.faceCenterPtr(f);
        double dn = 0.0;
        for (std::size_t d = 0; d < Dim; ++d)
            dn += fn[d] * (xF[d] - xP[d]);
        const double dist = mesh_.faceDist(f);
        if (dist <= 1e-30) continue;
        const double normalFactor = dn / (dist * dist);
        rowAcc_[P].emplace_back(P, dFace * area * normalFactor);
    }

    // divU_ stays in face-flux units: the pressure matrix coefficients are
    // d_f A_f n_f.d / |d|^2, so the RHS must not be divided by cell volume.
    // The pressure equation is built and tested for convergence instead
    // of asking for a non-orthogonal sweep count. Hard cap for safety.
    constexpr int kMaxSweeps = 10;
    Field<Dim> previousPrime(mesh_, 0.0);
    std::vector<double> solveHistory;
    double reportTolerance = config_.pressureAmg.tolerance * std::max(bVec_.norm(), 1.0);
    for (int sweep = 0; sweep <= kMaxSweeps; ++sweep) {
        if (pressureGradient_) pressureGradient_->compute(pPrime, pPrimeGrad_);
        else gradientCalc_->compute(pPrime, pPrimeGrad_);
        const auto faceCorr = computeFacePressureCorrection(
            mesh_, dCoeff, pPrime, pPrimeGrad_);

        triplets_.clear();
        pressureStats_.solves++;

        for (std::size_t r = 0; r < n; ++r) {
        if (pMask_[r]) {
            triplets_.emplace_back(r, r, 1.0);
            bVec_(r) = pVals_[r];
            rowAcc_[r].clear();
            continue;
        }
        auto& entries = rowAcc_[r];
        std::sort(entries.begin(), entries.end(),
                  [](const std::pair<std::size_t, double>& lhs, const std::pair<std::size_t, double>& rhs) {
                        return lhs.first < rhs.first;
                    });
        double rowB = -divU_[r] + faceCorr.cellExplicitRhs[r];
        std::size_t emitted = 0;
        std::size_t last = 0;
        for (std::size_t idx = 1; idx <= entries.size(); ++idx) {
            if (idx == entries.size() || entries[idx].first != entries[last].first) {
                double val = 0.0;
                for (std::size_t k = last; k < idx; ++k) val += entries[k].second;

                const std::size_t col = entries[last].first;
                if (col < pMask_.size() && pMask_[col]) {
                    rowB += val * pVals_[col];
                } else {
                    triplets_.emplace_back(r, col, val);
                    ++emitted;
                }
                last = idx;
            }
        }
        bVec_(r) = rowB;
        if (emitted == 0) {
            pMask_[r] = true;
            pVals_[r] = 0.0;
            triplets_.emplace_back(r, r, 1.0);
            bVec_(r) = 0.0;
        }
    }

    std::size_t nReverseFlow = 0;
    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = mesh_.owner(f);
        const std::size_t N = mesh_.neighbor(f);
        if (N != std::size_t(-1)) continue;
        if (!isPressureOutlet_[P]) continue;
        double un = 0.0;
        for (std::size_t d = 0; d < Dim; ++d) un += uStar[d][P] * mesh_.faceNormal(f)[d];
        if (un < 0.0) ++nReverseFlow;
    }
    lastReverseFlowFaces_ = nReverseFlow;

    Eigen::VectorXd x(n);
    for (std::size_t i = 0; i < n; ++i)
        x(static_cast<Eigen::Index>(i)) = pPrime[i];
    bool converged = false;

    std::size_t patternHash = 0;
    for (std::size_t i = 0; i < pMask_.size(); ++i) {
        if (pMask_[i]) patternHash ^= (i * 0x9e3779b97f4a7c15ULL + 1);
    }
    patternHash ^= (triplets_.size() * 0x85ebca6b);

    if (!aPatternBuilt_ || patternHash != aPatternHash_) {
        A_.resize(n, n);
        A_.setFromTriplets(triplets_.begin(), triplets_.end());
        A_.makeCompressed();
        aPatternBuilt_ = true;
        aPatternHash_ = patternHash;
        aTripletToValuePos_.resize(triplets_.size());
        const int* outer = A_.outerIndexPtr();
        const int* inner = A_.innerIndexPtr();
        for (std::size_t t = 0; t < triplets_.size(); ++t) {
            int col = static_cast<int>(triplets_[t].col());
            int row = static_cast<int>(triplets_[t].row());
            int pos = -1;
            const int* lb = std::lower_bound(inner + outer[col], inner + outer[col + 1], row);
            if (lb < inner + outer[col + 1] && *lb == row) pos = static_cast<int>(lb - inner);
            aTripletToValuePos_[t] = pos;
        }
    } else {
        if (aTripletToValuePos_.size() != triplets_.size()) {
            const int* outer = A_.outerIndexPtr();
            const int* inner = A_.innerIndexPtr();
            aTripletToValuePos_.resize(triplets_.size());
            for (std::size_t t = 0; t < triplets_.size(); ++t) {
                int col = static_cast<int>(triplets_[t].col());
                int row = static_cast<int>(triplets_[t].row());
                int pos = -1;
                const int* lb = std::lower_bound(inner + outer[col], inner + outer[col + 1], row);
                if (lb < inner + outer[col + 1] && *lb == row) pos = static_cast<int>(lb - inner);
                aTripletToValuePos_[t] = pos;
            }
        }
        double* vals = A_.valuePtr();
        const Eigen::Index nnz = A_.nonZeros();
        for (Eigen::Index k = 0; k < nnz; ++k) vals[static_cast<std::size_t>(k)] = 0.0;
        for (std::size_t t = 0; t < triplets_.size(); ++t) {
            int pos = aTripletToValuePos_[t];
            if (pos >= 0) vals[pos] += triplets_[t].value();
        }
    }


    { // SPD / M-matrix probe of the assembled pressure operator.
        static bool firstReport = true;
        if (config_.pressureSolverStats || firstReport) {
            firstReport = false;
            const Eigen::Index nn = static_cast<Eigen::Index>(n);
            const int*    outer = A_.outerIndexPtr();
            const int*    inner = A_.innerIndexPtr();
            const double* vptr  = A_.valuePtr();

            std::vector<double> rowSum(n, 0.0), rowOffSum(n, 0.0), rowDiag(n, 0.0);
            std::vector<char>   hasDiag(n, 0);
            double diagMin = std::numeric_limits<double>::max();
            double diagMax = 0.0;
            std::size_t negDiag = 0, posOffDiag = 0;
            for (Eigen::Index c = 0; c < nn; ++c) {                     // column c
                for (int k = outer[c]; k < outer[c + 1]; ++k) {
                    const std::size_t r = static_cast<std::size_t>(inner[k]); // row r
                    const double a = vptr[k];
                    rowSum[r] += a;
                    if (r == static_cast<std::size_t>(c)) {
                        rowDiag[r] = a; hasDiag[r] = 1;
                        diagMin = std::min(diagMin, a);
                        diagMax = std::max(diagMax, std::abs(a));
                        if (a < 0.0) ++negDiag;
                    } else {
                        rowOffSum[r] += std::abs(a);
                        if (a > 1e-12) ++posOffDiag;
                    }
                }
            }
            double minDominance = std::numeric_limits<double>::max();   // min_i (A_ii - sum_{j!=i}|A_ij|)
            double maxInteriorRowSum = 0.0;                             // max_i |sum_j A_ij| (Neumann rows ~ 0)
            for (std::size_t i = 0; i < n; ++i) {
                if (hasDiag[i]) minDominance = std::min(minDominance, rowDiag[i] - rowOffSum[i]);
                if (!pMask_[i]) maxInteriorRowSum = std::max(maxInteriorRowSum, std::abs(rowSum[i]));
            }
            double asymMax = 0.0;                                       // max_{i!=j} |A_ij - A_ji|
            for (Eigen::Index c = 0; c < nn; ++c) {                     // column c
                for (int k = outer[c]; k < outer[c + 1]; ++k) {
                    const Eigen::Index r = inner[k];
                    if (r == c) continue;
                    // stored entry is A(r,c); its transpose is A(c,r)
                    asymMax = std::max(asymMax, std::abs(vptr[k] - A_.coeff(c, r)));
                }
            }
            std::cerr << "  [pressure op] n=" << n << " diagMin=" << diagMin
                      << " diagMax=" << diagMax << " negDiag=" << negDiag
                      << " posOffDiag=" << posOffDiag << " minDominance=" << minDominance
                      << " maxInteriorRowSum=" << maxInteriorRowSum
                      << " asymMax=" << asymMax << "\n";
        }
    }
    Eigen::VectorXd warmStart(n);
    for (std::size_t i = 0; i < n; ++i)
        warmStart(static_cast<Eigen::Index>(i)) = pMask_[i] ? pVals_[i] : x(static_cast<Eigen::Index>(i));
    auto result = linearSolver_.solve(0, A_, bVec_, warmStart, cancel, /*quiet=*/true);
    reportTolerance = result.tolerance;
    solveHistory = std::move(result.residualHistory);
    converged = !result.failed && result.x.allFinite();
    x = std::move(result.x);
    lastSolveIterations_ = result.krylovIters;
    lastSolveResidual_ = (bVec_.norm() > 0.0) ? (bVec_ - A_ * x).norm() / bVec_.norm() : 0.0;
    if (!converged) pressureStats_.amgRejected++;
    amgBuilt_ = linearSolver_.amgBuilt(0);
    pressureStats_.amgSolves++;
    pressureStats_.amgBuilds = linearSolver_.amgBuilds();
    pressureStats_.amgKrylovIters = linearSolver_.krylovIters();
    pressureStats_.amgSeconds = linearSolver_.amgSeconds();
    pressureStats_.buildSeconds = linearSolver_.buildSeconds();

    bool nonFinite = false;
    #pragma omp parallel for schedule(static) reduction(||:nonFinite)
    for (std::size_t i = 0; i < n; ++i) {
        const double val = x(static_cast<Eigen::Index>(i));
        if (!std::isfinite(val)) {
            pPrime[i] = 0.0;
            nonFinite = true;
        } else {
            pPrime[i] = val;
        }
    }
    if (!converged && (!std::isfinite(lastSolveResidual_) || !x.allFinite()))
        nonFinite = true;
    lastSolveProducedNonFinite_ = nonFinite;

        if (sweep > 0) {
            double delta = 0.0, scale = 0.0;
            for (std::size_t i = 0; i < n; ++i) {
                delta = std::max(delta, std::abs(pPrime[i] - previousPrime[i]));
                scale = std::max(scale, std::abs(pPrime[i]));
            }
            if (delta <= 1e-8 * std::max(1.0, scale)) break;
        }
        for (std::size_t i = 0; i < n; ++i) previousPrime[i] = pPrime[i];
    } // automatic pressure-correction sweeps

    if (config_.pressureAmg.verbosity == cfd::AmgSettings::Verbosity::Diagnosis) {
        printSolveReport(std::cerr, "Pressure correction", reportTolerance,
                         solveHistory, linearSolver_.amgLevelSizes(0));
    }
}

template class PressureCorrection<2>;
template class PressureCorrection<3>;

} // namespace fvm