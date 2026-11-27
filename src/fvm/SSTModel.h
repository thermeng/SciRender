#pragma once

#include "fvm/SSTConstants.h"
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
#include <cmath>
#include <cstddef>
#include <limits>
#include <queue>
#include <utility>
#include <vector>
#include <type_traits>

namespace fvm {

template<std::size_t Dim>
class SSTModel {
public:
    struct Config {
        SSTConstants constants;
        double kInf       = 1e-3;
        double omegaInf   = 1.0;
        double alphaK     = 0.8;
        double alphaOmega = 0.8;
        double kMin       = 1e-14;
        double omegaMin   = 1e-14;
        double kMax       = 1e3;
        double omegaMax   = 1e6;
        // Low-Re, wall-function, or per-cell y+ switching.
        enum class WallTreatment { LowRe, HighRe, AllYPlus };
        static WallTreatment wallTreatmentFromInt(int v) {
            if (v == 1) return WallTreatment::HighRe;
            if (v == 2) return WallTreatment::AllYPlus;
            return WallTreatment::LowRe;
        }
        WallTreatment wallTreatment = WallTreatment::LowRe;
        // y+ threshold for AllYPlus switching (standard: 11.225, edge of viscous sublayer).
        double yPlusThreshold = 11.225;
        bool wallFunction = false; // Deprecated: use wallTreatment. true => AllYPlus.
        double nutMaxFactor = 1e5;

        cfd::AmgSettings turbulenceAmgConfig = cfd::AmgSettings::momentumDefaults();

        int turbulenceAmgCycles = 1;
        double turbulenceAmgMaxResidual = 0.1;
        fvm::SlopeLimiterConfig limiter;
    };

    SSTModel(const Mesh<Dim>& mesh, Config config);
    void initialize(double mu, double rho, double U_ref = 1.0);
    void setConfig(const Config& config) {
        config_ = config;
        kDispatcher_.setConfig(dispatcherConfig_(config_, "turbulence[k]"));
        omegaDispatcher_.setConfig(dispatcherConfig_(config_, "turbulence[omega]"));
    }
    void setBoundaryConditions(const std::vector<FaceVelocityBC>& faceBCs);
    void computeWallDistance(const std::vector<FaceVelocityBC>& faceBCs);
    void setInletTurbulence(const std::vector<std::size_t>& faces, double k, double omega);
    void clampFields();
    void solveIteration(const VectorField<Dim>& velocity,
                        ConvectionScheme scheme);
    void solveIterationTransient(const VectorField<Dim>& velocity,
                                 ConvectionScheme scheme,
                                 double dt,
                                 double dtPrev,
                                 TimeScheme timeScheme,
                                 const Field<Dim>& kOld,
                                 const Field<Dim>& omegaOld,
                                 const Field<Dim>* kOldPrev = nullptr,
                                 const Field<Dim>* omegaOldPrev = nullptr);

    const Field<Dim>& k() const;
    const Field<Dim>& omega() const;
    const Field<Dim>& nut() const;
    Field<Dim>& nut();
    Field<Dim>& k();
    Field<Dim>& omega();

    double finalKResid() const { return kResidual_; }
    double finalOmegaResid() const { return omegaResidual_; }

    double turbulenceBuildSeconds() const {
        return kDispatcher_.buildSeconds() + omegaDispatcher_.buildSeconds();
    }
    double turbulenceSolveSeconds() const {
        return kDispatcher_.amgSeconds() + omegaDispatcher_.amgSeconds();
    }
    std::size_t turbulenceBuilds() const {
        return kDispatcher_.amgBuilds() + omegaDispatcher_.amgBuilds();
    }

    double maxYPlus() const { return maxYPlus_; }

private:
    static bool isWallType(VelocityBCType t) {
        return t == VelocityBCType::NoSlip || t == VelocityBCType::MovingWall;
    }
    static bool isInletType(VelocityBCType t) {
        return t == VelocityBCType::Inlet;
    }

    VelocityBCType faceBCType_(const std::vector<FaceVelocityBC>& faceBCs,
                               std::size_t f) const;

    void computeScalarGradients(
        std::array<Field<Dim>, Dim>& out,
        const Field<Dim>& phi,
        const std::vector<char>& mask,
        const std::vector<double>& vals) const;

