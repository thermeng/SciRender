#pragma once

#include "fvm/AMG.h"
#include "fvm/Types.h"
#include "mesh/Mesh.h"

#include <Eigen/Sparse>
#include <Eigen/IterativeLinearSolvers>

#include <array>
#include <atomic>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace fvm {

template<std::size_t Dim>
class LinearSolverDispatcher {
public:
    struct Config {
        bool amgAsSolver = false;
        std::size_t amgRebuildInterval = 5;
        int amgCycles = 2;
        double amgMaxResidual = 1e-8;
        bool solverStats = false;
        cfd::AmgSettings amgConfig;
        std::array<std::string, Dim> labels = defaultLabels();

        static std::array<std::string, Dim> defaultLabels() {
            constexpr const char* kNames[] = {"momentum[U]", "momentum[V]", "momentum[W]"};
            std::array<std::string, Dim> l;
            for (std::size_t d = 0; d < Dim; ++d)
                l[d] = (d < 3) ? kNames[d] : "momentum";
            return l;
        }
    };

    struct Result {
        Eigen::VectorXd x;
        bool failed = false;
        std::size_t krylovIters = 0;
        double tolerance = 0.0;
        std::vector<double> residualHistory;
    };

    LinearSolverDispatcher(const Mesh<Dim>& mesh, const Config& config);

    void setConfig(const Config& config);

    Result solve(std::size_t component, const SparseMatrix& A, const Eigen::VectorXd& b,
                 const Eigen::VectorXd& warmStart,
                 const std::atomic<bool>* cancelRequested = nullptr,
                 bool quiet = false);

    std::size_t solves() const { return stats_.solves; }
    std::size_t amgSolves() const { return stats_.amgSolves; }
    std::size_t amgStandaloneSolves() const { return stats_.amgStandaloneSolves; }
    std::size_t amgBuilds() const { return stats_.amgBuilds; }
    std::size_t krylovIters() const { return stats_.krylovIters; }
    std::size_t amgCycleIters() const { return stats_.amgCycleIters; }
    double amgSeconds() const { return stats_.amgSeconds; }
    double buildSeconds() const { return stats_.buildSeconds; }
    double dispatchSeconds() const { return stats_.dispatchSeconds; }

    void printStats() const;

    bool amgBuilt(std::size_t d) const;
    int amgLevels(std::size_t d) const;
    std::vector<int> amgLevelSizes(std::size_t d) const;
    int amgLastIterations(std::size_t d) const;
    double amgLastResidual(std::size_t d) const;
    const std::vector<double>& amgLastResidualHistory(std::size_t d) const;

private:
    const Mesh<Dim>& mesh_;
    Config config_;

    mutable std::array<AMGHierarchy, Dim> amg_;
    mutable std::array<AMGPreconditioner, Dim> amgPrec_;
    mutable std::array<Eigen::BiCGSTAB<SparseMatrix, AMGPreconditioner>, Dim> amgSolver_;
    mutable std::array<Eigen::ConjugateGradient<SparseMatrix, Eigen::Lower|Eigen::Upper,
                                                 AMGPreconditioner>, Dim> cgAmgSolver_;
    mutable std::array<bool, Dim> amgBuilt_{};
    mutable std::array<std::size_t, Dim> amgPatternHash_{};
    mutable std::array<std::size_t, Dim> amgValueUpdates_{};
    mutable std::array<bool, Dim> amgPatternAnalyzed_{};
    mutable std::array<bool, Dim> amgPathLogged_{};
    mutable std::array<bool, Dim> amgHierarchyLogged_{};

    struct Stats {
        std::size_t solves = 0;
        std::size_t amgSolves = 0;
        std::size_t amgStandaloneSolves = 0;
        std::size_t amgBuilds = 0;
        std::size_t krylovIters = 0;
        std::size_t amgCycleIters = 0;
        double amgSeconds = 0.0;
        double buildSeconds = 0.0;
        double dispatchSeconds = 0.0;
    };
    mutable Stats stats_{};

    static bool hasPositiveOffDiagonals_(const SparseMatrix& A);

    const std::string& label_(std::size_t component) const {
        return config_.labels[component];
    }
};

extern template class LinearSolverDispatcher<2>;
extern template class LinearSolverDispatcher<3>;

} // namespace fvm
