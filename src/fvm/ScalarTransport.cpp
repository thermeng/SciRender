#include "fvm/ScalarTransport.h"

#include "fvm/FaceState.h"

#include <algorithm>
#include <cstdio>
#include <Eigen/IterativeLinearSolvers>

namespace fvm {

namespace {

// ColMajor: scan column i's inner indices for the diagonal (i,i); A must be compressed.
inline double* diagonalPtr(SparseMatrix& A, std::size_t i) {
    const auto outer = A.outerIndexPtr();
    const auto inner = A.innerIndexPtr();
    const auto idx = static_cast<Eigen::Index>(i);
    double* values = A.valuePtr();
    for (auto k = outer[idx]; k < outer[idx + 1]; ++k) {
        if (inner[k] == idx) return values + k;
    }
    return nullptr;
}

} // namespace

template<std::size_t Dim>
ScalarTransport<Dim>::ScalarTransport(const Mesh<Dim>& mesh, Config config)
    : mesh_(mesh),
      config_(config),
      poisson_(mesh),
      convection_(mesh),
      dispatcher_(mesh, dispatcherConfig_(config)) {
    for (auto& g : gradBuf_) g = Field<Dim>(mesh, 0.0);
    const double* volPtr = mesh_.cellVolumePtr();
    invVol_.resize(mesh_.nCells());
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        double v = volPtr[i];
        invVol_[i] = (v > 1e-30) ? 1.0 / v : 0.0;
    }
}

template<std::size_t Dim>
void ScalarTransport<Dim>::setConfig(const Config& config) {
    config_ = config;
    dispatcher_.setConfig(dispatcherConfig_(config_));
}

template<std::size_t Dim>
void ScalarTransport<Dim>::computeGradients(
    std::array<Field<Dim>, Dim>& out,
    const Field<Dim>& phi,
    const std::vector<char>& mask,
    const std::vector<double>& vals) const {
    for (auto& g : out) g.assign(0.0);

    const std::size_t nF = mesh_.nFaces();
    const std::size_t* ownerPtr = mesh_.ownerPtr();
    const std::size_t* neighborPtr = mesh_.neighborPtr();
    const double* areaPtr = mesh_.faceAreaPtr();
    const double* weightPtr = mesh_.faceWeightPtr();
    const bool hasMask = !mask.empty();

    auto cellValue = [&](std::size_t c) -> double {
        if (hasMask && c < mask.size() && mask[c] && c < vals.size())
            return vals[c];
        return phi[c];
    };

    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = ownerPtr[f];
        const std::size_t N = neighborPtr[f];
        double phiFace;
        if (N == std::size_t(-1)) {
            phiFace = cellValue(P);
        } else {
            phiFace = std::clamp(faceValueFromCentres(cellValue(P), cellValue(N), weightPtr[f]),
                                 std::min(cellValue(P), cellValue(N)),
                                 std::max(cellValue(P), cellValue(N)));
        }
        const double* fn = mesh_.faceNormalPtr(f);
        double area = areaPtr[f];
        double phiArea = phiFace * area;
        for (std::size_t d = 0; d < Dim; ++d) {
            double contrib = phiArea * fn[d];
            out[d][P] += contrib * invVol_[P];
            if (N != std::size_t(-1)) out[d][N] -= contrib * invVol_[N];
        }
    }
}

template<std::size_t Dim>
void ScalarTransport<Dim>::limitField_(Field<Dim>& phi, double lo, double hi,
                                       const std::vector<char>& mask,
                                       const std::vector<double>& vals) const {
    const std::size_t n = mesh_.nCells();
    #pragma omp parallel for schedule(static)
    for (std::size_t i = 0; i < n; ++i) {
        if (i < mask.size() && mask[i]) {
            if (i < vals.size()) phi[i] = vals[i];
        } else {
            double v = phi[i];
            if (!std::isfinite(v)) v = lo;
            phi[i] = std::clamp(v, lo, hi);
        }
    }
}

template<std::size_t Dim>
void ScalarTransport<Dim>::clamp(Field<Dim>& phi, double lo, double hi,
                                 const std::vector<char>& mask,
                                 const std::vector<double>& vals) const {
    limitField_(phi, lo, hi, mask, vals);
}

template<std::size_t Dim>
void ScalarTransport<Dim>::applyUnderRelaxation_(SparseMatrix& A, Eigen::VectorXd& b,
                                                 const Field<Dim>& phi, double alpha,
                                                 const std::vector<char>& mask) const {
    const double a = std::clamp(alpha, 1e-3, 1.0);
    const double relax = (1.0 - a) / a;
    if (relax <= 1e-14) return;

    A.makeCompressed();
    const std::size_t n = mesh_.nCells();
    for (std::size_t i = 0; i < n; ++i) {
        if (i < mask.size() && mask[i]) continue;
        double* diag = diagonalPtr(A, i);
        if (diag == nullptr) continue;
        const double aP = *diag;
        if (aP > 1e-15) {
            b(static_cast<Eigen::Index>(i)) += relax * aP * phi[i];
            *diag = aP / a;
        }
    }
}

