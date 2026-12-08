#include "cfd/cfd_session.h"

#include "cfd/cfd_result_builder.h"
#include "cfd/field_utils.h"
#include "cfd/solver_config_bridge.h"

#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/SIMPLE.h"
#include "fvm/SSTModel.h"
#include "io/VTKXMLWriter.h"
#include "mesh/Mesh.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdio>
#include <cmath>
#include <mutex>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace cfd {

namespace {

// Copy velocity + pressure from a snapshot into the live fields.
// (handled by cfd::field_utils::copyVelocityToVectorField / copyToField)

// Copy velocity + pressure from live fields into a snapshot.
// (handled by cfd::field_utils::copyVelocityFromVectorField / copyFromField)

template<std::size_t Dim>
class CfdSession final : public ICfdSession {
public:
    using Solver = fvm::SIMPLE<Dim>;
    using Velocity = fvm::VectorField<Dim>;
    using Scalar = fvm::Field<Dim>;

    explicit CfdSession(std::shared_ptr<const fvm::Mesh<Dim>> mesh)
        : m_mesh(std::move(mesh)) {}

    int dim() const override { return static_cast<int>(Dim); }
    std::size_t cells() const override { return m_mesh ? m_mesh->nCells() : 0; }

    void clear() override {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_solver.reset();
        m_solverMesh.reset();
        m_velocity.reset();
        m_pressure.reset();
        m_state.clear();
        m_transientRun = false;
    }

    bool setState(const SolutionSnapshot& state, std::string& error) override {
        if (state.dim != 0 && state.dim != static_cast<int>(Dim)) {
            error = "The saved solution is " + std::to_string(state.dim) +
                    "D but the mesh is " + std::to_string(Dim) + "D.";
            return false;
        }
        if (state.hasFields() && state.cells != m_mesh->nCells()) {
            error = "The saved fields do not match the mesh (" +
                    std::to_string(state.cells) + " cells in the file, " +
                    std::to_string(m_mesh->nCells()) + " in the mesh).";
            return false;
        }

        std::lock_guard<std::mutex> lock(m_mutex);
        m_solver.reset();
        m_solverMesh.reset();
        m_transientRun = false;
        m_velocity.reset();
        m_pressure.reset();
        if (state.hasFields()) seedFields(state);
        m_state = state.hasFields() ? state : SolutionSnapshot{};
        return true;
    }

    SolutionSnapshot initialize(const InitConditions& ic,
                                const CaseSettings& settings) override {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_solver.reset();
        m_solverMesh.reset();
        m_transientRun = false;

        ensureFields();
        m_velocity->assign(0, ic.ux);
        if constexpr (Dim >= 2) m_velocity->assign(1, ic.uy);
        if constexpr (Dim >= 3) m_velocity->assign(2, ic.uz);
        m_pressure->assign(ic.pressure);

        SolutionSnapshot state = snapshotFields();
        if (settings.turbulence) {
            typename fvm::SSTModel<Dim>::Config cfg{};
            double kInf = ic.k;
            double omegaInf = ic.omega;
            if (kInf <= 0.0 || omegaInf <= 0.0) {
                double U = std::sqrt(ic.ux*ic.ux + ic.uy*ic.uy + ic.uz*ic.uz);
                if (U < 1e-12) U = 1.0;
                const double I = 0.05; // 5% turbulence intensity
                kInf = 1.5 * I * I * U * U;
                if (kInf < cfg.kMin) kInf = cfg.kMin;
                const double nu = settings.nu;
                const double L = 0.07 * 1.0; // characteristic length scale
                omegaInf = std::sqrt(kInf) / (std::pow(0.09, 0.25) * std::max(L, 1e-6));
                if (omegaInf < cfg.omegaMin) omegaInf = cfg.omegaMin;
            }
            cfg.kInf = kInf;
            cfg.omegaInf = omegaInf;
            // Initialize is the only entry point for the freestream turbulence
            // values; remember them for the run that follows.
            m_freestreamK = kInf;
            m_freestreamOmega = omegaInf;
            cfg.alphaK = settings.alphaK;
            cfg.alphaOmega = settings.alphaOmega;
            cfg.wallFunction = false; // explicit treatment below wins
            cfg.wallTreatment = fvm::SSTModel<Dim>::Config::wallTreatmentFromInt(
                settings.resolvedWallTreatment());
            fvm::SSTModel<Dim> model(*m_mesh, cfg);
            model.initialize(settings.nu * settings.rho, settings.rho);
            cfd::field_utils::fillTurbulence<Dim>(model, state.turbulence, state.cells);
        }
        if (settings.energy) {
            m_initialTemperature = ic.temperature;
            state.energy.valid = true;
            state.energy.temperature.assign(state.cells, ic.temperature);
        }
        m_state = state;
        return state;
    }

