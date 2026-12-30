#pragma once

#include "cfd/cfd_types.h"
#include "cfd/convergence_policy.h"
#include "mesh/Mesh.h"
#include "mesh/BoundaryUtils.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/Cancellable.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/BoundaryConditions.h"
#include "fvm/TransientDriver.h"
#include "fvm/Momentum.h"
#include "fvm/SSTModel.h"
#include "fvm/EnergyModel.h"
#include "fvm/Gradient.h"
#include "fvm/PressureCorrection.h"
#include "fvm/LinearSolverDispatcher.h"
#include "fvm/Residual.h"
#include "fvm/VelocityCorrection.h"
#include "io/Checkpoint.h"

#include <Eigen/Sparse>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace fvm {

template<std::size_t Dim>
class SIMPLE;
template<std::size_t Dim>
class TransientDriver;

double residentSetMiB();

template<std::size_t Dim>
class CFDSolver : public Cancellable {
public:
    using TransientConfig = cfd::TransientSettings;

    struct InletTurbulence {
        std::string patch;          // patch name (legacy path)
        std::vector<std::size_t> faces; // face indices (face-index-based path)
        double k = 1e-3;
        double omega = 1.0;
    };

    struct Config : public cfd::CaseSettings {
        Config& operator=(const cfd::CaseSettings& s) {
            static_cast<cfd::CaseSettings&>(*this) = s;
            return *this;
        }
        double kInf = 1e-3;
        double omegaInf = 1.0;
        SolverType solverType = SolverType::SIMPLE;
        ConvectionScheme convectionScheme = ConvectionScheme::SecondOrderUpwind;
        GradientScheme gradientScheme = GradientScheme::LeastSquares;
        bool pressureUseAMGPreconditioner = true;

        bool limitPressureCorrection = true;   // CaseSettings: false
        double pressureCorrectionLimit = 1e6;  // CaseSettings: 5.0
std::size_t pressureRefCell = SIZE_MAX; // CaseSettings: 0
    double turbulenceAmgMaxResidual = 1e-8; // CaseSettings: 0.1
        std::vector<InletTurbulence> inletTurbulence;

        std::function<void(int, double, double)> iterationCallback;
        std::function<void(int, double, const VectorField<Dim>&, const Field<Dim>&)> renderCallback;
        std::function<void(int, double, const VectorField<Dim>&, const Field<Dim>&)> transientCallback;
        CheckpointConfig checkpoint;
        TransientConfig transient;
        cfd::ResolvedStoppingPolicy stoppingPolicy;
    };

    using VelocityBCType = ::fvm::VelocityBCType;
    using VelocityBC = ::fvm::VelocityBC;
    using VelocityPatch = ::fvm::VelocityPatch;
    using FaceVelocityBC = ::fvm::FaceVelocityBC;

    CFDSolver(const Mesh<Dim>& mesh, double rho, double nu, const Config& config = Config{});
    // Defined in CFDSolver.cpp: the transient driver member is incomplete here.
    virtual ~CFDSolver();

    enum class Status {
        NotConverged,  // the iteration budget ran out before the tolerance
        Converged,     // the tolerance was met (and held) before the budget
        Completed,     // a transient run reached its end time
        Aborted,       // NaN/Inf residual or a detected divergence
        Cancelled      // the user cancelled the run
    };
    enum class Failure {
        None,
        NonFiniteContinuity,   // the continuity residual became NaN/Inf
        DivergingContinuity,   // the continuity residual grew for too long
        NonFiniteTurbulence,   // the k/omega transport produced NaN/Inf
        NonFiniteEnergy,       // the temperature transport produced NaN/Inf
        MomentumSolveFailed,   // a momentum linear solve broke down
        PressureSolveFailed    // a pressure linear solve broke down
    };
    Status status() const { return status_; }
    bool converged() const { return status_ == Status::Converged; }
    Failure failure() const { return failure_; }
    const char* statusText() const;
    const char* failureText() const;