    void computeStrainRate(const VectorField<Dim>& velocity);
    void computeWallDiagnostics(const VectorField<Dim>& velocity);
    // Per-cell low-Re / wall-function BCs by local y+, before transport solves.
    void updateWallBCs_(const VectorField<Dim>& velocity);
    // Merge ingested-outlet Dirichlet k/omega into masks rebuilt from fixed ones.
    void updateBackflowBCs_(const VectorField<Dim>& velocity);
    void computeBlendingFunctions();
    void computeEddyViscosity();

    // Shared by steady/transient so source caps cannot drift apart.
    void computeKDiffusionSource_(Field<Dim>& diff, Field<Dim>& src) const;
    void computeOmegaDiffusionSource_(Field<Dim>& diff, Field<Dim>& src) const;

    void applyUnderRelaxation_(SparseMatrix& A, Eigen::VectorXd& b,
                               const Field<Dim>& phi, double alpha,
                               const std::vector<char>& mask) const;

    void limitField_(Field<Dim>& phi, double lo, double hi,
                     const std::vector<char>& mask,
                     const std::vector<double>& vals) const;

    void solveTransport_(const VectorField<Dim>& velocity,
                         ConvectionScheme scheme,
                         double dt,
                         double dtPrev,
                         TimeScheme timeScheme,
                         const Field<Dim>* old,
                         const Field<Dim>* oldPrev,
                         bool isK);

    Eigen::VectorXd solveSystem_(const SparseMatrix& A, const Eigen::VectorXd& b,
                                 const Field<Dim>& phi, LinearSolverDispatcher<Dim>& dispatcher,
                                 const char* label);

    const Mesh<Dim>& mesh_;
    mutable std::vector<double> invVol_;
    Config config_;
    double mu_ = 1e-5;
    double rho_ = 1.0;

    Field<Dim> k_;
    Field<Dim> omega_;
    Field<Dim> nut_;
    Field<Dim> wallDist_;
    Field<Dim> S_;
    Field<Dim> F1_;
    Field<Dim> F2_;
    std::array<Field<Dim>, Dim> gradK_{};
    std::array<Field<Dim>, Dim> gradOmega_{};
    mutable std::array<std::array<Field<Dim>, Dim>, Dim> dUdxBuffer_{};
    mutable bool dUdxInitialized_ = false;

    std::vector<char>   kBCMask_;
    std::vector<double> kBCVals_;
    std::vector<char>   omegaBCMask_;
    std::vector<double> omegaBCVals_;
    std::vector<FaceVelocityBC> faceBCs_;

    std::vector<double> cellYPlus_;
    std::vector<char>   cellIsHighRe_;

    // Fixed wall/inlet conditions; active masks start here and add backflow.
    std::vector<char>   kFixedMask_;
    std::vector<double> kFixedVals_;
    std::vector<char>   omegaFixedMask_;
    std::vector<double> omegaFixedVals_;
    std::vector<char>   faceIsOutlet_;
    std::vector<double> outletBackflowK_;
    std::vector<double> outletBackflowOmega_;

    std::vector<char> faceIsWall_;
    std::vector<char> faceIsInlet_;
    std::vector<std::array<double, Dim>> faceVelocity_;
    std::vector<char> cellIsWall_;

    double kResidual_ = 0.0;
    double omegaResidual_ = 0.0;
    double maxYPlus_ = 0.0;
    double maxWallDistance_ = 0.0;

    Poisson<Dim>    poisson_;
    Convection<Dim> convection_;

    static typename LinearSolverDispatcher<Dim>::Config
    dispatcherConfig_(const Config& config, const char* label) {
        typename LinearSolverDispatcher<Dim>::Config c;
        c.amgConfig = config.turbulenceAmgConfig;
        c.amgCycles = config.turbulenceAmgCycles;
        c.amgMaxResidual = config.turbulenceAmgMaxResidual;
        c.labels[0] = label;
        return c;
    }

    LinearSolverDispatcher<Dim> kDispatcher_;
    LinearSolverDispatcher<Dim> omegaDispatcher_;
};

extern template class SSTModel<2>;
extern template class SSTModel<3>;

} // namespace fvm
