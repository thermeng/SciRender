#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/Types.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/BoundaryConditions.h"
#include "fvm/Gradient.h"
#include "fvm/LinearSolverDispatcher.h"
#include <Eigen/Sparse>
#include <atomic>
#include <array>
#include <vector>
#include <memory>
#include <cstddef>
#include <utility>

namespace fvm {

template<std::size_t Dim>
class PressureCorrection {
public:
    struct Config : public cfd::CaseSettings {
        bool useAMGPreconditioner = true;
    };

    struct PressureSolverStats {
        std::size_t solves = 0;
        std::size_t amgSolves = 0;
        std::size_t amgBuilds = 0;
        std::size_t amgRejected = 0;
        std::size_t krylovIters = 0;
        std::size_t amgKrylovIters = 0;
        double amgSeconds = 0.0;
        double buildSeconds = 0.0;
    };

    PressureCorrection(const Mesh<Dim>& mesh, const Config& config);
    PressureCorrection(const Mesh<Dim>& mesh);
    void setConfig(const Config& cfg) {
        config_ = cfg;
        linearSolver_.setConfig(solverConfig_(cfg));
    }
    const std::vector<char>& pressureMask() const { return pMask_; }
    const std::array<Field<Dim>, Dim>& pressureGradient() const { return pressureGrad_; }
    const std::array<Field<Dim>, Dim>& pPrimeGradient() const { return pPrimeGrad_; }

    void refreshPressureGradient(const Field<Dim>& pressure);

    void setPressureGradient(Gradient<Dim>* g) { pressureGradient_ = g; }

    // Isolated cells are pinned and excluded; their mass balance cannot be corrected.
    std::size_t isolatedCellCount() const { return isolatedCellCount_; }

    std::size_t lastSolveIterations() const { return lastSolveIterations_; }
    double lastSolveResidual() const { return lastSolveResidual_; }
    bool lastSolveProducedNonFinite() const { return lastSolveProducedNonFinite_; }
    std::size_t lastReverseFlowFaces() const { return lastReverseFlowFaces_; }
    const PressureSolverStats& pressureStats() const { return pressureStats_; }
    void resetPressureStats() { pressureStats_ = PressureSolverStats{}; }
    bool amgBuilt() const { return amgBuilt_; }
    int amgLevels() const { return linearSolver_.amgLevels(0); }
    std::vector<int> amgLevelSizes() const { return linearSolver_.amgLevelSizes(0); }
    const std::vector<double>& amgLastResidualHistory() const { return linearSolver_.amgLastResidualHistory(0); }

    void solve(
        const VectorField<Dim>& uStar,
        const std::array<std::vector<double>, Dim>& dCoeff,
        const Field<Dim>& pressure,
        Field<Dim>& pPrime,
        const BCDiscretization& bc,
        const std::vector<double>* faceVolFlux = nullptr,
        const std::atomic<bool>* cancel = nullptr);

private:
    static typename LinearSolverDispatcher<Dim>::Config solverConfig_(const Config& cfg);

    const Mesh<Dim>& mesh_;
    Config config_;
    std::unique_ptr<Gradient<Dim>> gradientCalc_;
    Gradient<Dim>* pressureGradient_ = nullptr;
    std::array<Field<Dim>, Dim> pressureGrad_;
    std::array<Field<Dim>, Dim> pPrimeGrad_;

    mutable std::vector<Triplet> triplets_;
    mutable Eigen::VectorXd bVec_;
    mutable std::vector<char> pMask_;
    mutable std::vector<double> pVals_;
    mutable std::vector<char> isPressureOutlet_;
    mutable Field<Dim> divU_;
    mutable std::vector<std::vector<std::pair<std::size_t, double>>> rowAcc_;

    std::size_t isolatedCellCount_ = 0;
    bool isolatedCellsReported_ = false;
    std::size_t lastSolveIterations_ = 0;
    double lastSolveResidual_ = 0.0;
    bool lastSolveProducedNonFinite_ = false;
    std::size_t lastReverseFlowFaces_ = 0;
    mutable PressureSolverStats pressureStats_{};

    LinearSolverDispatcher<Dim> linearSolver_;
    bool amgBuilt_ = false;

    mutable SparseMatrix A_;
    mutable bool aPatternBuilt_ = false;
    mutable std::size_t aPatternHash_ = 0;
    mutable std::vector<int> aTripletToValuePos_;
};

extern template class PressureCorrection<2>;
extern template class PressureCorrection<3>;

} // namespace fvm