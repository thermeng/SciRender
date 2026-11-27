#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "fvm/Types.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/SlopeLimiter.h"
#include <array>
#include <vector>
#include <cstddef>

namespace fvm {

struct ConvectionBCs {
    std::vector<char> scalarMask;
    std::vector<double> scalarValues;
    std::vector<std::vector<char>> velocityMask;
    std::vector<std::vector<double>> velocityValues;
    std::vector<double> faceScalarInletValues;
    const std::vector<FaceVelocityBC>* faceBC = nullptr;
};

template<std::size_t Dim>
class Convection {
public:
    Convection(const Mesh<Dim>& mesh);

    void setScheme(ConvectionScheme scheme);

    void setLimiter(const SlopeLimiterConfig& config);

    void discretize(SparseMatrix& A, Eigen::VectorXd& b,
                    const Field<Dim>& phi,
                    const std::array<const Field<Dim>*, Dim>& velocities,
                    const ConvectionBCs& bcs,
                    const std::array<Field<Dim>, Dim>* phiGrad = nullptr);

    void discretize(std::vector<Triplet>& triplets, Eigen::VectorXd& b, std::vector<double>& diagInc,
                    const Field<Dim>& phi,
                    const std::array<const Field<Dim>*, Dim>& velocities,
                    const ConvectionBCs& bcs,
                    const std::array<Field<Dim>, Dim>* phiGrad = nullptr);

    void discretize(std::vector<Triplet>& triplets, Eigen::VectorXd& b,
                    const Field<Dim>& phi,
                    const std::array<const Field<Dim>*, Dim>& velocities,
                    const ConvectionBCs& bcs,
                    const std::array<Field<Dim>, Dim>* phiGrad = nullptr);

private:
    void discretizeImpl(std::vector<Triplet>& triplets, Eigen::VectorXd& b, std::vector<double>& diagInc,
                        const Field<Dim>& phi,
                        const std::array<const Field<Dim>*, Dim>& velocities,
                        const ConvectionBCs& bcs,
                        const std::array<Field<Dim>, Dim>* phiGrad);

    const Mesh<Dim>& mesh_;
    ConvectionScheme scheme_ = ConvectionScheme::Upwind;
    SlopeLimiter<Dim> limiter_;
};

extern template class Convection<2>;
extern template class Convection<3>;

} // namespace fvm
