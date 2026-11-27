#include "fvm/Convection.h"
#include "fvm/Gradient.h"
#include "fvm/FaceState.h"
#include <stdexcept>

namespace fvm {

template<std::size_t Dim>
Convection<Dim>::Convection(const Mesh<Dim>& mesh)
    : mesh_(mesh), limiter_(mesh) {}

template<std::size_t Dim>
void Convection<Dim>::setScheme(ConvectionScheme scheme) {
    scheme_ = scheme;
}

template<std::size_t Dim>
void Convection<Dim>::setLimiter(const SlopeLimiterConfig& config) {
    limiter_.configure(config);
}

template<std::size_t Dim>
void Convection<Dim>::discretizeImpl(std::vector<Triplet>& triplets, Eigen::VectorXd& b,
                                     std::vector<double>& diagInc,
                                     const Field<Dim>& phi,
                                     const std::array<const Field<Dim>*, Dim>& velocities,
                                     const ConvectionBCs& bcs,
                                     const std::array<Field<Dim>, Dim>* phiGrad) {
    const std::size_t n = mesh_.nCells();
    const std::size_t nF = mesh_.nFaces();
    const bool hasMask = !bcs.scalarMask.empty();
    const bool hasMaskAll = !bcs.velocityMask.empty();
    const bool useSOU = (scheme_ == ConvectionScheme::SecondOrderUpwind);
    const bool isUpwindBase = (scheme_ == ConvectionScheme::Upwind || useSOU);

    if (useSOU && phiGrad == nullptr)
        throw std::invalid_argument(
            "Convection::discretize: second order upwind needs the cell gradient");

    const std::array<Field<Dim>, Dim>* gradPtr = phiGrad;
    diagInc.assign(n, 0.0);

    const std::vector<char>* maskPtr = hasMask ? &bcs.scalarMask : nullptr;
    const std::vector<double>* valuesPtr = hasMask ? &bcs.scalarValues : nullptr;
    if (useSOU) limiter_.prepare(phi, *gradPtr, maskPtr, valuesPtr);

    auto addConvFlux = [&](double flux, std::size_t from, std::size_t to) {
        if (isUpwindBase) {
            if (flux >= 0.0) {
                diagInc[from] += flux;
            } else {
                if (hasMask && bcs.scalarMask[to]) b(from) -= flux * bcs.scalarValues[to];
                else if (!(hasMask && bcs.scalarMask[from])) triplets.emplace_back(from, to, flux);
            }
        } else {
            // Central
            diagInc[from] += 0.5 * flux;
            if (hasMask && bcs.scalarMask[to]) b(from) -= 0.5 * flux * bcs.scalarValues[to];
            else if (!(hasMask && bcs.scalarMask[from])) triplets.emplace_back(from, to, 0.5 * flux);
        }
    };

    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = mesh_.owner(f);
        const std::size_t N = mesh_.neighbor(f);
        if (N == std::size_t(-1)) {
            double un = 0.0;
            if (bcs.faceBC && f < bcs.faceBC->size()) {
                un = boundaryFaceState<Dim>(velocities, P, mesh_.faceNormalPtr(f),
                                            (*bcs.faceBC)[f]).normalVelocity;
            } else {
                for (std::size_t dd = 0; dd < Dim; ++dd) {
                    double uFace = 0.0;
                    if (hasMaskAll && !bcs.velocityMask[dd].empty() && bcs.velocityMask[dd][P])
                        uFace = bcs.velocityValues[dd][P];
                    else
                        uFace = (*velocities[dd])[P];
                    un += uFace * mesh_.faceNormal(f)[dd];
                }
            }
            const double F = un * mesh_.faceArea(f);

            if (hasMask && bcs.scalarMask[P]) {
                continue;
            }

            if (F >= 0.0) {
                diagInc[P] += F;
                if (useSOU) {
                    const double limited = limiter_.correction(P, f);
                    b(P) -= F * limited;
                }
            } else {
                if (bcs.faceBC && f < bcs.faceBC->size()) {
                    const auto& fbc = (*bcs.faceBC)[f];
                    if ((fbc.type == VelocityBCType::Inlet ||
                         fbc.type == VelocityBCType::MovingWall) &&
                        !bcs.faceScalarInletValues.empty() &&
                        f < bcs.faceScalarInletValues.size()) {
                        diagInc[P] += F;
                        b(P) -= F * bcs.faceScalarInletValues[f];
                    }
                }
            }
            continue;
        }
        double w = mesh_.faceWeight(f);
        double un = 0.0;
        for (std::size_t dd = 0; dd < Dim; ++dd) {
            double uFace;
            if (hasMaskAll && !bcs.velocityMask[dd].empty() && bcs.velocityMask[dd][N])
                uFace = bcs.velocityValues[dd][N];
            else if (hasMaskAll && !bcs.velocityMask[dd].empty() && bcs.velocityMask[dd][P])
                uFace = bcs.velocityValues[dd][P];
            else
                uFace = (1.0 - w) * (*velocities[dd])[P] + w * (*velocities[dd])[N];
            un += uFace * mesh_.faceNormal(f)[dd];
        }
        double F = un * mesh_.faceArea(f);
        addConvFlux(F, P, N);
        addConvFlux(-F, N, P);
        if (useSOU) {
            const bool upIsP = (F >= 0.0);
            const std::size_t upCell = upIsP ? P : N;
            const std::size_t downCell = upIsP ? N : P;
            const bool upPrescribed = hasMask && bcs.scalarMask[upCell];
            const bool downPrescribed = hasMask && bcs.scalarMask[downCell];
            const double limited = limiter_.correction(upCell, f);
            if (upIsP) {
                if (!upPrescribed) b(P) -= F * limited;
                if (!downPrescribed) b(N) += F * limited;
            } else {
                if (!upPrescribed) b(N) -= (-F) * limited;
                if (!downPrescribed) b(P) += (-F) * limited;
            }
        }
    }
}