    void bindVelocity(VectorField<Dim>& velocity);
    void bindPressure(Field<Dim>& pressure);
    VectorField<Dim>& boundVelocity();
    const VectorField<Dim>& boundVelocity() const;
    Field<Dim>& boundPressure();
    const Field<Dim>& boundPressure() const;

    SSTModel<Dim>* turbulence();
    const SSTModel<Dim>* turbulence() const;

    // Passive energy equation (optional; created by enableEnergy).
    void enableEnergy(double alphaThermal, const Field<Dim>& initialTemperature);
    EnergyModel<Dim>* energy();
    const EnergyModel<Dim>* energy() const;

    std::array<double, Dim> finalMomentumResiduals() const {
        std::array<double, Dim> r{};
        r[0] = lastMomResidU_;
        if constexpr (Dim >= 2) r[1] = lastMomResidV_;
        if constexpr (Dim >= 3) r[2] = lastMomResidW_;
        return r;
    }

    // Residual normalization state, for snapshot capture across restarts.
    double contResidRef() const { return contResidRef_; }
    const std::array<double, Dim>& momResidRef() const { return momResidRef_; }
    double kResidRef() const { return kResidRef_; }
    double omegaResidRef() const { return omegaResidRef_; }
    double energyResidRef() const { return energyResidRef_; }
    std::size_t contRefSamples() const { return contResidRefSamples_; }
    std::size_t momRefSamples() const { return momResidRefSamples_; }
    std::size_t turbRefSamples() const { return turbResidRefSamples_; }
    std::size_t energyRefSamples() const { return energyResidRefSamples_; }
    double lastContResidScaled() const { return lastContResid_; }
    double lastKResidScaled() const { return lastKResid_; }
    double lastOmegaResidScaled() const { return lastOmegaResid_; }
    double lastEnergyResidScaled() const { return lastEnergyResid_; }

    std::size_t momentumAmgSolves() const { return linearSolverDispatcher_.amgSolves(); }
    std::size_t momentumAmgStandaloneSolves() const {
        return linearSolverDispatcher_.amgStandaloneSolves();
    }
    std::size_t momentumAmgBuilds() const { return linearSolverDispatcher_.amgBuilds(); }
    // Iteration progress, not equation satisfaction (diagnostic only).
    double finalMomentumChange() const { return lastMomChange_; }

    int lastIterations() const;
    bool updateStoppingPolicy(const cfd::ResolvedStoppingPolicy& policy);
    double finalContinuityResidual() const;
    double finalNormalizedContinuityResidual() const;
    double finalMassImbalance() const;
    double finalMomentumResidual() const;

    struct RestartState {
        bool hasSteady = false;
        int steadyIteration = 0;
        double steadyCont = 0.0;
        double steadyMom = 0.0;
        bool hasVelocity = false;
        std::array<std::vector<double>, Dim> velocity{};
        std::vector<double> pressure;
        bool hasTurbulence = false;
        std::vector<double> k;
        std::vector<double> omega;
        std::vector<double> nut;
        bool hasTemperature = false;
        std::vector<double> temperature;
        bool hasTransient = false;
        double time = 0.0;
        double dt = 0.0;
        double dtPrev = 0.0;
        int step = 0;
        bool hasVelocityHistory = false;
        std::array<std::vector<double>, Dim> velocityNM1{};
        bool hasTurbulenceHistory = false;
        std::vector<double> kNM1;
        std::vector<double> omegaNM1;
        bool hasTemperatureHistory = false;
        std::vector<double> temperatureNM1;
        // Residual normalization state (see SolutionSnapshot). When refs are
        // absent, last* scaled values seed them on the first updateResiduals_.
        bool hasResidRefs = false;
        double contResidRef = 0.0;
        std::array<double, 3> momResidRef{0.0, 0.0, 0.0};
        double kResidRef = 0.0, omegaResidRef = 0.0, energyResidRef = 0.0;
        std::size_t contRefSamples = 0, momRefSamples = 0, turbRefSamples = 0, energyRefSamples = 0;
        bool hasLastResid = false;
        double lastCont = 0.0, lastMomU = 0.0, lastMomV = 0.0, lastMomW = 0.0;
        double lastK = 0.0, lastOmega = 0.0, lastEnergy = 0.0;
    };
    void setRestartState(RestartState state) { restartState_ = std::move(state); }
    bool hasRestartState() const { return restartState_.has_value(); }

