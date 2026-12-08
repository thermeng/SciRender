#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/Types.h"
#include "fvm/Poisson.h"
#include "fvm/Convection.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/LinearSolverDispatcher.h"
#include <Eigen/IterativeLinearSolvers>
#include <array>
#include <cstddef>
#include <limits>
#include <vector>

namespace fvm {

// Generic steady/transient scalar transport: diffusion (Poisson) + convection
// (existing scheme/limiter machinery) + optional implicit diagonal source +
// implicit time term, under-relaxed and solved through the AMG dispatcher.
// Physics (diffusivity field, explicit source, diag coefficient, BCs) is
// supplied per solve by the owning model (SST k/omega, energy).
template<std::size_t Dim>
class ScalarTransport {
public:
    struct Config {
        cfd::AmgSettings amgConfig = cfd::AmgSettings::momentumDefaults();
        int amgCycles = 1;
        double amgMaxResidual = 0.1;
        fvm::SlopeLimiterConfig limiter;
        const char* label = "scalar";
    };

    struct Inputs {
        const Field<Dim>* diffCoeff = nullptr;
        const Field<Dim>* source = nullptr;
        const Field<Dim>* diagCoeff = nullptr; // nullptr = all zero
        const std::vector<char>* bcMask = nullptr;
        const std::vector<double>* bcVals = nullptr;
        const std::vector<FaceVelocityBC>* faceBCs = nullptr;
        const std::array<Field<Dim>, Dim>* phiGrad = nullptr; // nullptr = compute internally
        ConvectionScheme scheme = ConvectionScheme::Upwind;
        double underRelax = 1.0;
        double clampLo = -std::numeric_limits<double>::max();
        double clampHi = std::numeric_limits<double>::max();
    };

    ScalarTransport(const Mesh<Dim>& mesh, Config config);
    void setConfig(const Config& config);

    // Solve one transport equation for phi in place. Returns the algebraic
    // residual ||b - A x|| / ||b|| of the linear solve.
    double solve(Field<Dim>& phi, const VectorField<Dim>& velocity,
                 const Inputs& inputs,
                 double dt, double dtPrev, TimeScheme timeScheme,
                 const Field<Dim>* old, const Field<Dim>* oldPrev);

    // Green-Gauss gradients of phi (Dirichlet cells take mask values),
    // used by owners that need gradients for physics before solving.
    void computeGradients(std::array<Field<Dim>, Dim>& out,
                          const Field<Dim>& phi,
                          const std::vector<char>& mask,
                          const std::vector<double>& vals) const;

    // Clamp phi into [lo, hi], forcing Dirichlet cells to their values.
    void clamp(Field<Dim>& phi, double lo, double hi,
               const std::vector<char>& mask,
               const std::vector<double>& vals) const;

    double buildSeconds() const { return dispatcher_.buildSeconds(); }
    double amgSeconds() const { return dispatcher_.amgSeconds(); }
    std::size_t amgBuilds() const { return dispatcher_.amgBuilds(); }

private:
    void applyUnderRelaxation_(SparseMatrix& A, Eigen::VectorXd& b,
                               const Field<Dim>& phi, double alpha,
                               const std::vector<char>& mask) const;
    void limitField_(Field<Dim>& phi, double lo, double hi,
                     const std::vector<char>& mask,
                     const std::vector<double>& vals) const;
    Eigen::VectorXd solveSystem_(const SparseMatrix& A, const Eigen::VectorXd& b,
                                 const Field<Dim>& phi, const char* label);

    static typename LinearSolverDispatcher<Dim>::Config
    dispatcherConfig_(const Config& config) {
        typename LinearSolverDispatcher<Dim>::Config c;
        c.amgConfig = config.amgConfig;
        c.amgCycles = config.amgCycles;
        c.amgMaxResidual = config.amgMaxResidual;
        c.labels[0] = config.label;
        return c;
    }

    const Mesh<Dim>& mesh_;
    Config config_;
    mutable std::vector<double> invVol_;
    std::array<Field<Dim>, Dim> gradBuf_{};

    Poisson<Dim> poisson_;
    Convection<Dim> convection_;
    LinearSolverDispatcher<Dim> dispatcher_;
};

extern template class ScalarTransport<2>;
extern template class ScalarTransport<3>;

} // namespace fvm
