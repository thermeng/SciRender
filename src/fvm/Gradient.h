#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "fvm/SlopeLimiter.h"
#include <array>
#include <cstddef>
#include <utility>
#include <vector>
#include <Eigen/Dense>

namespace fvm {

enum class GradientScheme { LeastSquares, GreenGaussCellBased, GreenGaussNodeBased };

template<std::size_t Dim>
class Gradient {
public:
    explicit Gradient(const Mesh<Dim>& mesh, GradientScheme scheme = GradientScheme::LeastSquares);

    void setScheme(GradientScheme scheme);

    void compute(const Field<Dim>& phi,
                 std::array<Field<Dim>, Dim>& grad,
                 const std::vector<char>& dirichletMask = {},
                 const std::vector<double>& dirichletValues = {}) const;

    void setLimitGradients(bool limit) { limitGradients_ = limit; }

    void setLimiter(const SlopeLimiterConfig& config) { limiterConfig_ = config; }

private:
    double cellValue_(std::size_t cell, const Field<Dim>& phi,
                      const std::vector<char>& dirichletMask,
                      const std::vector<double>& dirichletValues) const;

    void accumulateGreenGauss_(const std::vector<double>& phiFace,
                               std::array<Field<Dim>, Dim>& grad) const;

    void computeGreenGaussCellBased_(const Field<Dim>& phi, std::array<Field<Dim>, Dim>& grad,
                                     const std::vector<char>& dirichletMask,
                                     const std::vector<double>& dirichletValues) const;

    void computeGreenGaussNodeBased_(const Field<Dim>& phi, std::array<Field<Dim>, Dim>& grad,
                                     const std::vector<char>& dirichletMask,
                                     const std::vector<double>& dirichletValues) const;

    void computeLeastSquares_(const Field<Dim>& phi, std::array<Field<Dim>, Dim>& grad,
                              const std::vector<char>& dirichletMask,
                              const std::vector<double>& dirichletValues) const;

    void limitGradient_(const Field<Dim>& phi,
                        std::array<Field<Dim>, Dim>& grad,
                        const std::vector<char>& dirichletMask,
                        const std::vector<double>& dirichletValues) const;

    void buildNormalMatrix_() const;

    const Mesh<Dim>& mesh_;
    GradientScheme scheme_ = GradientScheme::LeastSquares;
    mutable std::vector<Eigen::Matrix<double, Dim, Dim>> M_all_;
    // Rank-truncated: wall cells have only Dim-1 interior neighbours, so a plain inverse blows up.
    mutable std::vector<Eigen::Matrix<double, Dim, Dim>> Mpinv_all_;
    mutable std::vector<Eigen::Matrix<double, Dim, 1>> rhs_all_;
    struct StencilEntry {
        std::size_t cell;
        std::array<double, Dim> d; // x_other - x_cell
    };
    mutable std::vector<std::vector<StencilEntry>> stencil_;
    mutable bool normalMatrixBuilt_ = false;
    bool limitGradients_ = false;
    SlopeLimiterConfig limiterConfig_;
};

extern template class Gradient<2>;
extern template class Gradient<3>;

} // namespace fvm