    bool startRun(const CaseSettings& settings,
                  const std::vector<PatchBC>& bcs,
                  const SolutionSnapshot& restart,
                  const RunHooks& hooks,
                  std::string& error,
                  int steadyIteration = 0,
                  double steadyCont = 0.0,
                  double steadyMom = 0.0) override {
        if (restart.dim != 0 && restart.dim != static_cast<int>(Dim)) {
            error = "The saved solution does not match the mesh dimension.";
            return false;
        }
        if (settings.energy) {
            if (!(settings.cp > 0.0) || !std::isfinite(settings.cp)) {
                error = "Energy equation needs cp > 0 (got " +
                        std::to_string(settings.cp) + ").";
                return false;
            }
            if (!(settings.conductivity >= 0.0) || !std::isfinite(settings.conductivity)) {
                error = "Energy equation needs conductivity >= 0 (got " +
                        std::to_string(settings.conductivity) + ").";
                return false;
            }
        }
        if (settings.transient.enabled) {
            if (!(settings.stopping.transient.tEnd > 0.0)) {
                error = "End time must be greater than zero.";
                return false;
            }
            if (restart.transientValid &&
                restart.time >= settings.stopping.transient.tEnd -
                    1e-12 * std::max(1.0, settings.stopping.transient.tEnd)) {
                error = "The saved state is already at t = " +
                        std::to_string(restart.time) +
                        " s (end time " +
                        std::to_string(settings.stopping.transient.tEnd) +
                        " s). Raise the end time to continue the run.";
                return false;
            }
        }

        std::lock_guard<std::mutex> lock(m_mutex);

        // Continue from the supplied snapshot when it belongs to this mesh;
        // otherwise start from zero. Initialize is the explicit reset.
        ensureFields();
        if (restart.hasFields() && restart.cells == m_mesh->nCells()) {
            seedFields(restart);
        } else {
            m_velocity->assign(0.0);
            m_pressure->assign(0.0);
        }

        typename Solver::Config sc = toFvmConfig<Dim>(settings);
        if (settings.turbulence) {
            for (const auto& pbc : bcs) {
                if (pbc.type != BCType::VelocityInlet) continue;
                typename Solver::InletTurbulence it;
                it.patch = pbc.patchName;
                // Resolve face indices from the mesh boundary group so the
                // solver can apply k/omega directly without a name lookup.
                auto git = m_mesh->boundaryGroups().find(pbc.patchName);
                if (git != m_mesh->boundaryGroups().end()) {
                    it.faces = git->second;
                }
                it.k = pbc.kInlet;
                it.omega = pbc.omegaInlet;
                // Derive the inlet turbulence from intensity + viscosity ratio
                // when the user specified one. k = 1.5 (I U)^2 and, since
                // nut = k/omega, omega = k / (ratio * nu).
                if (pbc.turbulenceIntensity > 0.0) {
                    const double U = std::sqrt(pbc.u * pbc.u + pbc.v * pbc.v + pbc.w * pbc.w);
                    const double I = pbc.turbulenceIntensity;
                    const double k = 1.5 * I * I * U * U;
                    if (k > 1e-30) {
                        it.k = k;
                        const double R = pbc.turbulentViscosityRatio;
                        if (R > 1e-30 && settings.nu > 1e-30)
                            it.omega = k / (R * settings.nu);
                    }
                }
                sc.inletTurbulence.push_back(it);
            }
        }
        if (hooks.iteration) {
            sc.iterationCallback = [hooks](int iter, double cont, double mom) {
                hooks.iteration(iter, cont, mom);
            };
        }

        // The render callback copies velocity, pressure and turbulence into a
        // self-contained snapshot on the solver thread. Reading turbulence
        // through the atomic pointer set below means the consumer never has to
        // query the solver while it is running. Published for both transient
        // (every time step) and steady (every iteration) runs; the controller
        // decides how often to actually refresh the visualization from them.
        auto turbSlot = std::make_shared<std::atomic<const fvm::SSTModel<Dim>*>>(nullptr);
        auto energySlot = std::make_shared<std::atomic<const fvm::EnergyModel<Dim>*>>(nullptr);
        if (hooks.frame) {
            const std::size_t n = m_mesh->nCells();
            sc.renderCallback = [n, turbSlot, energySlot, hooks](
                int step, double time, const Velocity& velocity, const Scalar& pressure) {
                SolutionSnapshot state;
                state.dim = static_cast<int>(Dim);
                state.cells = n;
                cfd::field_utils::copyVelocityFromVectorField<Dim>(velocity, state.velocity);
                cfd::field_utils::copyFromField<Dim>(pressure, state.pressure);

                if (const auto* turb = turbSlot->load(std::memory_order_acquire)) {
                    cfd::field_utils::fillTurbulence<Dim>(*turb, state.turbulence, state.cells);
                }
                if (const auto* energyModel = energySlot->load(std::memory_order_acquire)) {
                    state.energy.valid = true;
                    cfd::field_utils::copyFromField<Dim>(energyModel->temperature(),
                                                         state.energy.temperature);
                }
                state.transientValid = true;
                state.time = time;
                state.step = step;
                hooks.frame(state);
            };
        }

        auto solver = std::make_shared<Solver>(*m_mesh, settings.rho, settings.nu, sc);
        // Carry the in-memory state into the new solver: transient clock/BDF2
        // history and steady iteration counter/residuals.
        // Single restart queue carrying both the fields and the steady
        // iteration offset. (A second call without the offset used to
        // overwrite this state and restart numbering at 1 on Continue.)
        queueRestartState(*solver, restart, settings, m_mesh->nCells(),
                          steadyIteration, steadyCont, steadyMom);
        if (settings.turbulence) {
            solver->enableTurbulence(m_freestreamK, m_freestreamOmega,
                                 settings.alphaK, settings.alphaOmega,
                                 settings.wallFunction);
        }
        if (settings.energy) {
            const double alphaThermal = settings.conductivity / (settings.rho * settings.cp);
            Scalar initialTemperature(*m_mesh, m_initialTemperature);
            if (restart.energy.matches(m_mesh->nCells())) {
                cfd::field_utils::copyToField<Dim>(restart.energy.temperature, initialTemperature);
            }
            solver->enableEnergy(alphaThermal, initialTemperature);
        }
        solver->bindVelocity(*m_velocity);
        solver->bindPressure(*m_pressure);

        configureBoundaryConditions(*solver, bcs);

        *turbSlot = solver->turbulence();
        *energySlot = solver->energy();
        m_solver = std::move(solver);
        m_solverMesh = m_mesh;
        m_transientRun = settings.transient.enabled;
        m_state = restart;
        return true;
    }

