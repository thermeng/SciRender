#pragma once

#include "cfd/cfd_types.h"
#include "fvm/Types.h"
#include <Eigen/Sparse>
#include <atomic>
#include <iosfwd>
#include <vector>
#include <cstddef>

namespace fvm {

struct AMGLevel {
    SparseMatrix P;
    SparseMatrix R;
    Eigen::SparseMatrix<double, Eigen::RowMajor> ARM;
    std::vector<double> invDiag;
    std::vector<int> diagPos;
    Eigen::SparseMatrix<double, Eigen::RowMajor> AT;
    std::vector<int> cfSplit;
    int nCoarse = 0;
};

class AMGHierarchy {
public:
    using Config = cfd::AmgSettings;

    AMGHierarchy() = default;
    explicit AMGHierarchy(Config config, int blockDim = 2);

    AMGHierarchy(const AMGHierarchy&) = delete;
    AMGHierarchy& operator=(const AMGHierarchy&) = delete;
    AMGHierarchy(AMGHierarchy&&) = default;
    AMGHierarchy& operator=(AMGHierarchy&&) = default;

    // Precomputed pattern hash lets a cached build skip the O(nnz) hash pass.
    void build(const SparseMatrix& A, std::size_t patternHash);

    bool solve(const Eigen::VectorXd& b, Eigen::VectorXd& x,
               const std::atomic<bool>* cancel = nullptr);

    bool applyCycle(const Eigen::VectorXd& b, Eigen::VectorXd& x) const;

    bool isBuilt() const { return built_; }

    int numLevels() const { return nlevels_; }
    int fineSize() const { return n_; }
    const std::vector<int>& levelSizes() const { return levelSizes_; }
    int lastIterations() const { return lastIterations_; }
    double lastResidual() const { return lastResidual_; }
    const std::vector<double>& lastResidualHistory() const { return lastResidualHistory_; }

    void printHierarchy(const char* name, std::ostream& os) const;
    void printVerbose(const char* name, std::ostream& os) const;

private:
    Config config_;
    int blockDim_ = 2;
    int n_ = 0;
    std::vector<std::vector<int>> aggMaps_;
    std::vector<int> aggSizes_;
    std::size_t aggPatternHash_ = 0;
    struct AggLevelCache {
        std::vector<int> scatter;
    };
    std::vector<AggLevelCache> aggCaches_;
    std::vector<AMGLevel> levels_;
    std::vector<int> levelSizes_;
    int nlevels_ = 0;
    bool built_ = false;
    mutable int lastIterations_ = 0;
    mutable double lastResidual_ = 0.0;
    mutable std::vector<double> lastResidualHistory_;
    std::vector<int> fineScatter_;
    bool fineScatterReady_ = false;
    mutable std::vector<Eigen::VectorXd> flexRCoarseScratch_;
    mutable std::vector<Eigen::VectorXd> flexXCoarseScratch_;
    std::vector<double> scale_;
    mutable double buildSeconds_ = 0.0;
    mutable double solveSeconds_ = 0.0;
    mutable std::vector<double> levelSeconds_;

    void refreshAggregationOperators_(const SparseMatrix& A);
    void buildAggScatterCaches_();
    void buildFineScatter_(const SparseMatrix& A);
    void buildDiagCache_(AMGLevel& level);
    bool aggregationVcycle_(int level, const Eigen::VectorXd& b,
                            Eigen::VectorXd& x) const;
    bool applyFlexibleCycle_(const Eigen::VectorXd& b, Eigen::VectorXd& x,
                             double* outResNorm = nullptr) const;
    bool solveFlexible_(const Eigen::VectorXd& b, Eigen::VectorXd& x,
                        const std::atomic<bool>* cancel) const;
    bool solveAggregation_(const Eigen::VectorXd& b, Eigen::VectorXd& x,
                           const std::atomic<bool>* cancel) const;
    bool applyFlexibleFineCycle_(const Eigen::VectorXd& b,
                                 Eigen::VectorXd& x) const;
    bool solveFlexibleFine_(const Eigen::VectorXd& b, Eigen::VectorXd& x,
                            const std::atomic<bool>* cancel) const;
    void fineGaussSeidel_(const Eigen::VectorXd& b, Eigen::VectorXd& x,
                          int sweeps) const;
    void flexCycleImpl_(int level, const Eigen::VectorXd& b, Eigen::VectorXd& x,
                        double* outResNorm) const;
    void coarsenAndProlong_(int level, const Eigen::VectorXd& r,
                            Eigen::VectorXd& x) const;
    void gaussSeidel(const AMGLevel& level,
                     const Eigen::VectorXd& b, Eigen::VectorXd& x,
                     int numSweeps, bool forward) const;
    void gaussSeidelResidual_(const AMGLevel& level, const Eigen::VectorXd& b,
                              Eigen::VectorXd& x, Eigen::VectorXd& r,
                              int numSweeps, bool forward) const;
};

class AMGPreconditioner {
public:
    AMGPreconditioner() : amg_(nullptr) {}

    void setAMG(const AMGHierarchy* amg) {
        amg_ = amg;
        if (amg_ && amg_->isBuilt()) {
            const int n = amg_->fineSize();
            workspace_b_.resize(n);
            workspace_x_.resize(n);
            workspace_x_.setZero();
        }
    }

    void setCycles(int cycles) { cycles_ = cycles < 1 ? 1 : cycles; }
    inline bool isReady() const { return amg_ && amg_->isBuilt(); }

    template<typename MatrixType>
    void analyzePattern(const MatrixType&) const {}

    template<typename MatrixType>
    void factorize(const MatrixType&) const {}

    template<typename MatrixType>
    void compute(const MatrixType&) const {}

    inline Eigen::ComputationInfo info() const { return Eigen::Success; }

    template<typename Rhs>
    inline const Rhs solve(const Rhs& b) const {
        ensureWorkspace_(b.size());
        if (!amg_ || !amg_->isBuilt()) {
            return Eigen::VectorXd::Zero(b.size());
        }
        workspace_b_ = b;
        workspace_x_.setZero();
        for (int i = 0; i < cycles_; ++i) amg_->applyCycle(workspace_b_, workspace_x_);
        if (!workspace_x_.allFinite()) workspace_x_.setZero();
        return workspace_x_;
    }

    inline int rows() const { return amg_ ? amg_->fineSize() : 0; }
    inline int cols() const { return amg_ ? amg_->fineSize() : 0; }

private:
    void ensureWorkspace_(std::size_t n) const {
        if (workspace_b_.size() != static_cast<Eigen::Index>(n))
            workspace_b_.resize(n);
        if (workspace_x_.size() != static_cast<Eigen::Index>(n)) {
            workspace_x_.resize(n);
            workspace_x_.setZero();
        }
    }

    const AMGHierarchy* amg_;
    int cycles_ = 1;
    mutable Eigen::VectorXd workspace_b_;
    mutable Eigen::VectorXd workspace_x_;
};

} // namespace fvm