template<std::size_t Dim>
Eigen::VectorXd ScalarTransport<Dim>::solveSystem_(const SparseMatrix& A, const Eigen::VectorXd& b,
                                                   const Field<Dim>& phi, const char* label) {
    Eigen::VectorXd warmStart(static_cast<Eigen::Index>(phi.size()));
    for (Eigen::Index i = 0; i < phi.size(); ++i)
        warmStart(i) = phi[i];

    auto result = dispatcher_.solve(0, A, b, warmStart, nullptr);
    if (result.failed) {
        std::fprintf(stderr,
            "  WARNING: %s AMG solve failed (iters=%zu)\n", label, result.krylovIters);
    }
    Eigen::VectorXd x = result.x;

    std::size_t bad = 0;
    for (Eigen::Index i = 0; i < x.size(); ++i) {
        if (!std::isfinite(x(i))) {
            x(i) = 0.0;
            ++bad;
        }
    }
    if (bad > 0) {
        std::fprintf(stderr,
            "  WARNING: %s solve produced %zu non-finite value(s); replaced with the floor\n",
            label, bad);
    }
    return x;
}

template<std::size_t Dim>
double ScalarTransport<Dim>::solve(Field<Dim>& phi, const VectorField<Dim>& velocity,
                                   const Inputs& inputs,
                                   double dt, double dtPrev, TimeScheme timeScheme,
                                   const Field<Dim>* old, const Field<Dim>* oldPrev) {
    const std::size_t n = mesh_.nCells();
    const std::vector<char>& mask = inputs.bcMask ? *inputs.bcMask : std::vector<char>{};
    const std::vector<double>& vals = inputs.bcVals ? *inputs.bcVals : std::vector<double>{};

    const std::array<Field<Dim>, Dim>* gradPtr = inputs.phiGrad;
    if (gradPtr == nullptr) {
        computeGradients(gradBuf_, phi, mask, vals);
        gradPtr = &gradBuf_;
    }

    SparseMatrix A;
    Eigen::VectorXd b;
    poisson_.discretize(A, b, *inputs.diffCoeff, *inputs.source, mask, vals, gradPtr);

    std::array<const Field<Dim>*, Dim> velPtrs{};
    for (std::size_t d = 0; d < Dim; ++d) velPtrs[d] = &velocity[d];
    convection_.setLimiter(config_.limiter);
    convection_.setScheme(inputs.scheme);
    convection_.discretize(A, b, phi, velPtrs,
                           ConvectionBCs{mask, vals, {}, {}, {}, inputs.faceBCs}, gradPtr);

    A.makeCompressed();
    if (inputs.diagCoeff != nullptr) {
        for (std::size_t i = 0; i < n; ++i) {
            if (i < mask.size() && mask[i]) continue;
            if (double* diag = diagonalPtr(A, i)) *diag += (*inputs.diagCoeff)[i] * mesh_.cellVolume(i);
        }
    }

    ImplicitTimeCoeffs tc{};
    const bool useTime = (old != nullptr && dt > 0.0 && dt < 1e14);
    if (useTime) {
        if (timeScheme == TimeScheme::BDF2 && oldPrev != nullptr) {
            tc = implicitTimeCoeffs(dt, dtPrev);
        } else {
            tc.c0 = 1.0 / dt;
            tc.cOld = 1.0 / dt;
            tc.secondOrder = false;
        }
        for (std::size_t i = 0; i < n; ++i) {
            if (i < mask.size() && mask[i]) continue;
            double vol = mesh_.cellVolume(i);
            const double coeff = tc.c0 * vol;
            const double rhs = tc.secondOrder
                ? vol * (tc.cOld * (*old)[i] + tc.cOldPrev * (*oldPrev)[i])
                : coeff * (*old)[i];
            if (double* diag = diagonalPtr(A, i)) *diag += coeff;
            b(static_cast<Eigen::Index>(i)) += rhs;
        }
    }

    applyUnderRelaxation_(A, b, phi, inputs.underRelax, mask);

    Eigen::VectorXd x = solveSystem_(A, b, phi, config_.label);

    const double bnorm = b.lpNorm<2>();
    const double residual = (bnorm > 1e-30) ? (b - A * x).lpNorm<2>() / bnorm : (b - A * x).lpNorm<2>();

    for (std::size_t i = 0; i < n; ++i) phi[i] = x(static_cast<Eigen::Index>(i));
    limitField_(phi, inputs.clampLo, inputs.clampHi, mask, vals);
    return residual;
}

template class ScalarTransport<2>;
template class ScalarTransport<3>;

} // namespace fvm