    void solve() override {
        std::shared_ptr<Solver> solver;
        std::shared_ptr<Velocity> velocity;
        std::shared_ptr<Scalar> pressure;
        bool transient = false;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            solver = m_solver;
            velocity = m_velocity;
            pressure = m_pressure;
            transient = m_transientRun;
        }
        if (!solver || !velocity || !pressure) return;

        if (transient) {
            solver->solveTransient(*velocity, *pressure);
        } else {
            solver->solve(*velocity, *pressure);
        }
    }

    void requestCancel() override { withSolver([](Solver& s) { s.requestCancel(); }); }
    void requestPause() override { withSolver([](Solver& s) { s.requestPause(); }); }
    void requestResume() override { withSolver([](Solver& s) { s.requestResume(); }); }
    void requestStep() override { withSolver([](Solver& s) { s.requestStep(); }); }

    bool updateStoppingPolicy(const ResolvedStoppingPolicy& policy) override {
        return withSolver(
            [&policy](Solver& s) { return s.updateStoppingPolicy(policy); });
    }

    bool isPaused() const override {
        return withSolver([](const Solver& s) { return s.isPaused(); });
    }
    bool isPausedSettled() const override {
        return withSolver([](const Solver& s) { return s.isPauseSettled(); });
    }

    int currentStep() const override {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_solver) return m_solver->currentStep();
        return m_state.transientValid ? m_state.step : 0;
    }

    double currentTime() const override {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_solver) return m_solver->currentTime();
        return m_state.transientValid ? m_state.time : 0.0;
    }

    SessionStatus status() const override {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (!m_solver) return SessionStatus::Idle;
        switch (m_solver->status()) {
            case Solver::Status::NotConverged: return SessionStatus::NotConverged;
            case Solver::Status::Converged: return SessionStatus::Converged;
            case Solver::Status::Completed: return SessionStatus::Completed;
            case Solver::Status::Aborted: return SessionStatus::Aborted;
            case Solver::Status::Cancelled: return SessionStatus::Cancelled;
        }
        return SessionStatus::Idle;
    }

    int lastIterations() const override {
        return withSolver([](const Solver& s) { return s.lastIterations(); });
    }

    double finalContinuityResidual() const override {
        return withSolver([](const Solver& s) { return s.finalContinuityResidual(); });
    }
    double finalNormalizedContinuityResidual() const override {
        return withSolver([](const Solver& s) { return s.finalNormalizedContinuityResidual(); });
    }
    std::array<double, 3> finalMomentumResiduals() const override {
        return withSolver([](const Solver& s) {
            auto r = s.finalMomentumResiduals();
            std::array<double, 3> out{};
            out[0] = r[0];
            if constexpr (Dim >= 2) out[1] = r[1];
            if constexpr (Dim >= 3) out[2] = r[2];
            return out;
        });
    }
    double finalKResidual() const override {
        return withSolver([](const Solver& s) {
            const auto* t = s.turbulence();
            return t ? t->finalKResid() : 0.0;
        });
    }
    double finalOmegaResidual() const override {
        return withSolver([](const Solver& s) {
            const auto* t = s.turbulence();
            return t ? t->finalOmegaResid() : 0.0;
        });
    }
    double finalEnergyResidual() const override {
        return withSolver([](const Solver& s) {
            const auto* e = s.energy();
            return e ? e->finalResid() : 0.0;
        });
    }
    double maxYPlus() const override {
        return withSolver([](const Solver& s) {
            const auto* t = s.turbulence();
            return t ? t->maxYPlus() : 0.0;
        });
    }
    bool hasTurbulence() const override {
        return withSolver([](const Solver& s) { return s.turbulence() != nullptr; });
    }
    bool hasEnergy() const override {
        return withSolver([](const Solver& s) { return s.energy() != nullptr; });
    }

    SolutionSnapshot capture() const override {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_solver && m_solverMesh == m_mesh && m_velocity && m_pressure) {
            SolutionSnapshot state = snapshotFields();
            if (const auto* turb = m_solver->turbulence()) {
                cfd::field_utils::fillTurbulence<Dim>(*turb, state.turbulence, state.cells);
            }
            if (const auto* energyModel = m_solver->energy()) {
                state.energy.valid = true;
                cfd::field_utils::copyFromField<Dim>(energyModel->temperature(),
                                                     state.energy.temperature);
            }
            // Residual normalization state + last scaled values, so a
            // continued run keeps the same scaling after restore.
            state.hasResidRefs = (m_solver->contRefSamples() + m_solver->momRefSamples()) > 0;
            if (state.hasResidRefs) {
                state.contResidRef = m_solver->contResidRef();
                const auto& mref = m_solver->momResidRef();
                for (std::size_t d = 0; d < std::min<std::size_t>(Dim, 3); ++d)
                    state.momResidRef[d] = mref[d];
                state.kResidRef = m_solver->kResidRef();
                state.omegaResidRef = m_solver->omegaResidRef();
                state.energyResidRef = m_solver->energyResidRef();
                state.contRefSamples = m_solver->contRefSamples();
                state.momRefSamples = m_solver->momRefSamples();
                state.turbRefSamples = m_solver->turbRefSamples();
                state.energyRefSamples = m_solver->energyRefSamples();
            }
            state.hasLastResid = true;
            state.lastCont = m_solver->lastContResidScaled();
            {
                const auto moms = m_solver->finalMomentumResiduals();
                if constexpr (Dim >= 1) state.lastMomU = moms[0];
                if constexpr (Dim >= 2) state.lastMomV = moms[1];
                if constexpr (Dim >= 3) state.lastMomW = moms[2];
            }
            state.lastK = m_solver->lastKResidScaled();
            state.lastOmega = m_solver->lastOmegaResidScaled();
            state.lastEnergy = m_solver->lastEnergyResidScaled();
            if (m_transientRun) {
                state.transientValid = m_solver->hasTransientState();
                state.time = m_solver->currentTime();
                state.dt = m_solver->currentDt();
                state.dtPrev = m_solver->currentDtPrev();
                state.step = m_solver->currentStep();
                if (state.transientValid) {
                    const auto& vnm1 = m_solver->velocityNM1();
                    bool complete = vnm1.size() == m_mesh->nCells();
                    if constexpr (Dim >= 2) {
                        complete = complete && vnm1[1].size() == m_mesh->nCells();
                    }
                    if constexpr (Dim >= 3) {
                        complete = complete && vnm1[2].size() == m_mesh->nCells();
                    }
                    if (complete) {
                        state.hasVelocityHistory = true;
                        state.velocityNM1.resize(Dim);
                        for (std::size_t d = 0; d < Dim; ++d) {
                            state.velocityNM1[d].assign(vnm1[d].values().begin(),
                                                       vnm1[d].values().begin() + m_mesh->nCells());
                        }
                    }
                    if (m_solver->turbulence()) {
                        const auto& kn = m_solver->kNM1();
                        const auto& on = m_solver->omegaNM1();
                        if (kn.size() == m_mesh->nCells() && on.size() == m_mesh->nCells()) {
                            state.turbulence.hasHistory = true;
                            state.turbulence.kNM1.assign(kn.values().begin(), kn.values().end());
                            state.turbulence.omegaNM1.assign(on.values().begin(), on.values().end());
                        }
                    }
                    if (m_solver->energy()) {
                        const auto& tnm1 = m_solver->temperatureNM1();
                        if (tnm1.size() == m_mesh->nCells()) {
                            state.energy.hasHistory = true;
                            state.energy.temperatureNM1.assign(tnm1.values().begin(), tnm1.values().end());
                        }
                    }
                }
            }
            return state;
        }
        return m_state;
    }

    std::shared_ptr<const RenderMesh> buildResult(
        const std::shared_ptr<const RenderMesh>& base,
        const SolutionSnapshot& state,
        const CaseSettings& settings,
        const std::vector<PatchBC>& bcs) const override {
        if (!base || !state.hasFields() || state.cells != m_mesh->nCells()) return nullptr;
        return buildResultMesh<Dim>(base, *m_mesh, state, settings, bcs);
    }

    void exportVtu(const std::string& path, const SolutionSnapshot& state) const override {
        if (!state.hasFields() || state.cells != m_mesh->nCells()) return;

        Scalar pressure(*m_mesh, 0.0);
        cfd::field_utils::copyToField<Dim>(state.pressure, pressure);

        std::array<Scalar, Dim> velocity;
        std::array<const Scalar*, Dim> velocityPtrs{};
        for (std::size_t d = 0; d < Dim; ++d) {
            velocity[d] = Scalar(*m_mesh, 0.0);
            // copy state.velocity[d] into velocity[d]
            cfd::field_utils::copyToField<Dim>(state.velocity[d], velocity[d]);
            velocityPtrs[d] = &velocity[d];
        }

        Scalar kField, omegaField, nutField;
        const Scalar* kPtr = nullptr;
        const Scalar* omegaPtr = nullptr;
        const Scalar* nutPtr = nullptr;
        if (state.hasTurbulence()) {
            kField = Scalar(*m_mesh, 0.0);
            omegaField = Scalar(*m_mesh, 0.0);
            nutField = Scalar(*m_mesh, 0.0);
            cfd::field_utils::scatterTurbulence<Dim>(state.turbulence, kField, omegaField, nutField);
            kPtr = &kField;
            omegaPtr = &omegaField;
            nutPtr = &nutField;
        }

        Scalar temperatureField;
        const Scalar* temperaturePtr = nullptr;
        if (state.energy.matches(m_mesh->nCells())) {
            temperatureField = Scalar(*m_mesh, 0.0);
            cfd::field_utils::copyToField<Dim>(state.energy.temperature, temperatureField);
            temperaturePtr = &temperatureField;
        }

        fvm::VTKXMLWriter<Dim>::writeWithVelocity(path, *m_mesh, pressure, velocityPtrs,
                                                  "pressure", kPtr, omegaPtr, nutPtr,
                                                  temperaturePtr);
    }

    void exportTurbulence(const std::string& path,
                          const SolutionSnapshot& state) const override {
        if (!state.hasTurbulence()) return;
        Scalar kField(*m_mesh, 0.0);
        Scalar omegaField(*m_mesh, 0.0);
        Scalar nutField(*m_mesh, 0.0);
        cfd::field_utils::scatterTurbulence<Dim>(state.turbulence, kField, omegaField, nutField);
        fvm::VTKXMLWriter<Dim>::writeTurbulence(path, *m_mesh, kField, omegaField, nutField);
    }

    std::string outputExtension() const override {
        if (!m_mesh) return ".vtu";
        if (m_mesh->isUnstructured()) return ".vtu";
        return m_mesh->isUniform() ? ".vti" : ".vtr";
    }