template<std::size_t Dim>
void Convection<Dim>::discretize(SparseMatrix& A, Eigen::VectorXd& b,
                                 const Field<Dim>& phi,
                                 const std::array<const Field<Dim>*, Dim>& velocities,
                                 const ConvectionBCs& bcs,
                                 const std::array<Field<Dim>, Dim>* phiGrad) {
    const std::size_t n = mesh_.nCells();
    std::vector<Triplet> convTriplets;
    std::vector<double> diagInc;
    convTriplets.reserve(n * (2 * Dim + 1));
    discretizeImpl(convTriplets, b, diagInc, phi, velocities, bcs, phiGrad);
    for (std::size_t i = 0; i < n; ++i)
        if (diagInc[i] != 0.0) convTriplets.emplace_back(static_cast<int>(i), static_cast<int>(i), diagInc[i]);
    SparseMatrix Aconv(n, n);
    Aconv.setFromTriplets(convTriplets.begin(), convTriplets.end());
    A += Aconv;
}

template<std::size_t Dim>
void Convection<Dim>::discretize(std::vector<Triplet>& triplets, Eigen::VectorXd& b,
                                 std::vector<double>& diagInc,
                                 const Field<Dim>& phi,
                                 const std::array<const Field<Dim>*, Dim>& velocities,
                                 const ConvectionBCs& bcs,
                                 const std::array<Field<Dim>, Dim>* phiGrad) {
    discretizeImpl(triplets, b, diagInc, phi, velocities, bcs, phiGrad);
}

template<std::size_t Dim>
void Convection<Dim>::discretize(std::vector<Triplet>& triplets, Eigen::VectorXd& b,
                                 const Field<Dim>& phi,
                                 const std::array<const Field<Dim>*, Dim>& velocities,
                                 const ConvectionBCs& bcs,
                                 const std::array<Field<Dim>, Dim>* phiGrad) {
    const std::size_t n = mesh_.nCells();
    std::vector<double> diagInc;
    discretizeImpl(triplets, b, diagInc, phi, velocities, bcs, phiGrad);
    for (std::size_t i = 0; i < n; ++i)
        if (diagInc[i] != 0.0) triplets.emplace_back(static_cast<int>(i), static_cast<int>(i), diagInc[i]);
}

template class Convection<2>;
template class Convection<3>;

} // namespace fvm