    std::unique_ptr<TransientDriver<Dim>> transientDriver_;
    bool hasRestoredTransientState_ = false;

private:
    friend class SIMPLE<Dim>;
    friend class TransientDriver<Dim>;

    // Exposes the cancel flag without widening friendship.
    std::atomic<bool>* cancelFlag() { return &cancelRequested_; }

    const Field<Dim>& zeroSource_() const;
    void refreshBuoyancySources_();

    // The compiled boundary view is owned by the BC spec; callers never cache it.
    const BCDiscretization& bcDiscretization() const { return bc_.discretization(); }

    void relaxNut_(const Field<Dim>& previous, double alpha = nutUnderRelax);

    void initializeSolve_(VectorField<Dim>& velocity, Field<Dim>& pressure);
    void performIteration_(VectorField<Dim>& velocity, Field<Dim>& pressure, std::size_t iter);
    void solveMomentumComponent_(std::size_t d, VectorField<Dim>& uStar,
                                 const VectorField<Dim>& velocityOld,
                                 const std::array<Field<Dim>, Dim>& pressureGrad,
                                 const std::vector<double>* faceVolFlux = nullptr,
                                 const TransientParams<Dim>& tp = TransientParams<Dim>{});
    void applyStoppingPolicy_();
    bool isPiso_() const;
    bool aborted() const { return aborted_; }
    void fail_(Failure reason);
    void saveCheckpoint_(std::size_t iter);
    void saveCheckpoint_(std::size_t iter, const TransientBlock<Dim>* transient);

    void applyPressureCorrection_(VectorField<Dim>& uStar, double alphaP,
                                  bool applyLimiter,
                                  const std::vector<double>* faceVolFlux = nullptr);
    void updateResiduals_();
    void capturePredictedContinuity_();
    void computeProvisionalFaceFlux_(const VectorField<Dim>* velocity = nullptr);
    void computeFaceBasedPressureGradient_(const Field<Dim>& p,
                                           std::array<Field<Dim>, Dim>& grad) const;
    void correctFaceFluxWithPressure_(const std::vector<double>& faceFluxDelta);
    double momentumResidual_(std::size_t d) const;
    bool checkConvergence_(std::size_t iter, bool checkTolerance = true,
                           bool checkCancel = true);

    void printHeader_(bool isTransient) const;
    void printIterationRow_(bool isTransient, int iter, double time, double dt);
    void printFinalStats_(bool isTransient, int step = 0, double time = 0.0, double dt = 0.0) const;
    void printPressureSolverStats_() const;
    mutable int headerCounter_ = 0; // for repeating header every N lines

    bool limitPressureCorrection_(Field<Dim>& pPrime);

    void applyPressureSolverConfig_();
    void updateMaxInletSpeed_();

    // --- shared context ---
    const Mesh<Dim>& mesh_;
    double rho_, nu_;
    Config config_;
    // Declared before pressureCorrection_ so they outlive it (reverse destruction).
    std::unique_ptr<Gradient<Dim>> gradientCalc_;
    std::unique_ptr<Gradient<Dim>> pressureGradientCalc_;

    Momentum<Dim> momentum_;
    PressureCorrection<Dim> pressureCorrection_;

    Field<Dim> pPrime_;
    Field<Dim> divBuffer_;
    Field<Dim> pressureBeforeCorrection_;
    std::array<Field<Dim>, Dim> pressureGradBefore_{};
    VectorField<Dim> uStar_;
    std::array<Field<Dim>, Dim> dpdx_{};
    std::array<Field<Dim>, Dim> diag_{};
    std::array<std::vector<double>, Dim> dCoeff_;
    std::vector<double> faceVolFlux_;
    bool useProvisionalFlux_ = false;