private:
    // (Re)allocate velocity/pressure fields only when the mesh or cell count
    // changes. Otherwise reuse the existing buffers and let assign() overwrite
    // values in place. Avoids repeated heap traffic on every initialize /
    // re-run of the same mesh.
    void ensureFields() {
        const std::size_t n = m_mesh->nCells();
        if (!m_velocity || m_velocity->size() != n) {
            m_velocity = std::make_shared<Velocity>(*m_mesh, 0.0);
        }
        if (!m_pressure || m_pressure->size() != n) {
            m_pressure = std::make_shared<Scalar>(*m_mesh, 0.0);
        }
    }

    void seedFields(const SolutionSnapshot& state) {
        ensureFields();
        cfd::field_utils::copyVelocityToVectorField<Dim>(state.velocity, *m_velocity);
        cfd::field_utils::copyToField<Dim>(state.pressure, *m_pressure);
    }

    SolutionSnapshot snapshotFields() const {
        SolutionSnapshot state;
        state.dim = static_cast<int>(Dim);
        state.cells = m_mesh->nCells();
        cfd::field_utils::copyVelocityFromVectorField<Dim>(*m_velocity, state.velocity);
        cfd::field_utils::copyFromField<Dim>(*m_pressure, state.pressure);
        return state;
    }

    void configureBoundaryConditions(Solver& solver,
                                    const std::vector<PatchBC>& bcs) {
    for (const auto& pbc : bcs) {
        auto it = m_mesh->boundaryGroups().find(pbc.patchName);
        if (it == m_mesh->boundaryGroups().end()) {
            // Fall back to a case-insensitive, whitespace-trimmed match so a
            // saved patch name that differs only in casing/spacing still binds.
            std::string needle = pbc.patchName;
            // trim + lowercase
            auto trimLower = [](std::string s) {
                auto notSpace = [](unsigned char c){ return !std::isspace(c); };
                s.erase(s.begin(), std::find_if(s.begin(), s.end(), notSpace));
                s.erase(std::find_if(s.rbegin(), s.rend(), notSpace).base(), s.end());
                std::transform(s.begin(), s.end(), s.begin(),
                               [](unsigned char c){ return static_cast<char>(std::tolower(c)); });
                return s;
            };
            const std::string key = trimLower(needle);
            for (const auto& kv : m_mesh->boundaryGroups()) {
                if (trimLower(kv.first) == key) { it = m_mesh->boundaryGroups().find(kv.first); break; }
            }
        }
        if (it == m_mesh->boundaryGroups().end()) {
            std::cerr << "  BC: patch '" << pbc.patchName << "' not found in mesh boundary groups (skipped)\n";
            continue;
        }
        const std::vector<std::size_t>& faces = it->second;
        std::string typeStr;
            switch (pbc.type) {
                case BCType::VelocityInlet: typeStr = "inlet"; break;
                case BCType::PressureOutlet: typeStr = "pressure_outlet"; break;
                case BCType::Outlet: typeStr = "outlet"; break;
                case BCType::WallNoSlip: typeStr = "wall"; break;
                case BCType::SlipWall: typeStr = "slip_wall"; break;
                case BCType::Symmetry: typeStr = "symmetry"; break;
                case BCType::MovingWall: typeStr = "moving_wall"; break;
            }
            if (pbc.type == BCType::PressureOutlet) {
                solver.setPressureOutletOnFacesWithBackflow(
                    faces, pbc.pressure, pbc.suppressBackflow, pbc.backflowU,
                    pbc.backflowV, pbc.backflowW, pbc.backflowK, pbc.backflowOmega);
            } else if (usesNormalVelocity(pbc)) {
                solver.setVelocityInletNormalOnFaces(faces, pbc.normalVelocity);
            } else {
                const bool slip = (pbc.type == BCType::SlipWall ||
                                   pbc.type == BCType::Symmetry);
                solver.setVelocityBCOnFacesWithSlip(faces, typeStr, pbc.u, pbc.v,
                                                   pbc.w, slip, pbc.pressure);
            }
            if (pbc.temperature.has_value() && pbc.type != BCType::Symmetry &&
                pbc.type != BCType::Outlet && pbc.type != BCType::PressureOutlet) {
                solver.setTemperatureOnFaces(faces, *pbc.temperature);
            }
        }
    }

    void queueRestartState(Solver& solver, const SolutionSnapshot& restart,
                           const CaseSettings& settings, std::size_t expectedCells,
                           int steadyIteration = 0, double steadyCont = 0.0,
                           double steadyMom = 0.0) {
        if (!(restart.hasFields() || restart.hasTurbulence() || restart.hasEnergy() ||
              (settings.transient.enabled && restart.transientValid) ||
              restart.hasResidRefs || restart.hasLastResid ||
              steadyIteration > 0)) return;
        typename Solver::RestartState rs;
        if (steadyIteration > 0) {
            rs.hasSteady = true;
            rs.steadyIteration = steadyIteration;
            rs.steadyCont = steadyCont;
            rs.steadyMom = steadyMom;
        }
        if (restart.hasFields() && restart.cells == expectedCells) {
            bool velocitySizesOk = true;
            for (std::size_t d = 0; d < Dim; ++d) {
                if (restart.velocity[d].size() != expectedCells) { velocitySizesOk = false; break; }
            }
            if (velocitySizesOk && restart.pressure.size() == expectedCells) {
                rs.hasVelocity = true;
                for (std::size_t d = 0; d < Dim; ++d) rs.velocity[d] = restart.velocity[d];
                rs.pressure = restart.pressure;
            }
        }
        if (restart.hasTurbulence() && restart.turbulence.matches(expectedCells)) {
            rs.hasTurbulence = true;
            rs.k = restart.turbulence.k;
            rs.omega = restart.turbulence.omega;
            rs.nut = restart.turbulence.nut;
        }
        if (restart.energy.matches(expectedCells)) {
            rs.hasTemperature = true;
            rs.temperature = restart.energy.temperature;
        }
        if (settings.transient.enabled && restart.transientValid) {
            rs.hasTransient = true;
            rs.time = restart.time;
            rs.dt = restart.dt;
            rs.dtPrev = restart.dtPrev;
            rs.step = restart.step;
            if (restart.hasVelocityHistorySized()) {
                rs.hasVelocityHistory = true;
                for (std::size_t d = 0; d < Dim; ++d)
                    rs.velocityNM1[d] = restart.velocityNM1[d];
            }
            if (restart.hasTurbulenceHistory()) {
                rs.hasTurbulenceHistory = true;
                rs.kNM1 = restart.turbulence.kNM1;
                rs.omegaNM1 = restart.turbulence.omegaNM1;
            }
            if (restart.hasEnergyHistory()) {
                rs.hasTemperatureHistory = true;
                rs.temperatureNM1 = restart.energy.temperatureNM1;
            }
        }
        if (restart.hasResidRefs) {
            rs.hasResidRefs = true;
            rs.contResidRef = restart.contResidRef;
            rs.momResidRef = restart.momResidRef;
            rs.kResidRef = restart.kResidRef;
            rs.omegaResidRef = restart.omegaResidRef;
            rs.energyResidRef = restart.energyResidRef;
            rs.contRefSamples = restart.contRefSamples;
            rs.momRefSamples = restart.momRefSamples;
            rs.turbRefSamples = restart.turbRefSamples;
            rs.energyRefSamples = restart.energyRefSamples;
        }
        if (restart.hasLastResid) {
            rs.hasLastResid = true;
            rs.lastCont = restart.lastCont;
            rs.lastMomU = restart.lastMomU;
            rs.lastMomV = restart.lastMomV;
            rs.lastMomW = restart.lastMomW;
            rs.lastK = restart.lastK;
            rs.lastOmega = restart.lastOmega;
            rs.lastEnergy = restart.lastEnergy;
        }
        solver.setRestartState(std::move(rs));
    }

