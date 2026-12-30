#include "fvm/CFDSolver.h"
#include "fvm/Buoyancy.h"
#include "fvm/EnergyModel.h"
#include "fvm/FacePressureCorrection.h"
#include "fvm/SSTConstants.h"

namespace fvm {

template<std::size_t Dim>
CFDSolver<Dim>::CFDSolver(const Mesh<Dim>& mesh, double rho, double nu, const Config& config)
    : mesh_(mesh),
      rho_(rho),
      nu_(nu),
      config_(config),
      momentum_(mesh, rho, nu),
      pressureCorrection_(mesh),
      pPrime_(mesh, 0.0),
      momDiag_(mesh, 0.0),
      uStar_(mesh, 0.0),
      bc_(mesh),
      linearSolverDispatcher_(mesh, [&]{
          typename fvm::LinearSolverDispatcher<Dim>::Config c;
          c.amgCycles = config_.momentumAmgCycles;
          c.amgAsSolver = config_.momentumAmgAsSolver;
          c.amgMaxResidual = config_.momentumAmgMaxResidual;
          c.solverStats = config_.momentumSolverStats;
          c.amgConfig = config_.momentumAmg;
          return c;
      }()) {}

template<std::size_t Dim>
CFDSolver<Dim>::~CFDSolver() = default;

template<std::size_t Dim>
void CFDSolver<Dim>::applyStoppingPolicy_() {
    auto resolved = cfd::resolveStoppingPolicy(
        config_.stopping, Dim == 3, config_.turbulence, config_.transient.enabled,
        config_.energy);
    if (resolved) {
        config_.stoppingPolicy = *resolved;
    } else {
        // Invalid policy -> zero iteration limit to refuse the run.
        config_.stoppingPolicy = cfd::ResolvedStoppingPolicy{};
    }
}

template<std::size_t Dim>
bool CFDSolver<Dim>::isPiso_() const {
    return config_.solverType == SolverType::PISO;
}

template<std::size_t Dim>
void CFDSolver<Dim>::applyPressureSolverConfig_() {
    typename PressureCorrection<Dim>::Config pcCfg;
    pcCfg.useAMGPreconditioner = config_.pressureUseAMGPreconditioner;
    pcCfg.pressureAmg = config_.pressureAmg;
    // CaseSettings 0 means auto; PressureCorrection 0 means pin cell 0.
    pcCfg.pressureRefCell = config_.pressureRefCell == 0 ? SIZE_MAX : config_.pressureRefCell;
    pressureCorrection_.setConfig(pcCfg);
    pressureCorrection_.setPressureGradient(pressureGradientCalc_.get());
}

template<std::size_t Dim>
void CFDSolver<Dim>::bindVelocity(VectorField<Dim>& velocity) {
    velocity_.emplace(std::ref(velocity));
}

template<std::size_t Dim>
void CFDSolver<Dim>::bindPressure(Field<Dim>& pressure) {
    pressure_.emplace(std::ref(pressure));
}

template<std::size_t Dim>
VectorField<Dim>& CFDSolver<Dim>::boundVelocity() {
    return velocity_->get();
}

template<std::size_t Dim>
const VectorField<Dim>& CFDSolver<Dim>::boundVelocity() const {
    return velocity_->get();
}

template<std::size_t Dim>
Field<Dim>& CFDSolver<Dim>::boundPressure() {
    return pressure_->get();
}

template<std::size_t Dim>
const Field<Dim>& CFDSolver<Dim>::boundPressure() const {
    return pressure_->get();
}

template<std::size_t Dim>
void CFDSolver<Dim>::initializeSolve_(VectorField<Dim>& velocity, Field<Dim>& pressure) {
    bindVelocity(velocity);
    bindPressure(pressure);
    faceVolFlux_.assign(mesh_.nFaces(), 0.0);
    useProvisionalFlux_ = false;

    lastIterations_ = 0;
    lastContResid_ = 0.0;
    lastContResidRaw_ = 0.0;
    lastContResidPost_ = 0.0;
    predictedContinuity_ = 0.0;
    contResidRef_ = 0.0;
    contResidRefSamples_ = 0;
    momResidRaw_.fill(0.0);
    momResidRef_.fill(0.0);
    momResidRefSamples_ = 0;
    lastMomResid_ = 0.0;
    lastMomResidU_ = 0.0;
    lastMomResidV_ = 0.0;
    lastMomResidW_ = 0.0;
    lastKResid_ = 0.0;
    lastOmegaResid_ = 0.0;
    kResidRef_ = 0.0;
    omegaResidRef_ = 0.0;
    turbResidRefSamples_ = 0;
    aborted_ = false;
    failure_ = Failure::None;
    const double alphaP = isPiso_() ? 1.0 : config_.alphaP;
    headerCounter_ = 0;
    // Reset every run; a stale flag re-reads a checkpoint for the wrong run.
    restarting_ = false;

    updateMaxInletSpeed_();

    divBuffer_ = Field<Dim>(mesh_, 0.0);

    for (std::size_t d = 0; d < Dim; ++d) {
        dpdx_[d] = Field<Dim>(mesh_, 0.0);
    }

    gradientCalc_ = std::make_unique<Gradient<Dim>>(mesh_);
    gradientCalc_->setScheme(config_.gradientScheme);
    gradientCalc_->setLimitGradients(true);
    gradientCalc_->setLimiter(fvm::SlopeLimiterConfig{
        static_cast<fvm::LimiterKind>(config_.limiterKind),
        static_cast<fvm::LimiterAggregation>(config_.limiterAggregation),
        static_cast<fvm::LimiterSpan>(config_.limiterSpan),
        config_.limiterK,
        config_.cubicTransition});
    for (auto& g : pressureGrad_) g = Field<Dim>(mesh_, 0.0);


    if (config_.turbulence) {
        typename SSTModel<Dim>::Config sstCfg;
        sstCfg.kInf       = config_.kInf;
        sstCfg.omegaInf   = config_.omegaInf;
        sstCfg.alphaK     = config_.alphaK;
        sstCfg.alphaOmega = config_.alphaOmega;
        sstCfg.wallFunction = false; // explicit treatment below wins
        sstCfg.wallTreatment = SSTModel<Dim>::Config::wallTreatmentFromInt(config_.resolvedWallTreatment());
        sstCfg.turbulenceAmgConfig = config_.turbulenceAmg;
        sstCfg.turbulenceAmgCycles = config_.turbulenceAmgCycles;
        sstCfg.turbulenceAmgMaxResidual = config_.turbulenceAmgMaxResidual;
        sstCfg.limiter = fvm::SlopeLimiterConfig{
            static_cast<fvm::LimiterKind>(config_.limiterKind),
            static_cast<fvm::LimiterAggregation>(config_.limiterAggregation),
            static_cast<fvm::LimiterSpan>(config_.limiterSpan),
            config_.limiterK,
            config_.cubicTransition};
        if (!turbulence_) {
            turbulence_ = std::make_unique<SSTModel<Dim>>(mesh_, sstCfg);
        } else {
            // Reuse the instance so cached turbulence() pointers stay valid.
            turbulence_->setConfig(sstCfg);
        }
        turbulence_->initialize(nu_ * rho_, rho_, maxInletSpeed_);
        turbulence_->setBoundaryConditions(bcDiscretization().faceBCs());
        for (const auto& it : config_.inletTurbulence) {
            if (!it.faces.empty()) {
                turbulence_->setInletTurbulence(it.faces, it.k, it.omega);
                continue;
            }
            auto git = mesh_.boundaryGroups().find(it.patch);
            if (git == mesh_.boundaryGroups().end()) {
                std::cerr << "  [turbulence] WARNING: inlet patch '" << it.patch
                          << "' not found; k/omega inlet values not applied\n";
                continue;
            }
            turbulence_->setInletTurbulence(git->second, it.k, it.omega);
        }
    }

    if (energy_) {
        energy_->setBoundaryConditions(bcDiscretization().faceBCs());
    }

    // Must follow turbulence construction or restart drops k/omega/nut.
    if (!config_.checkpoint.restartFrom.empty()) {
        std::size_t savedIter = 0;
        double savedCont = 0.0, savedMom = 0.0;

        Field<Dim>* kPtr = nullptr;
        Field<Dim>* omegaPtr = nullptr;
        Field<Dim>* nutPtr = nullptr;
        if (turbulence_) {
            kPtr = &turbulence_->k();
            omegaPtr = &turbulence_->omega();
            nutPtr = &turbulence_->nut();
        }

        Field<Dim>* temperaturePtr = energy_ ? &energy_->temperature() : nullptr;
        if (Checkpoint::load(config_.checkpoint.restartFrom, mesh_,
                             savedIter, savedCont, savedMom,
                             velocity, pressure,
                             kPtr, omegaPtr, nutPtr, temperaturePtr)) {
            startIteration_ = savedIter;
            restarting_ = true;
            lastContResid_ = std::numeric_limits<double>::max();
            lastMomResid_ = std::numeric_limits<double>::max();
            hasPendingResidScale_ = true;
            pendingCont_ = savedCont;
            pendingMom_.fill(savedMom);
            if (turbulence_) turbulence_->clampFields();
            if (energy_) energy_->clampFields();
            std::cout << "  [checkpoint] loaded from " << config_.checkpoint.restartFrom
                      << " at iteration " << savedIter << "\n";
        } else {
            std::cerr << "  [checkpoint] WARNING: failed to load " << config_.checkpoint.restartFrom
                      << ", starting from scratch\n";
            startIteration_ = 0;
        }
    } else {
        startIteration_ = 0;
    }

    if (restartState_) {
        const RestartState& rs = *restartState_;
        const std::size_t n = mesh_.nCells();
        if (rs.hasSteady) {
            startIteration_ = static_cast<std::size_t>(std::max(0, rs.steadyIteration));
            lastContResid_ = rs.steadyCont;
            lastMomResid_ = rs.steadyMom;
        }
        if (rs.hasResidRefs) {
            contResidRef_ = rs.contResidRef;
            for (std::size_t d = 0; d < std::min<std::size_t>(Dim, 3); ++d)
                momResidRef_[d] = rs.momResidRef[d];
            kResidRef_ = rs.kResidRef;
            omegaResidRef_ = rs.omegaResidRef;
            energyResidRef_ = rs.energyResidRef;
            contResidRefSamples_ = rs.contRefSamples;
            momResidRefSamples_ = rs.momRefSamples;
            turbResidRefSamples_ = rs.turbRefSamples;
            energyResidRefSamples_ = rs.energyRefSamples;
        } else if (rs.hasLastResid) {
            hasPendingResidScale_ = true;
            pendingCont_ = rs.lastCont;
            if constexpr (Dim >= 1) pendingMom_[0] = rs.lastMomU;
            if constexpr (Dim >= 2) pendingMom_[1] = rs.lastMomV;
            if constexpr (Dim >= 3) pendingMom_[2] = rs.lastMomW;
            pendingK_ = rs.lastK;
            pendingOmega_ = rs.lastOmega;
            pendingEnergy_ = rs.lastEnergy;
        } else if (rs.hasSteady && rs.steadyCont > 0.0) {
            // Fallback: only the max-momentum scaled value was carried.
            hasPendingResidScale_ = true;
            pendingCont_ = rs.steadyCont;
            pendingMom_.fill(rs.steadyMom);
        }
        if (rs.hasVelocity) {
            for (std::size_t d = 0; d < Dim; ++d) {
                const std::size_t m = std::min(n, rs.velocity[d].size());
                for (std::size_t i = 0; i < m; ++i) velocity[d][i] = rs.velocity[d][i];
            }
            const std::size_t mp = std::min(n, rs.pressure.size());
            for (std::size_t i = 0; i < mp; ++i) pressure[i] = rs.pressure[i];
        }
        if (turbulence_ && rs.hasTurbulence) {
            const std::size_t mk = std::min(n, rs.k.size());
            const std::size_t mo = std::min(n, rs.omega.size());
            for (std::size_t i = 0; i < mk; ++i) turbulence_->k()[i] = rs.k[i];
            for (std::size_t i = 0; i < mo; ++i) turbulence_->omega()[i] = rs.omega[i];
            // Clamp restored fields so nut agrees with k/omega before the first solve.
            turbulence_->clampFields();
        }
        if (energy_ && rs.hasTemperature) {
            const std::size_t mt = std::min(n, rs.temperature.size());
            for (std::size_t i = 0; i < mt; ++i) energy_->temperature()[i] = rs.temperature[i];
            energy_->clampFields();
        }
        if (rs.hasTransient) {
            transientDriver_->time_ = rs.time;
            transientDriver_->dt_ = rs.dt;
            transientDriver_->dtPrev_ = rs.dtPrev;
            timeStep_ = rs.step;
            hasRestoredTransientState_ = true;
        }
        if (rs.hasVelocityHistory) {
            transientDriver_->velocityNM1_ = VectorField<Dim>(mesh_, 0.0);
            for (std::size_t d = 0; d < Dim; ++d) {
                const std::size_t m = std::min(n, rs.velocityNM1[d].size());
                for (std::size_t i = 0; i < m; ++i) transientDriver_->velocityNM1_[d][i] = rs.velocityNM1[d][i];
            }
            hasVelocityHistory_ = true;
        }
        if (rs.hasTurbulenceHistory) {
            transientDriver_->kNM1_ = Field<Dim>(mesh_, 0.0);
            transientDriver_->omegaNM1_ = Field<Dim>(mesh_, 0.0);
            const std::size_t mk = std::min(n, rs.kNM1.size());
            const std::size_t mo = std::min(n, rs.omegaNM1.size());
            for (std::size_t i = 0; i < mk; ++i) transientDriver_->kNM1_[i] = rs.kNM1[i];
            for (std::size_t i = 0; i < mo; ++i) transientDriver_->omegaNM1_[i] = rs.omegaNM1[i];
        }
        if (rs.hasTemperatureHistory) {
            transientDriver_->temperatureNM1_ = Field<Dim>(mesh_, 0.0);
            const std::size_t mt = std::min(n, rs.temperatureNM1.size());
            for (std::size_t i = 0; i < mt; ++i) transientDriver_->temperatureNM1_[i] = rs.temperatureNM1[i];
        }
        restartState_.reset();
    } else {
        // Reset fresh-run state; otherwise a second solve() inherits old BDF2 history.
        timeStep_ = 0;
        hasRestoredTransientState_ = false;
        hasVelocityHistory_ = false;
    }

    velocityOld_ = VectorField<Dim>(mesh_, 0.0);
    nutOld_ = Field<Dim>(mesh_, 0.0);
    residualHistory_.clear();
    steadyTotalSeconds_ = 0.0;
    steadyMomentumSeconds_ = 0.0;
    steadyMomentumAssemblySeconds_ = 0.0;
    steadyPredictedContinuitySeconds_ = 0.0;
    steadyPressureSeconds_ = 0.0;
    steadyResidualSeconds_ = 0.0;
    steadyTurbulenceSeconds_ = 0.0;
    divergenceCount_ = 0;
    pPrimeLimiterHits_ = 0;
}

template<std::size_t Dim>
double CFDSolver<Dim>::momentumResidual_(std::size_t d) const {
    if (d >= Dim) return 0.0;
    // Use per-direction snapshots; momA_/momB_ hold only the last component.
    const SparseMatrix& A = momAsnap_[d];
    const Eigen::VectorXd& b = momBsnap_[d];
    const Eigen::Index n = A.rows();
    if (n <= 0 || A.cols() != n || b.size() != n) return 0.0;
    const auto& u = (boundVelocity()[d]).values();
    if (static_cast<Eigen::Index>(u.size()) != n) return 0.0;

    Eigen::Map<const Eigen::VectorXd> uvec(u.data(), n);
    Eigen::VectorXd r = A * uvec - b;
    if (b.norm() < 1e-30) return 0.0;
    double num = r.cwiseAbs().sum();
    double den = b.cwiseAbs().sum();
    return den > 1e-30 ? num / den : num;
}

template<std::size_t Dim>
void CFDSolver<Dim>::computeProvisionalFaceFlux_(const VectorField<Dim>* velocity) {
    const VectorField<Dim>& u = velocity ? *velocity : boundVelocity();
    const auto& bc = bcDiscretization();
    const std::size_t nF = mesh_.nFaces();
    if (faceVolFlux_.size() != nF) faceVolFlux_.assign(nF, 0.0);
    // Skip Rhie-Chow until the mask is populated by the first solve.
    const bool rhieChowActive = pressureCorrection_.pressureMask().size() == mesh_.nCells();
    for (std::size_t f = 0; f < nF; ++f) {
        const std::size_t P = mesh_.owner(f);
        const std::size_t N = mesh_.neighbor(f);
        const double* fn = mesh_.faceNormalPtr(f);
        const double area = mesh_.faceArea(f);
        if (N != kNoNeighbor) {
            const double w = mesh_.faceWeight(f);
            double un = dotNormal(
                interpolateFaceVelocity(u, P, N, w,
                                        &bc.dirichletMask(), &bc.dirichletVals()), fn);
            if (rhieChowActive) {
                un += rhieChowCorrection<Dim>(mesh_, f, dCoeff_, boundPressure(),
                                              pressureGrad_, pressureCorrection_.pressureMask());
            }
            faceVolFlux_[f] = un * area;
        } else {
            const bool hasFaceEntry = f < bc.faceBCs().size();
            double un = 0.0;
            if (hasFaceEntry) {
                un = boundaryFaceState<Dim>(u, P, fn,
                                            bc.faceBCs()[f]).normalVelocity;
            } else {
                for (std::size_t d = 0; d < Dim; ++d) {
                    double uFace = u[d][P];
                    prescribedValue(bc.dirichletMask(), bc.dirichletVals(), d, P, uFace);
                    un += uFace * fn[d];
                }
            }
            faceVolFlux_[f] = un * area;
        }
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::computeFaceBasedPressureGradient_(
    const Field<Dim>& p, std::array<Field<Dim>, Dim>& grad) const {
    const auto& bc = bcDiscretization();
    const double* vol = mesh_.cellVolumePtr();
    const std::size_t* ownerPtr = mesh_.ownerPtr();
    const std::size_t* neighborPtr = mesh_.neighborPtr();
    const double* pPtr = p.ptr();
    for (auto& g : grad) g.assign(0.0);
    for (std::size_t f = 0; f < mesh_.nFaces(); ++f) {
        const std::size_t P = ownerPtr[f];
        const std::size_t N = neighborPtr[f];
        const double* fn = mesh_.faceNormalPtr(f);
        const double area = mesh_.faceArea(f);
        double pFace;
        if (N == kNoNeighbor) {
            pFace = (bc.isPressureDirichletFace(f) && f < bc.faceBCs().size())
                        ? bc.faceBCs()[f].pressureValue : pPtr[P];
            for (std::size_t d = 0; d < Dim; ++d)
                grad[d][P] += area * fn[d] * pFace / vol[P];
            continue;
        }
        double dP = 0.0, dN = 0.0;
        for (std::size_t d = 0; d < Dim; ++d) {
            dP += dCoeff_[d][P] * fn[d] * fn[d];
            dN += dCoeff_[d][N] * fn[d] * fn[d];
        }
        const double w = (dP + dN > 0.0) ? dN / (dP + dN) : mesh_.faceWeight(f);
        pFace = (1.0 - w) * pPtr[P] + w * pPtr[N];
        for (std::size_t d = 0; d < Dim; ++d) {
            const double c = area * fn[d] * pFace;
            grad[d][P] += c / vol[P];
            grad[d][N] -= c / vol[N];
        }
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::correctFaceFluxWithPressure_(const std::vector<double>& faceFluxDelta) {
    for (std::size_t f = 0; f < mesh_.nFaces(); ++f)
        faceVolFlux_[f] += faceFluxDelta[f];
}

template<std::size_t Dim>
void CFDSolver<Dim>::capturePredictedContinuity_() {
    pressureCorrection_.refreshPressureGradient(boundPressure());
    ResidualResult r = computeResiduals(
        mesh_, uStar_, velocityOld_, diag_, divBuffer_,
        bcDiscretization().dirichletMask(), bcDiscretization().dirichletVals(),
        &bcDiscretization().faceBCs(),
        &dCoeff_,
        &boundPressure(),
        &pressureCorrection_.pressureGradient(),
        &pressureCorrection_.pressureMask(),
        useProvisionalFlux_ ? &faceVolFlux_ : nullptr,
        static_cast<const Field<Dim>*>(nullptr));
    predictedContinuity_ = r.continuity;
}

template<std::size_t Dim>
void CFDSolver<Dim>::updateResiduals_() {
    // Use p' and grad p' so the residual matches the operator the solver minimizes.
    ResidualResult resid = computeResiduals(mesh_, boundVelocity(), velocityOld_, diag_,
                                            divBuffer_, bcDiscretization().dirichletMask(), bcDiscretization().dirichletVals(),
                                            &bcDiscretization().faceBCs(),
                                            &dCoeff_, &pPrime_, &dpdx_, &pressureCorrection_.pressureMask(),
                                            useProvisionalFlux_ ? &faceVolFlux_ : nullptr,
                                            static_cast<const Field<Dim>*>(nullptr));
    lastContResidPost_ = resid.continuity;
    lastContResidRaw_ = predictedContinuity_;

    for (std::size_t d = 0; d < Dim; ++d) {
        momResidRaw_[d] = momentumResidual_(d);
    }
    
    const std::size_t window =
        std::max<std::size_t>(1, config_.residualNormalizationIterations);
    if (hasPendingResidScale_) {
        // Derive refs that reproduce the pre-restart scaled residuals, and
        // freeze sampling: ref = raw / targetScaled at this first sample.
        auto seedRef = [](double raw, double scaledTarget) {
            return (scaledTarget > 0.0 && std::isfinite(scaledTarget) && raw > 0.0)
                       ? raw / scaledTarget : 0.0;
        };
        if (contResidRef_ == 0.0) contResidRef_ = seedRef(lastContResidRaw_, pendingCont_);
        for (std::size_t d = 0; d < Dim; ++d)
            if (momResidRef_[d] == 0.0) momResidRef_[d] = seedRef(momResidRaw_[d], pendingMom_[d]);
        contResidRefSamples_ = std::max(contResidRefSamples_, window);
        momResidRefSamples_ = std::max(momResidRefSamples_, window);
    }
    ++contResidRefSamples_;
    if (contResidRefSamples_ <= window) {
        contResidRef_ = std::max(contResidRef_, lastContResidRaw_);
    }
    ++momResidRefSamples_;
    if (momResidRefSamples_ <= window) {
        for (std::size_t d = 0; d < Dim; ++d) {
            momResidRef_[d] = std::max(momResidRef_[d], momResidRaw_[d]);
        }
    }
    const auto scaled = [](double raw, double ref) {
        if (ref > 0.0) return std::isfinite(ref) ? raw / ref : raw;
        return 1.0;
    };
    if (config_.normalizeResiduals) {
        lastContResid_ = scaled(lastContResidRaw_, contResidRef_);
        lastMomResidU_ = scaled(momResidRaw_[0], momResidRef_[0]);
        lastMomResidV_ = (Dim >= 2) ? scaled(momResidRaw_[1], momResidRef_[1]) : 0.0;
        lastMomResidW_ = (Dim >= 3) ? scaled(momResidRaw_[2], momResidRef_[2]) : 0.0;
    } else {
        lastContResid_ = lastContResidRaw_;
        lastMomResidU_ = momResidRaw_[0];
        lastMomResidV_ = (Dim >= 2) ? momResidRaw_[1] : 0.0;
        lastMomResidW_ = (Dim >= 3) ? momResidRaw_[2] : 0.0;
    }
    if (std::getenv("CFDSOLVER_TRACE_RESID")) {
        std::cerr << "  [trace] contRaw=" << lastContResidRaw_
                  << " cont=" << lastContResid_
                  << " contPost=" << lastContResidPost_
                  << " momLin=" << momResidRaw_[0] << "\n";
    }

    lastMomResid_ = std::max(lastMomResidU_, lastMomResidV_);
    if constexpr (Dim == 3) {
        lastMomResid_ = std::max(lastMomResid_, lastMomResidW_);
    }
    lastMomChange_ = std::max(resid.momU, resid.momV);
    if constexpr (Dim == 3) lastMomChange_ = std::max(lastMomChange_, resid.momW);
    lastMomChangeU_ = resid.momU;
    lastMomChangeV_ = resid.momV;
    if constexpr (Dim == 3) lastMomChangeW_ = resid.momW;

    if (turbulence_) {
        const double rawK = turbulence_->finalKResid();
        const double rawO = turbulence_->finalOmegaResid();
        if (!std::isfinite(rawK) || !std::isfinite(rawO)) {
            fail_(Failure::NonFiniteTurbulence);
        }
        if (hasPendingResidScale_) {
            auto seedRef = [](double raw, double scaledTarget) {
                return (scaledTarget > 0.0 && std::isfinite(scaledTarget) && raw > 0.0)
                           ? raw / scaledTarget : 0.0;
            };
            if (kResidRef_ == 0.0) kResidRef_ = seedRef(rawK, pendingK_);
            if (omegaResidRef_ == 0.0) omegaResidRef_ = seedRef(rawO, pendingOmega_);
            turbResidRefSamples_ = std::max(turbResidRefSamples_, window);
        }
        ++turbResidRefSamples_;
        if (turbResidRefSamples_ <= window) {
            kResidRef_ = std::max(kResidRef_, rawK);
            omegaResidRef_ = std::max(omegaResidRef_, rawO);
        }
        if (config_.normalizeResiduals) {
            lastKResid_ = scaled(rawK, kResidRef_);
            lastOmegaResid_ = scaled(rawO, omegaResidRef_);
        } else {
            lastKResid_ = rawK;
            lastOmegaResid_ = rawO;
        }
    }

    if (energy_) {
        const double rawE = energy_->finalResid();
        if (!std::isfinite(rawE)) {
            fail_(Failure::NonFiniteEnergy);
        }
        if (hasPendingResidScale_) {
            auto seedRef = [](double raw, double scaledTarget) {
                return (scaledTarget > 0.0 && std::isfinite(scaledTarget) && raw > 0.0)
                           ? raw / scaledTarget : 0.0;
            };
            if (energyResidRef_ == 0.0) energyResidRef_ = seedRef(rawE, pendingEnergy_);
            energyResidRefSamples_ = std::max(energyResidRefSamples_, window);
        }
        ++energyResidRefSamples_;
        if (energyResidRefSamples_ <= window) {
            energyResidRef_ = std::max(energyResidRef_, rawE);
        }
        if (config_.normalizeResiduals) {
            lastEnergyResid_ = scaled(rawE, energyResidRef_);
        } else {
            lastEnergyResid_ = rawE;
        }
    }

    hasPendingResidScale_ = false;
    residualHistory_.push_back(lastContResid_);
    if (residualHistory_.size() > config_.residualHistoryWindow) {
        bool diverging = true;
        for (std::size_t h = 1; h < residualHistory_.size(); ++h) {
            if (residualHistory_[h] <= residualHistory_[h-1]) {
                diverging = false;
                 break;
             }
         }
         if (diverging) {
            ++divergenceCount_;
        } else {
            divergenceCount_ = 0;
        }
    residualHistory_.clear();
}
}

template<std::size_t Dim>
bool CFDSolver<Dim>::checkConvergence_(std::size_t iter, bool checkTolerance,
                                     bool checkCancel) {
    (void)iter; // kept for call-site symmetry; the failure carries no iteration
    // An in-iteration breakdown must end this iteration, not wait for another gate.
    if (aborted_) return true;
    if (std::isnan(lastContResid_) || std::isinf(lastContResid_)) {
        fail_(Failure::NonFiniteContinuity);
        return true;
    }
    if (divergenceCount_ >= divergenceAbortCount) {
        fail_(Failure::DivergingContinuity);
        return true;
    }
    if (checkCancel && cancelRequested_.load(std::memory_order_acquire)) {
        return true;
    }
        if (checkTolerance && config_.stoppingPolicy.steady.residualGateEnabled &&
            convergenceMonitor_) {
        std::optional<double> momW, kResid, omegaResid, energyResid;
        if constexpr (Dim == 3) momW = lastMomResidW_;
        if (turbulence_) {
            kResid = lastKResid_;
            omegaResid = lastOmegaResid_;
        }
        if (energy_) {
            energyResid = lastEnergyResid_;
        }
        if (convergenceMonitor_->update(lastContResid_, lastMomResidU_,
                                        lastMomResidV_, momW, kResid,
                                        omegaResid, energyResid)) {
            return true;
        }
    }
    return false;
}

template<std::size_t Dim>
void CFDSolver<Dim>::performIteration_(VectorField<Dim>& velocity, Field<Dim>& pressure, std::size_t iter) {
    const double alphaP = isPiso_() ? 1.0 : config_.alphaP;
    for (std::size_t d = 0; d < Dim; ++d)
        std::copy((boundVelocity())[d].values().begin(), (boundVelocity())[d].values().end(),
                  velocityOld_[d].values().begin());

    auto tMomentum = std::chrono::steady_clock::now();
    computeFaceBasedPressureGradient_(boundPressure(), pressureGrad_);
    // Build flux before the predictor: it adds Rhie-Chow, which would couple p into momentum.
    computeProvisionalFaceFlux_();
    useProvisionalFlux_ = true;
    const std::vector<double>* provisionalFlux = &faceVolFlux_;
    refreshBuoyancySources_();
    for (std::size_t d = 0; d < Dim; ++d)
        solveMomentumComponent_(d, uStar_, velocityOld_, pressureGrad_, provisionalFlux);
    steadyMomentumSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - tMomentum).count();

    // RHS must see div(u*); equal on orthogonal meshes, O(1) on skew.
    computeProvisionalFaceFlux_(&uStar_);

    auto tPred = std::chrono::steady_clock::now();
    capturePredictedContinuity_();
    steadyPredictedContinuitySeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - tPred).count();

    // Classic steady SIMPLE: one pressure corrector per outer iteration.
    {
        auto tPressure = std::chrono::steady_clock::now();
        applyPressureCorrection_(uStar_, alphaP, /*applyLimiter=*/true, provisionalFlux);
        steadyPressureSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - tPressure).count();

        uStar_ = boundVelocity();
    }

    if (turbulence_) {
        auto tTurb = std::chrono::steady_clock::now();
        nutOld_ = turbulence_->nut();
        turbulence_->solveIteration(boundVelocity(), config_.convectionScheme);
        steadyTurbulenceSeconds_ += std::chrono::duration<double>(std::chrono::steady_clock::now() - tTurb).count();
        relaxNut_(nutOld_);
    }

    if (energy_) {
        energy_->solveIteration(boundVelocity(), config_.convectionScheme,
                                turbulence_ ? &turbulence_->nut() : nullptr);
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::relaxNut_(const Field<Dim>& previous, double alpha) {
    auto& nut = turbulence_->nut();
    #pragma omp parallel for schedule(static)
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        nut[i] = alpha * nut[i] + (1.0 - alpha) * previous[i];
    }
}

template <std::size_t Dim>
void CFDSolver<Dim>::printPressureSolverStats_() const {
    const auto& s = pressureCorrection_.pressureStats();
    std::cerr << "  Pressure solver: " << s.solves << " solves, "
              << s.amgSolves << " AMG solves, " << s.amgBuilds << " builds, "
              << s.krylovIters << " Krylov iters";
    if (s.solves > 0)
        std::cerr << " (" << (static_cast<double>(s.krylovIters) / static_cast<double>(s.solves))
                  << " iters/solve)";
    std::cerr << ", " << s.buildSeconds << " s build, " << s.amgSeconds << " s solve\n";
    if (pressureCorrection_.amgBuilt()) {
        std::cerr << "  Pressure AMG levels: " << pressureCorrection_.amgLevels() << " (";
        for (std::size_t i = 0; i < pressureCorrection_.amgLevelSizes().size(); ++i) {
            if (i) std::cerr << " -> ";
            std::cerr << pressureCorrection_.amgLevelSizes()[i];
        }
        std::cerr << ")\n";
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::printHeader_(bool isTransient) const {
    const char* title = isTransient ? "CFD solve \u2014 transient" : "CFD solve \u2014 steady";
    std::cout << title << "\n";
    if (isTransient) {
        std::cout << std::setw(6) << "step"
                  << std::setw(10) << "time (s)"
                  << std::setw(10) << "dt (s)"
                  << std::setw(12) << "continuity"
                  << std::setw(12) << "x-mom"
                  << std::setw(12) << "y-mom";
        if constexpr (Dim == 3) std::cout << std::setw(12) << "z-mom";
        if (turbulence_) std::cout << std::setw(12) << "k" << std::setw(12) << "omega";
        if (energy_) std::cout << std::setw(12) << "energy";
        if (config_.printResidentSet) std::cout << std::setw(10) << "mem(MiB)";
        std::cout << "\n";
    } else {
        std::cout << std::setw(6) << "iter"
                  << std::setw(12) << "continuity"
                  << std::setw(12) << "x-mom"
                  << std::setw(12) << "y-mom";
        if constexpr (Dim == 3) std::cout << std::setw(12) << "z-mom";
        if (turbulence_) std::cout << std::setw(12) << "k" << std::setw(12) << "omega";
        if (energy_) std::cout << std::setw(12) << "energy";
        if (config_.printResidentSet) std::cout << std::setw(10) << "mem(MiB)";
        if (config_.printIterationTime) std::cout << std::setw(11) << "time/iter (s)";
        std::cout << "\n";
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::printFinalStats_(bool isTransient, int step, double time, double dt) const {
    double maxU = 0.0, maxV = 0.0;
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        if (mesh_.isBoundary(i)) continue;
        maxU = std::max(maxU, std::abs((boundVelocity())[0][i]));
        maxV = std::max(maxV, std::abs((boundVelocity())[1][i]));
    }
    std::cerr << "Result\n";
    if (isTransient) {
        std::cerr << "  status: " << statusText() << "\n";
        std::cerr << "  steps: " << step << ", time: " << std::setprecision(3) << std::fixed << time
                  << " s, iterations: " << lastIterations_ << "\n";
        std::cerr << "  residuals (scaled): continuity=" << std::scientific << std::setprecision(2) << lastContResid_
                  << ", x-mom=" << lastMomResidU_ << ", y-mom=" << lastMomResidV_;
        if constexpr (Dim == 3) std::cerr << ", z-mom=" << lastMomResidW_;
        std::cerr << "\n";
        std::cerr << "  velocity change: " << std::scientific << std::setprecision(2) << lastMomChange_ << "\n";
        std::cerr << "  max velocity: |u|=" << std::fixed << std::setprecision(3) << maxU
                  << ", |v|=" << maxV;
        if constexpr (Dim == 3) {
            double maxW = 0.0;
            for (std::size_t i = 0; i < mesh_.nCells(); ++i)
                if (!mesh_.isBoundary(i)) maxW = std::max(maxW, std::abs((boundVelocity())[2][i]));
            std::cerr << ", |w|=" << maxW;
        }
        std::cerr << "\n";
        std::cerr << "  mass imbalance: " << std::scientific << std::setprecision(2) << lastContResidPost_ << "\n";
    } else {
        std::cerr << "  status: " << statusText() << "\n";
        std::cerr << "  residuals (scaled): continuity=" << std::scientific << std::setprecision(2) << lastContResid_
                  << ", x-mom=" << lastMomResidU_ << ", y-mom=" << lastMomResidV_;
        if constexpr (Dim == 3) std::cerr << ", z-mom=" << lastMomResidW_;
        std::cerr << "\n";
        std::cerr << "  max velocity: |u|=" << std::fixed << std::setprecision(3) << maxU
                  << ", |v|=" << maxV;
        if constexpr (Dim == 3) {
            double maxW = 0.0;
            for (std::size_t i = 0; i < mesh_.nCells(); ++i)
                if (!mesh_.isBoundary(i)) maxW = std::max(maxW, std::abs((boundVelocity())[2][i]));
            std::cerr << ", |w|=" << maxW;
        }
        std::cerr << "\n";
    }
    if (aborted_) {
        std::cerr << "  " << failureText() << "\n";
    }
    if (pPrimeLimiterHits_ > 0) {
        std::cerr << "  WARNING: the p' magnitude limiter fired " << pPrimeLimiterHits_
                  << " time(s). It rescales p' uniformly, which imposes an effective\n"
                     "         alphaP=alphaU<1 and weakens the pressure/velocity coupling:\n"
                     "         continuity is no longer exactly satisfied at the end of a\n"
                     "         corrector. Raise simple.pressure_correction_limit or turn the\n"
                     "         limiter off if the run is well behaved.\n";
    }
    if (turbulence_ && turbulence_->maxYPlus() > 5.0) {
        std::cerr << "  WARNING: max y+ = " << turbulence_->maxYPlus()
                  << ". This is a low-Re k-omega SST formulation with no wall\n"
                     "         function, so the first-cell wall shear is only meaningful for\n"
                      "         y+ ~ 1. Refine the near-wall mesh (or accept that the wall\n"
                      "         shear is mesh-dependent).\n";
    }
    if (!isTransient && config_.printTotalTime && steadyTotalSeconds_ > 0.0) {
        std::cerr << "  [timing] steady SIMPLE total=" << steadyTotalSeconds_ << " s"
                  << " momentum=" << steadyMomentumSeconds_ << " s"
                  << " predictedContinuity=" << steadyPredictedContinuitySeconds_ << " s"
                  << " pressure=" << steadyPressureSeconds_ << " s"
                  << " residuals=" << steadyResidualSeconds_ << " s"
                  << " turbulence=" << steadyTurbulenceSeconds_ << " s\n";
        std::cerr << "  [timing] momentum: assembly=" << steadyMomentumAssemblySeconds_
                  << " s dispatch=" << linearSolverDispatcher_.dispatchSeconds()
                  << " s\n";
        const auto& ps = pressureCorrection_.pressureStats();
        std::cerr << "  [timing] AMG: momentum build=" << linearSolverDispatcher_.buildSeconds()
                  << " s solve=" << linearSolverDispatcher_.amgSeconds()
                  << " s builds=" << linearSolverDispatcher_.amgBuilds()
                  << " | pressure build=" << ps.buildSeconds
                  << " s solve=" << ps.amgSeconds
                  << " s builds=" << ps.amgBuilds
                  << " krylov=" << ps.amgKrylovIters << "\n";
        if (turbulence_) {
            std::cerr << "  [timing] AMG: turbulence build="
                      << turbulence_->turbulenceBuildSeconds()
                      << " s solve=" << turbulence_->turbulenceSolveSeconds()
                      << " s builds=" << turbulence_->turbulenceBuilds() << "\n";
        }
    }
}

template<std::size_t Dim>
const char* CFDSolver<Dim>::statusText() const {
    switch (status_) {
        case Status::Converged:   return "converged";
        case Status::Completed:   return "completed (reached the end time)";
        case Status::Aborted:     return "aborted (diverged or non-finite residual)";
        case Status::Cancelled:   return "cancelled";
        case Status::NotConverged: break;
    }
    return "not converged (iteration limit reached)";
}

template<std::size_t Dim>
const char* CFDSolver<Dim>::failureText() const {
    switch (failure_) {
        case Failure::None:                  return "";
        case Failure::NonFiniteContinuity:   return "non-finite continuity residual";
        case Failure::DivergingContinuity:   return "continuity residual kept increasing";
        case Failure::NonFiniteTurbulence:   return "non-finite k/omega residual";
        case Failure::NonFiniteEnergy:       return "non-finite temperature residual";
        case Failure::MomentumSolveFailed: return "momentum linear solve broke down";
        case Failure::PressureSolveFailed: return "pressure linear solve broke down";
    }
    return "";
}

template<std::size_t Dim>
void CFDSolver<Dim>::fail_(Failure reason) {
    if (failure_ == Failure::None) {
        failure_ = reason;
        std::cerr << "  WARNING: " << failureText() << ", aborting\n";
    }
    aborted_ = true;
}

template<std::size_t Dim>
double CFDSolver<Dim>::finalContinuityResidual() const { return lastContResidRaw_; }

template<std::size_t Dim>
double CFDSolver<Dim>::finalNormalizedContinuityResidual() const { return lastContResid_; }

template<std::size_t Dim>
double CFDSolver<Dim>::finalMassImbalance() const { return lastContResidPost_; }

template<std::size_t Dim>
double CFDSolver<Dim>::finalMomentumResidual() const { return lastMomResid_; }

template<std::size_t Dim>
SSTModel<Dim>* CFDSolver<Dim>::turbulence() { return turbulence_.get(); }

template<std::size_t Dim>
const SSTModel<Dim>* CFDSolver<Dim>::turbulence() const { return turbulence_.get(); }

template<std::size_t Dim>
void CFDSolver<Dim>::enableEnergy(double alphaThermal, const Field<Dim>& initialTemperature) {
    typename EnergyModel<Dim>::Config cfg;
    cfg.alphaThermal = alphaThermal;
    cfg.alphaT = config_.alphaT;
    cfg.prt = 0.85;
    cfg.amgConfig = config_.turbulenceAmg;
    cfg.amgCycles = config_.turbulenceAmgCycles;
    cfg.amgMaxResidual = config_.turbulenceAmgMaxResidual;
    cfg.limiter = fvm::SlopeLimiterConfig{
        static_cast<fvm::LimiterKind>(config_.limiterKind),
        static_cast<fvm::LimiterAggregation>(config_.limiterAggregation),
        static_cast<fvm::LimiterSpan>(config_.limiterSpan),
        config_.limiterK,
        config_.cubicTransition};
    energy_ = std::make_unique<EnergyModel<Dim>>(mesh_, cfg);
    energy_->initialize(initialTemperature);
}

template<std::size_t Dim>
EnergyModel<Dim>* CFDSolver<Dim>::energy() { return energy_.get(); }

template<std::size_t Dim>
const EnergyModel<Dim>* CFDSolver<Dim>::energy() const { return energy_.get(); }

template<std::size_t Dim>
void CFDSolver<Dim>::refreshBuoyancySources_() {
    buoyancyActive_ = config_.buoyancy && energy_ && config_.beta != 0.0;
    if (!buoyancyActive_) return;
    const std::size_t n = mesh_.nCells();
    for (int d = 0; d < 3; ++d) {
        auto& f = buoyancySources_[static_cast<std::size_t>(d)];
        if (f.size() != n) f = Field<Dim>(mesh_, 0.0);
    }
    double* ptrs[3] = {buoyancySources_[0].values().data(),
                       buoyancySources_[1].values().data(),
                       buoyancySources_[2].values().data()};
    const double* tPtr = energy_->temperature().values().data();
    computeBuoyancySources(rho_, config_.beta, config_.tRef,
                           {config_.gravityX, config_.gravityY, config_.gravityZ},
                           tPtr, n, ptrs);
}

template<std::size_t Dim>
const Field<Dim>& CFDSolver<Dim>::zeroSource_() const {
    if (!zeroSourceInitialized_ || zeroSourceCache_.size() != mesh_.nCells()) {
        zeroSourceCache_ = Field<Dim>(mesh_, 0.0);
        zeroSourceInitialized_ = true;
    }
    return zeroSourceCache_;
}

template<std::size_t Dim>
void CFDSolver<Dim>::applyPressureCorrection_(VectorField<Dim>& uStar, double alphaP,
                                           bool applyLimiter,
                                           const std::vector<double>* faceVolFlux) {
    pressureCorrection_.solve(uStar, dCoeff_, boundPressure(), pPrime_,
                              bcDiscretization(), faceVolFlux, cancelFlag());
    if (pressureCorrection_.lastSolveProducedNonFinite())
        fail_(Failure::PressureSolveFailed);
    // No limiter in PISO correctors: scaling p' imposes alphaP<1 and breaks continuity.
    if (applyLimiter) limitPressureCorrection_(pPrime_);
    pressureBeforeCorrection_ = boundPressure();
    pressureGradBefore_ = pressureCorrection_.pressureGradient();
    // Face flux: face flux gets Q(p'_P-p'_N) minus the cross-diffusion term.
    const auto faceCorr = computeFacePressureCorrection(
        mesh_, dCoeff_, pPrime_, pressureCorrection_.pPrimeGradient());
    correctFaceFluxWithPressure_(faceCorr.faceFluxDelta);
    computeFaceBasedPressureGradient_(pPrime_, dpdx_);
    // Velocity: u_P <- u*_P - d_P grad(p').
    correctVelocity(mesh_, uStar, pressureCorrection_.pPrimeGradient(), dCoeff_,
                    bcDiscretization().dirichletMask(), bcDiscretization().dirichletVals(),
                    boundVelocity(), &bcDiscretization().faceBCs());
    #pragma omp parallel for schedule(static)
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        (boundPressure())[i] += alphaP * pPrime_[i];
    }

    // Outlet owners are unknowns; overwriting them would discard the correction.
}

template<std::size_t Dim>
bool CFDSolver<Dim>::limitPressureCorrection_(Field<Dim>& pPrime) {
    if (!config_.limitPressureCorrection) return false;

    double maxPP = 0.0;
    #pragma omp parallel for reduction(max:maxPP) schedule(static)
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        maxPP = std::max(maxPP, std::abs(pPrime[i]));
    }

    const double pLimit =
        config_.pressureCorrectionLimit * rho_ * maxInletSpeed_ * maxInletSpeed_;
    if (!(maxPP > pLimit) || !(pLimit > minDivisor)) return false;

    // Scale all cells: a partial scale jumps at wall cells the operator never saw.
    const double scale = pLimit / maxPP;
    #pragma omp parallel for schedule(static)
    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        pPrime[i] *= scale;
    }
    ++pPrimeLimiterHits_;
    return true;
}

template<std::size_t Dim>
void CFDSolver<Dim>::saveCheckpoint_(std::size_t iter) {
    saveCheckpoint_(iter, nullptr);
}

template<std::size_t Dim>
void CFDSolver<Dim>::saveCheckpoint_(std::size_t iter, const TransientBlock<Dim>* transient) {
    if (config_.checkpoint.saveEvery > 0 &&
        (iter + 1) % config_.checkpoint.saveEvery == 0) {
        const Field<Dim>* kPtr = nullptr;
        const Field<Dim>* omegaPtr = nullptr;
        const Field<Dim>* nutPtr = nullptr;
        if (turbulence_) {
            kPtr = &turbulence_->k();
            omegaPtr = &turbulence_->omega();
            nutPtr = &turbulence_->nut();
        }
        const Field<Dim>* temperaturePtr = energy_ ? &energy_->temperature() : nullptr;
        Checkpoint::save(config_.checkpoint, iter + 1,
                         lastContResid_, lastMomResid_,
                         boundVelocity(), boundPressure(),
                         kPtr, omegaPtr, nutPtr, temperaturePtr, transient);
    }
}

template<std::size_t Dim>
bool CFDSolver<Dim>::updateStoppingPolicy(const cfd::ResolvedStoppingPolicy& policy) {
    config_.stoppingPolicy = policy;
    convergenceMonitor_ = std::make_unique<cfd::ConvergenceMonitor>(
        config_.stoppingPolicy.steady);
    return true;
}

template<std::size_t Dim>
int CFDSolver<Dim>::lastIterations() const { return lastIterations_; }

template<std::size_t Dim>
void CFDSolver<Dim>::solveMomentumComponent_(std::size_t d, VectorField<Dim>& uStar,
                                           const VectorField<Dim>& velocityOld,
                                           const std::array<Field<Dim>, Dim>& pressureGrad,
                                           const std::vector<double>* faceVolFlux,
                                           const TransientParams<Dim>& tp) {
    SparseMatrix& momA = momAsnap_[d];
    Eigen::VectorXd& momB = momBsnap_[d];

    const auto tAsm0 = std::chrono::steady_clock::now();
    const Field<Dim>* nutPtr = turbulence_ ? &turbulence_->nut() : nullptr;

    gradientCalc_->compute((boundVelocity())[d], velGrad_);
    const std::array<Field<Dim>, Dim>* velGradPtr = &velGrad_;

    fvm::MomentumBCs momBCs;
    momBCs.slipWallMask = &bcDiscretization().slipWallMask(d);
    momBCs.dirichletMaskAll = &bcDiscretization().dirichletMask();
    momBCs.dirichletValsAll = &bcDiscretization().dirichletVals();
    momBCs.faceBC = &bcDiscretization().faceBCs();

    momentum_.assembleWithConvection(d, boundVelocity(), pressureGrad,
                                     buoyancyActive_ ? buoyancySources_[d] : zeroSource_(),
                                     bcDiscretization().dirichletMask(d), bcDiscretization().dirichletVals(d),
                                     momA, momB, momDiag_,
                                     config_.convectionScheme,
                                     nutPtr, velGradPtr,
                                     faceVolFlux,
                                     momBCs, tp);

    diag_[d] = momDiag_;

    const double alphaU = tp.hasTime ? (isPiso_() ? 1.0 : config_.alphaU) : config_.alphaU;
    momentum_.computeDCoeffAndRelax(momA, momB, bcDiscretization().dirichletMask(d),
                                    velocityOld[d], alphaU,
                                    dCoeff_[d], config_.simplec);

    momentumWarmStart_.resize(static_cast<Eigen::Index>(mesh_.nCells()));
    const double* velPtr = (boundVelocity())[d].ptr();
    for (std::size_t i = 0; i < mesh_.nCells(); ++i)
        momentumWarmStart_(static_cast<Eigen::Index>(i)) = velPtr[i];

    steadyMomentumAssemblySeconds_ += std::chrono::duration<double>(
        std::chrono::steady_clock::now() - tAsm0).count();
    const auto tSol0 = std::chrono::steady_clock::now();
    auto result = linearSolverDispatcher_.solve(d, momA, momB, momentumWarmStart_,
                                                &cancelRequested_);
    if (result.failed || !result.x.allFinite()) fail_(Failure::MomentumSolveFailed);

    for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
        double val = result.x(static_cast<Eigen::Index>(i));
        if (std::isnan(val) || std::isinf(val)) val = (boundVelocity())[d][i];
        if (bcDiscretization().dirichletMask(d)[i]) val = bcDiscretization().dirichletVals(d)[i];
        uStar[d][i] = val;
    }
}

template<std::size_t Dim>
void CFDSolver<Dim>::updateMaxInletSpeed_() {
    // Include moving walls so the clamp cannot override the lid speed.
    maxInletSpeed_ = bc_.maxPrescribedSpeed(1.0);
    if (maxInletSpeed_ < minDivisor) maxInletSpeed_ = 1.0;
}

template<std::size_t Dim>
void CFDSolver<Dim>::printIterationRow_(bool isTransient, int iter, double time, double dt) {
    if (headerCounter_ == 0) printHeader_(isTransient);
    ++headerCounter_;

    const auto verbosity = cfd::AmgSettings::Verbosity::Diagnosis;
    if (!isTransient && !amgDiagnosisPrinted_ &&
        (config_.momentumAmg.verbosity == verbosity || config_.pressureAmg.verbosity == verbosity)) {
        auto compact = [](const char* name, double tol, int iters, double resid,
                          const std::vector<int>& sizes) {
            std::cout << "  " << name << ": tol=" << std::scientific << std::setprecision(1)
                      << tol << ", " << iters << " cycle(s), resid=" << resid;
            if (!sizes.empty()) {
                std::cout << ", hierarchy " << sizes.front();
                for (std::size_t l = 1; l < sizes.size(); ++l)
                    std::cout << " -> " << sizes[l];
            }
            std::cout << "\n";
        };
        if (config_.momentumAmg.verbosity == verbosity) {
            for (std::size_t d = 0; d < Dim; ++d) {
                const char* name = (d == 0) ? "x-momentum"
                                   : (d == 1) ? "y-momentum" : "z-momentum";
                if (!linearSolverDispatcher_.amgBuilt(d)) continue;
                compact(name, config_.momentumAmg.tolerance,
                        linearSolverDispatcher_.amgLastIterations(d),
                        linearSolverDispatcher_.amgLastResidual(d),
                        linearSolverDispatcher_.amgLevelSizes(d));
            }
        }
        if (config_.pressureAmg.verbosity == verbosity && pressureCorrection_.amgBuilt()) {
            compact("pressure", config_.pressureAmg.tolerance,
                    static_cast<int>(pressureCorrection_.lastSolveIterations()),
                    pressureCorrection_.lastSolveResidual(), pressureCorrection_.amgLevelSizes());
        }
        amgDiagnosisPrinted_ = true;
    }
    constexpr int wIter = 6;
    constexpr int wRes = 13;
    constexpr int wTime = 13;
    const double iterTime = std::chrono::duration<double>(
        std::chrono::steady_clock::now() - m_iterStart).count();
    std::ostringstream line;
    line << std::setw(wIter) << iter;
    if (isTransient)
        line << std::setw(wTime) << time << std::setw(wTime) << dt;
    line << std::scientific << std::setprecision(4)
         << std::setw(wRes) << lastContResid_
         << std::setw(wRes) << lastMomChangeU_
         << std::setw(wRes) << lastMomChangeV_;
    if constexpr (Dim == 3) line << std::setw(wRes) << lastMomChangeW_;
    if (turbulence_) line << std::setw(wRes) << lastKResid_
                           << std::setw(wRes) << lastOmegaResid_;
    if (energy_) line << std::setw(wRes) << lastEnergyResid_;
    if (config_.printResidentSet && !isTransient)
        line << std::fixed << std::setprecision(1) << std::setw(wRes) << residentSetMiB();
    if (config_.printIterationTime && !isTransient)
        line << std::fixed << std::setprecision(4) << std::setw(wTime) << iterTime;
    std::cout << line.str() << std::endl;
    const std::size_t reverseFlow = pressureCorrection_.lastReverseFlowFaces();
    if (reverseFlow > 0) {
        std::cerr << "  WARNING: " << reverseFlow
                  << " pressure outlet face(s) with reverse flow\n";
    }
    if (std::getenv("SCIRENDER_TRACE")) {
        double mu = 0.0, mv = 0.0, mw = 0.0, mp = 0.0, mpp = 0.0;
        for (std::size_t i = 0; i < mesh_.nCells(); ++i) {
            if (mesh_.isBoundary(i)) continue;
            mu = std::max(mu, std::abs((boundVelocity())[0][i]));
            mv = std::max(mv, std::abs((boundVelocity())[1][i]));
            if constexpr (Dim == 3) mw = std::max(mw, std::abs((boundVelocity())[2][i]));
            mp = std::max(mp, std::abs((boundPressure())[i]));
            mpp = std::max(mpp, std::abs(pPrime_[i]));
        }
        std::cerr << "  [trace] max|u|=" << mu << " max|v|=" << mv << " max|w|=" << mw
                  << " max|p|=" << mp << " max|p'|=" << mpp << "\n";
    }
}

template class CFDSolver<2>;
template class CFDSolver<3>;

} // namespace fvm