    std::optional<std::reference_wrapper<VectorField<Dim>>> velocity_;
    std::optional<std::reference_wrapper<Field<Dim>>> pressure_;

    BoundaryConditions<Dim> bc_;

    mutable std::array<SparseMatrix, Dim> momAsnap_;
    mutable std::array<Eigen::VectorXd, Dim> momBsnap_;
    mutable Eigen::VectorXd momentumWarmStart_;
    mutable Field<Dim> momDiag_;
    mutable std::array<Field<Dim>, Dim> velGrad_;
    mutable std::array<Field<Dim>, Dim> pressureGrad_;
    bool amgDiagnosisPrinted_ = false;

    LinearSolverDispatcher<Dim> linearSolverDispatcher_;

    VectorField<Dim> velocityOld_;
    Field<Dim> nutOld_;
    std::unique_ptr<SSTModel<Dim>> turbulence_;
    std::unique_ptr<EnergyModel<Dim>> energy_;
    std::array<Field<Dim>, 3> buoyancySources_;
    bool buoyancyActive_ = false;

    // --- residual bookkeeping shared by both drivers ---
    double lastContResid_ = 0.0;
    double lastContResidRaw_ = 0.0;
    double lastContResidPost_ = 0.0;
    double predictedContinuity_ = 0.0;
    double contResidRef_ = 0.0;
    std::size_t contResidRefSamples_ = 0;
    std::array<double, Dim> momResidRaw_{};
    std::array<double, Dim> momResidRef_{};
    std::size_t momResidRefSamples_ = 0;
    double lastMomResid_ = 0.0;
    double lastMomResidU_ = 0.0;
    double lastMomResidV_ = 0.0;
    double lastMomResidW_ = 0.0;
    double kResidRef_ = 0.0;
    double lastKResid_ = 0.0;
    double omegaResidRef_ = 0.0;
    double lastOmegaResid_ = 0.0;
    std::size_t turbResidRefSamples_ = 0;
    double energyResidRef_ = 0.0;
    double lastEnergyResid_ = 0.0;
    std::size_t energyResidRefSamples_ = 0;
    // One-shot seeding targets (scaled residuals to reproduce) consumed by
    // the first updateResiduals_() after a restart without carried refs.
    bool hasPendingResidScale_ = false;
    double pendingCont_ = 0.0;
    std::array<double, Dim> pendingMom_{};
    double pendingK_ = 0.0, pendingOmega_ = 0.0, pendingEnergy_ = 0.0;
    double lastMomChange_ = 0.0;
    double lastMomChangeU_ = 0.0;
    double lastMomChangeV_ = 0.0;
    double lastMomChangeW_ = 0.0;
    int lastIterations_ = 0;
    std::size_t divergenceCount_ = 0;
    std::vector<double> residualHistory_;

    Status status_ = Status::NotConverged;
    bool aborted_ = false;
    Failure failure_ = Failure::None;

    double maxInletSpeed_ = 0.0;
    std::size_t pPrimeLimiterHits_ = 0;

    mutable Field<Dim> zeroSourceCache_;
    mutable bool zeroSourceInitialized_ = false;

    // --- transient-side state ---
    bool restarting_ = false;
    bool hasVelocityHistory_ = false;
    std::optional<RestartState> restartState_;
    std::size_t startIteration_ = 0;
    int timeStep_ = 0;

    // --- steady-side members (used by the steady driver / shared machinery) ---
    std::unique_ptr<cfd::ConvergenceMonitor> convergenceMonitor_;
    double steadyTotalSeconds_ = 0.0;
    double steadyMomentumSeconds_ = 0.0;
    double steadyMomentumAssemblySeconds_ = 0.0;
    double steadyPredictedContinuitySeconds_ = 0.0;
    double steadyPressureSeconds_ = 0.0;
    double steadyResidualSeconds_ = 0.0;
    // No other timer covers k/omega transport.
    double steadyTurbulenceSeconds_ = 0.0;
    std::chrono::steady_clock::time_point m_iterStart;
};

extern template class CFDSolver<2>;
extern template class CFDSolver<3>;

} // namespace fvm
