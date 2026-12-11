#include "fvm/TransientDriver.h"

#include "fvm/SIMPLE.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/VelocityCorrection.h"
#include "fvm/Residual.h"
#include "fvm/SSTConstants.h"
#include "io/Checkpoint.h"
#include "core/pvd_writer.h"

#include <iomanip>
#include <cmath>
#include <optional>
#include <utility>

namespace fvm {

using cfd::ResolvedStoppingPolicy;

template<std::size_t Dim>
void TransientDriver<Dim>::solveMomentumTransient_(VectorField<Dim>& uStar, const VectorField<Dim>& velocityOld) {
    solver_.refreshBuoyancySources_();
    // Must use the same gradient operator as the pressure correction.
    solver_.pressureGradientCalc_->compute(solver_.boundPressure(), solver_.pressureGrad_);
    if constexpr (Dim == 2) {
        solver_.solveMomentumComponent_(0, uStar, velocityOld, solver_.pressureGrad_, nullptr, momentumTp_(0));
        solver_.solveMomentumComponent_(1, uStar, velocityOld, solver_.pressureGrad_, nullptr, momentumTp_(1));
    } else {
        solver_.solveMomentumComponent_(0, uStar, velocityOld, solver_.pressureGrad_, nullptr, momentumTp_(0));
        solver_.solveMomentumComponent_(1, uStar, velocityOld, solver_.pressureGrad_, nullptr, momentumTp_(1));
        solver_.solveMomentumComponent_(2, uStar, velocityOld, solver_.pressureGrad_, nullptr, momentumTp_(2));
    }
}

template<std::size_t Dim>
TransientParams<Dim> TransientDriver<Dim>::momentumTp_(std::size_t d) const {
    TransientParams<Dim> tp;
    tp.hasTime = true;
    tp.dt = dt_;
    tp.dtPrev = dtPrev_;
    tp.timeScheme = solver_.config_.transient.timeScheme;
    tp.oldTime = &velocityN_[d];
    // dtPrev_ == 0 forces Euler (also after a fresh-field restart).
    if (solver_.timeStep_ > 1 && dtPrev_ > 0.0 && solver_.hasVelocityHistory_)
        tp.oldTimePrev = &velocityNM1_[d];
    if (solver_.timeStep_ == 1 && tp.timeScheme == TimeScheme::BDF2) tp.timeScheme = TimeScheme::Euler;
    if (!solver_.hasVelocityHistory_ && tp.timeScheme == TimeScheme::BDF2) tp.timeScheme = TimeScheme::Euler;
    return tp;
}

template<std::size_t Dim>
void TransientDriver<Dim>::performPISOPredictor_() {
    for (std::size_t d = 0; d < Dim; ++d)
        std::copy((solver_.boundVelocity())[d].values().begin(),
                  (solver_.boundVelocity())[d].values().end(),
                  solver_.velocityOld_[d].values().begin());
    solveMomentumTransient_(solver_.uStar_, solver_.velocityOld_);

    // Classic PISO: seed u* and build the provisional face flux once; later
    // correctors consume the pressure-corrected face flux, not a re-solved
    // momentum (no defect-correction reconstruction of u*).
    solver_.boundVelocity() = solver_.uStar_;
    solver_.useProvisionalFlux_ = true;
    solver_.computeProvisionalFaceFlux_(&solver_.uStar_);
    solver_.capturePredictedContinuity_();
}

template<std::size_t Dim>
void TransientDriver<Dim>::performPISOCorrector_() {
    // One classic pressure corrector: solve p', correct face flux + velocity +
    // pressure; the corrected face flux feeds the next corrector.
    solver_.applyPressureCorrection_(solver_.uStar_, /*alphaP=*/1.0,
                                     /*applyLimiter=*/false, &solver_.faceVolFlux_);
    solver_.uStar_ = solver_.boundVelocity();  // u^{k-1} for the next corrector
}


template<std::size_t Dim>
void TransientDriver<Dim>::saveTransientCheckpoint_(int step, double time) {
    // Save full transient state so restart resumes mid-run.
    TransientBlock<Dim> tb;
    tb.time = time;
    tb.dt = dt_;
    tb.dtPrev = dtPrev_;
    tb.step = static_cast<std::size_t>(step);
    tb.velocityN = &velocityN_;
    tb.velocityNM1 = &velocityNM1_;
    tb.kN = solver_.turbulence_ ? &kN_ : nullptr;
    tb.kNM1 = solver_.turbulence_ ? &kNM1_ : nullptr;
    tb.omegaN = solver_.turbulence_ ? &omegaN_ : nullptr;
    tb.omegaNM1 = solver_.turbulence_ ? &omegaNM1_ : nullptr;
    tb.temperatureN = solver_.energy_ ? &temperatureN_ : nullptr;
    tb.temperatureNM1 = solver_.energy_ ? &temperatureNM1_ : nullptr;
    tb.pvdEntries = pvdEntries_;
    solver_.saveCheckpoint_(static_cast<std::size_t>(step), &tb);
}

template<std::size_t Dim>
double TransientDriver<Dim>::computeAdaptiveDt_() const {
    // Use hydraulic cell size 2V/sum(A_f); geometric mean overestimates CFL on skewed cells.
    const CFDSolver<Dim>& s = solver_;
    const std::size_t n = s.mesh_.nCells();
    const std::size_t nF = s.mesh_.nFaces();

    std::vector<double> areaSum(n, 0.0);
    for (std::size_t f = 0; f < nF; ++f) {
        const double a = s.mesh_.faceArea(f);
        if (!(a > 0.0)) continue;
        areaSum[s.mesh_.owner(f)] += a;
        const std::size_t nb = s.mesh_.neighbor(f);
        if (nb != std::size_t(-1)) areaSum[nb] += a;
    }

    double minDx = std::numeric_limits<double>::max();
    double sumDx = 0.0;
    std::size_t count = 0;
    double maxVel = 0.0;
    for (std::size_t i = 0; i < n; ++i) {
        if (s.mesh_.isBoundary(i)) continue;
        double dx = (areaSum[i] > 0.0)
            ? 2.0 * s.mesh_.cellVolume(i) / areaSum[i]
            : ((Dim == 2) ? std::sqrt(s.mesh_.cellVolume(i)) : std::cbrt(s.mesh_.cellVolume(i)));
        if (dx < minDx) minDx = dx;
        sumDx += dx;
        ++count;
        double vel2 = 0.0;
        for (std::size_t d = 0; d < Dim; ++d) vel2 += (s.boundVelocity())[d][i] * (s.boundVelocity())[d][i];
        double vm = std::sqrt(vel2);
        if (vm > maxVel) maxVel = vm;
    }
    if (count == 0) return std::min(s.config_.transient.maxDt, std::max(s.config_.transient.dt, s.config_.transient.minDt));
    double avgDx = sumDx / static_cast<double>(count);
    double charDx = 0.7 * avgDx + 0.3 * minDx;
    if (charDx <= 1e-12) charDx = minDx;
    if (maxVel < 1e-12) return std::min(s.config_.transient.maxDt, std::max(s.config_.transient.dt, s.config_.transient.minDt));
    double velRef = std::max(maxVel, s.maxInletSpeed_);
    if (velRef < 1e-12) velRef = maxVel;
    double dtCFL = s.config_.transient.cfl * charDx / velRef;
    dtCFL = std::max(s.config_.transient.minDt, std::min(dtCFL, s.config_.transient.maxDt));

    double maxNut = 0.0;
    if (s.turbulence_) {
        const auto& nut = s.turbulence_->nut();
        for (std::size_t i = 0; i < n; ++i) maxNut = std::max(maxNut, nut[i]);
    }
    // Large nut can destabilize k/omega even at small flow CFL.
    if (s.turbulence_) {
        const double nuEff = s.nu_ + std::max(maxNut, 0.0);
        if (nuEff > 1e-30) {
            const double dtDiff = s.config_.transient.cfl * charDx * charDx / (2.0 * nuEff);
            dtCFL = std::min(dtCFL, dtDiff);
            dtCFL = std::max(s.config_.transient.minDt,
                             std::min(dtCFL, s.config_.transient.maxDt));
        }
    }
    // Same diffusion cap for temperature: alpha_eff = alpha + nut/Pr_t.
    if (s.energy_) {
        const double alphaEff = s.energy_->alphaThermal() + std::max(maxNut, 0.0) / s.energy_->prt();
        if (alphaEff > 1e-30) {
            const double dtDiff = s.config_.transient.cfl * charDx * charDx / (2.0 * alphaEff);
            dtCFL = std::min(dtCFL, dtDiff);
            dtCFL = std::max(s.config_.transient.minDt,
                             std::min(dtCFL, s.config_.transient.maxDt));
        }
    }
    return dtCFL;
}

template<std::size_t Dim>
void TransientDriver<Dim>::run(VectorField<Dim>& velocity, Field<Dim>& pressure) {
    CFDSolver<Dim>& s = solver_;
    s.initializeSolve_(velocity, pressure);

    s.applyStoppingPolicy_();

    bool haveHistory = false;
    // Gated so a queued RestartState isn't clobbered by the fresh-run reset.
    if (!s.hasRestoredTransientState_) {
        time_ = 0.0;
        velocityN_ = velocity;
        velocityNM1_ = velocity;
        dtPrev_ = 0.0;
    }
    pvdEntries_.clear();
    if (s.restarting_) {
        TransientBlock<Dim> tb;
        tb.velocityN = &velocityN_;
        tb.velocityNM1 = &velocityNM1_;
        tb.kN = s.turbulence_ ? &kN_ : nullptr;
        tb.kNM1 = s.turbulence_ ? &kNM1_ : nullptr;
        tb.omegaN = s.turbulence_ ? &omegaN_ : nullptr;
        tb.omegaNM1 = s.turbulence_ ? &omegaNM1_ : nullptr;
        tb.temperatureN = s.energy_ ? &temperatureN_ : nullptr;
        tb.temperatureNM1 = s.energy_ ? &temperatureNM1_ : nullptr;
        if (Checkpoint::load(s.config_.checkpoint.restartFrom, s.mesh_,
                             s.startIteration_, s.lastContResid_, s.lastMomResid_,
                             velocity, pressure,
                             s.turbulence_ ? &s.turbulence_->k() : nullptr,
                             s.turbulence_ ? &s.turbulence_->omega() : nullptr,
                             s.turbulence_ ? &s.turbulence_->nut() : nullptr,
                             s.energy_ ? &s.energy_->temperature() : nullptr,
                             &tb)) {
            haveHistory = true;
            time_ = tb.time;
            s.timeStep_ = static_cast<int>(tb.step); step_ = static_cast<int>(tb.step);
            dt_ = (tb.dt > 0.0) ? tb.dt : s.config_.transient.dt;
            dtPrev_ = tb.dtPrev;
            pvdEntries_ = std::move(tb.pvdEntries);
            if (s.turbulence_) s.turbulence_->clampFields();
            if (s.energy_) s.energy_->clampFields();
            std::cout << "  [transient restart] resuming at t=" << time_
                      << " step=" << s.timeStep_ << " dt=" << dt_
                      << " dtPrev=" << dtPrev_ << "\n";
        } else {
            std::cerr << "  [transient] checkpoint had no transient state"
                      << " - restarting from t=0\n";
        }
    }

    if (s.hasRestoredTransientState_) {
        haveHistory = true;
        velocityN_ = velocity;
        if (velocityNM1_[0].size() == 0) velocityNM1_ = velocity;
        if (s.turbulence_) {
            kN_ = s.turbulence_->k();
            omegaN_ = s.turbulence_->omega();
            if (kNM1_.size() == 0) kNM1_ = kN_;
            if (omegaNM1_.size() == 0) omegaNM1_ = omegaN_;
        }
        if (s.energy_) {
            temperatureN_ = s.energy_->temperature();
            if (temperatureNM1_.size() == 0) temperatureNM1_ = temperatureN_;
        }
    }

    time_ = haveHistory ? time_ : 0.0;
    s.timeStep_ = haveHistory ? s.timeStep_ : 0;
    if (!haveHistory) {
        dtPrev_ = 0.0;
        dt_ = s.config_.transient.dt;
        if (dt_ <= 0) dt_ = 1e-3;
        velocityN_ = velocity;
        velocityNM1_ = velocity;
        pvdEntries_.clear();
    }

    dt_ = std::max(s.config_.transient.minDt, std::min(dt_, s.config_.transient.maxDt));
    dtPrev_ = std::max(s.config_.transient.minDt,
                       std::min(dtPrev_, s.config_.transient.maxDt));
    pvdBaseName_ = s.config_.transient.pvdFile;
    if (pvdBaseName_.empty()) pvdBaseName_ = "transient";
    if (pvdBaseName_.size() > 4 && pvdBaseName_.substr(pvdBaseName_.size()-4) == ".pvd") {
        pvdBaseName_ = pvdBaseName_.substr(0, pvdBaseName_.size()-4);
    }
    if (s.turbulence_) {
        // On restart kN_/kNM1_ were restored from the checkpoint; only seed
        // them from the (also restored) field on a fresh run.
        if (!haveHistory) {
            kN_ = s.turbulence_->k();
            omegaN_ = s.turbulence_->omega();
            kNM1_ = kN_;
            omegaNM1_ = omegaN_;
        }
    } else {
        kN_ = Field<Dim>(s.mesh_, 0.0);
        omegaN_ = Field<Dim>(s.mesh_, 0.0);
        kNM1_ = Field<Dim>(s.mesh_, 0.0);
        omegaNM1_ = Field<Dim>(s.mesh_, 0.0);
    }
    if (s.energy_) {
        // On restart temperatureN_/NM1_ were restored from the checkpoint;
        // seed by size so a checkpoint written without energy history
        // (empty fields) cannot feed out-of-bounds reads to the first step.
        if (!haveHistory || temperatureN_.size() != s.mesh_.nCells() ||
            temperatureNM1_.size() != s.mesh_.nCells()) {
            temperatureN_ = s.energy_->temperature();
            temperatureNM1_ = temperatureN_;
        }
    } else {
        temperatureN_ = Field<Dim>(s.mesh_, 0.0);
        temperatureNM1_ = Field<Dim>(s.mesh_, 0.0);
    }
    int nSteps = 1;
    if (s.config_.stoppingPolicy.transientPolicy.tEnd > 0 && dt_ > 0) {
        nSteps = static_cast<int>(std::ceil(s.config_.stoppingPolicy.transientPolicy.tEnd / dt_));
        if (nSteps < 1) nSteps = 1;
    }
    {
        std::string solverName = solverTypeToString(s.config_.solverType);
        std::cout << "Transient " << solverName << ": dt=" << dt_ << " tEnd="
                  << s.config_.stoppingPolicy.transientPolicy.tEnd
                  << " scheme=" << (s.config_.transient.timeScheme==TimeScheme::BDF2?"BDF2":"Euler")
                  << " adaptive=" << (s.config_.transient.adaptiveCfl?"yes":"no")
                  << " nCorr=" << std::max(1, s.config_.transient.pressureCorrectors)
                  << (s.config_.simplec ? " SIMPLEC" : "") << "\n";
    }
    double tEnd = s.config_.stoppingPolicy.transientPolicy.tEnd;
    int step = s.timeStep_; step_ = step;
    const int firstStep = step;
    const std::size_t stepBudget = s.config_.stoppingPolicy.transientPolicy.maxTimeSteps;
    if (!haveHistory) time_ = 0.0;
    while (time_ < s.config_.stoppingPolicy.transientPolicy.tEnd - 1e-12) {
        if (s.aborted_) break;
        // State here always describes the last completed step (valid restart point).
        if (!s.waitIfPaused()) break;

        if (s.config_.transient.adaptiveCfl && step > 0) {
            double newDt = computeAdaptiveDt_();
            // Limit dt change to 50%/step for stability.
            newDt = std::max(0.5*dt_, std::min(newDt, 1.5*dt_));
            dt_ = newDt;
        }
        // Final-step truncation must follow the dt limiter and precede minDt clamp.
        if (time_ + dt_ > tEnd) dt_ = tEnd - time_;
        if (dt_ < s.config_.transient.minDt) dt_ = std::min(s.config_.transient.minDt, tEnd - time_);
        time_ += dt_;
        ++step;
        s.timeStep_ = step; step_ = step;

        // Classic PISO: momentum once per step + nCorr pressure correctors; no outer loop.
        const int nCorr = std::max(1, s.config_.transient.pressureCorrectors);
        performPISOPredictor_();
        for (int corr = 0; corr < nCorr; ++corr) {
            performPISOCorrector_();
        }
        s.updateResiduals_();
        s.lastIterations_ = step * nCorr + nCorr;  // pressure solves so far
        // Cancel is honoured only at the step boundary, so this step finishes.
        if (s.checkConvergence_(static_cast<std::size_t>(step), false, false)) break;
        if (s.turbulence_ && s.config_.transient.enabled && dt_ > 0) {
            TimeScheme ts = s.config_.transient.timeScheme;
            if (s.timeStep_ == 1 && ts == TimeScheme::BDF2) ts = TimeScheme::Euler;
            const Field<Dim>* kPrevPrev =
                (s.timeStep_ > 1 && dtPrev_ > 0.0) ? &kNM1_ : nullptr;
            const Field<Dim>* oPrevPrev =
                (s.timeStep_ > 1 && dtPrev_ > 0.0) ? &omegaNM1_ : nullptr;
            Field<Dim> dummyNut = s.turbulence_->nut();
            s.turbulence_->solveIterationTransient(velocity, s.config_.convectionScheme, dt_, dtPrev_, ts,
                                                   kN_, omegaN_, kPrevPrev, oPrevPrev);
            s.relaxNut_(dummyNut);
        }
        if (s.energy_ && s.config_.transient.enabled && dt_ > 0) {
            TimeScheme ts = s.config_.transient.timeScheme;
            if (s.timeStep_ == 1 && ts == TimeScheme::BDF2) ts = TimeScheme::Euler;
            const Field<Dim>* tPrevPrev =
                (s.timeStep_ > 1 && dtPrev_ > 0.0) ? &temperatureNM1_ : nullptr;
            s.energy_->solveIterationTransient(velocity, s.config_.convectionScheme, dt_, dtPrev_, ts,
                                               temperatureN_, tPrevPrev,
                                               s.turbulence_ ? &s.turbulence_->nut() : nullptr);
        }
        // Roll history forward even on cancel: counters already advanced past this step.
        velocityNM1_ = velocityN_;
        s.hasVelocityHistory_ = true;
        velocityN_ = velocity;
        dtPrev_ = dt_;
        if (s.turbulence_) {
            kNM1_ = kN_;
            omegaNM1_ = omegaN_;
            kN_ = s.turbulence_->k();
            omegaN_ = s.turbulence_->omega();
        }
        if (s.energy_) {
            temperatureNM1_ = temperatureN_;
            temperatureN_ = s.energy_->temperature();
        }
        solver_.printIterationRow_(true, step, time_, dt_);
        if (s.config_.iterationCallback) {
            s.config_.iterationCallback(step, s.lastContResid_, s.lastMomResid_);
        }
        saveTransientCheckpoint_(step, time_);
        if (s.config_.renderCallback) {
            s.config_.renderCallback(step, time_, velocity, pressure);
        } else if (s.config_.transientCallback) {
            s.config_.transientCallback(step, time_, velocity, pressure);
        }
        if (step >= 1000000) break; // safety
        if (stepBudget > 0 &&
            static_cast<std::size_t>(step - firstStep) >= stepBudget) break;
        if (!s.config_.transient.adaptiveCfl && step >= nSteps) break;
    }
    s.hasRestoredTransientState_ = false;
    if (s.aborted_) {
        s.status_ = CFDSolver<Dim>::Status::Aborted;
    } else if (s.cancelFlag()->load(std::memory_order_acquire)) {
        s.status_ = CFDSolver<Dim>::Status::Cancelled;
    } else if (time_ >= tEnd - 1e-12) {
        s.status_ = CFDSolver<Dim>::Status::Completed;
    } else {
        s.status_ = CFDSolver<Dim>::Status::NotConverged;
    }
    std::cout << "Transient solve " << s.statusText()
              << ": steps=" << step << " time=" << time_ << " dt=" << dt_ << "\n";
    s.linearSolverDispatcher_.printStats();
    if (s.config_.pressureSolverStats) s.printPressureSolverStats_();
    s.printFinalStats_(/*isTransient=*/true);
}

template class TransientDriver<2>;
template class TransientDriver<3>;

} // namespace fvm