// fillTurbulence now lives in cfd::field_utils.

    // Calls `fn` with the live solver, holding the session mutex only long
    // enough to take a reference. Returns a value-initialised result when no
    // solver exists (false/0/0.0), which is what every caller expects.
    template<typename Fn>
    std::invoke_result_t<Fn, Solver&> withSolver(Fn&& fn) const {
        using Result = std::invoke_result_t<Fn, Solver&>;
        std::shared_ptr<Solver> solver;
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            solver = m_solver;
        }
        if constexpr (std::is_void_v<Result>) {
            if (solver) fn(*solver);
        } else {
            if (!solver) return Result{};
            return fn(*solver);
        }
    }

    std::shared_ptr<const fvm::Mesh<Dim>> m_mesh;
    std::shared_ptr<Velocity> m_velocity;
    std::shared_ptr<Scalar> m_pressure;

    std::shared_ptr<Solver> m_solver;
    std::shared_ptr<const fvm::Mesh<Dim>> m_solverMesh;
    bool m_transientRun = false;
    // Freestream turbulence set by initialize(); defaults match the solver's.
    double m_freestreamK = 1e-3;
    double m_freestreamOmega = 1.0;
    // Initial temperature set by initialize(); uniform-seed fallback for
    // startRun when the restart snapshot carries no energy state.
    double m_initialTemperature = 300.0;

    SolutionSnapshot m_state;
    mutable std::mutex m_mutex;
};

}

std::unique_ptr<ICfdSession> makeSession(const MeshLoadResult& mesh) {
    if (mesh.mesh3) return std::make_unique<CfdSession<3>>(mesh.mesh3);
    if (mesh.mesh2) return std::make_unique<CfdSession<2>>(mesh.mesh2);
    return nullptr;
}

} // namespace cfd
