#pragma once

#include "cfd/cfd_mesh_adapter.h"
#include "cfd/cfd_types.h"
#include "cfd/convergence_policy.h"
#include "cfd/solution_state.h"

#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <array>

namespace cfd {

// Initial condition entered in the Initialize dialog.
struct InitConditions {
    double ux = 0.0, uy = 0.0, uz = 0.0;
    double pressure = 0.0;
    double k = 1e-3;
    double omega = 1.0;
    double temperature = 300.0;
};

// Dimension-free view of a solver's termination status.
enum class SessionStatus {
    Idle,
    NotConverged,
    Converged,
    Completed,
    Aborted,
    Cancelled
};

// Callbacks a run may publish.
//
// `iteration` is invoked from the solver thread for the residual table.
// `frame` is invoked from the solver thread once per transient time step with a
// complete snapshot (velocity, pressure and turbulence already copied), so the
// consumer never reaches back into the solver.
struct RunHooks {
    std::function<void(int, double, double)> iteration;
    std::function<void(const SolutionSnapshot&)> frame;
};

// A solver bound to one mesh, at one dimension.
//
// The controller owns a single ICfdSession and never sees SIMPLE<2> or
// SIMPLE<3>. Everything that needs the compile-time dimension lives behind
// this interface: field storage, the solver, restart payloads and the result
// exporter. The interface is virtual only at coarse boundaries (start/stop,
// capture, build, export) — never inside an iteration.
class ICfdSession {
public:
    virtual ~ICfdSession() = default;

    virtual int dim() const = 0;
    virtual std::size_t cells() const = 0;

    // Drops the solver and all state, keeping the mesh.
    virtual void clear() = 0;

    // Installs a loaded state. An empty snapshot clears the fields; a snapshot
    // whose dimension or cell count does not match the mesh is rejected.
    virtual bool setState(const SolutionSnapshot& state, std::string& error) = 0;

    // Zero/initial fields for the loaded mesh, returned as a snapshot.
    virtual SolutionSnapshot initialize(const InitConditions& ic,
                                        const CaseSettings& settings) = 0;

    // Prepares fields and a solver for a run. The `restart` snapshot (may be
    // empty) seeds the fields and the transient clock. Returns false without
    // changing the state when the run cannot be started (e.g. it is already at
    // the configured end time).
    virtual bool startRun(const CaseSettings& settings,
                          const std::vector<PatchBC>& bcs,
                          const SolutionSnapshot& restart,
                          const RunHooks& hooks,
                          std::string& error,
                          int steadyIteration = 0,
                          double steadyCont = 0.0,
                          double steadyMom = 0.0) = 0;

    // Blocking solve; called on the controller's worker future.
    virtual void solve() = 0;

    virtual void requestCancel() = 0;
    virtual void requestPause() = 0;
    virtual void requestResume() = 0;
    virtual void requestStep() = 0;
    virtual bool isPaused() const = 0;
    virtual bool isPausedSettled() const = 0;
    virtual int currentStep() const = 0;
    virtual double currentTime() const = 0;
    virtual SessionStatus status() const = 0;
    virtual int lastIterations() const = 0;
    // Apply a new stopping policy to the active run. Only safe to call when the
    // solver is paused at a settled step boundary; the solver applies it on the
    // next iteration/time step. Returns false if the policy cannot be applied
    // (e.g. no active solver).
    virtual bool updateStoppingPolicy(const ResolvedStoppingPolicy& policy) = 0;
    // Raw continuity residual (the mass imbalance the pressure correction must
    // remove). Not the value the tolerance is compared against.
    virtual double finalContinuityResidual() const = 0;
    // Scaled continuity residual as printed in the iteration table; this is
    // the quantity the convergence test compares with the tolerance.
    virtual double finalNormalizedContinuityResidual() const = 0;
    // Scaled per-direction momentum linear residuals, in the same order as the
    // "x-velocity"/"y-velocity" columns of the iteration table. The summary
    // "momentum residual" is the max of these.
    virtual std::array<double, 3> finalMomentumResiduals() const = 0;
    virtual double finalKResidual() const = 0;
    virtual double finalOmegaResidual() const = 0;
    // Raw algebraic temperature residual (mirrors finalKResidual semantics);
    // 0 when energy is disabled.
    virtual double finalEnergyResidual() const = 0;
    // Largest y+ over wall-adjacent cells (low-Re SST: should be O(1)).
    // Zero when turbulence is disabled or no solver exists.
    virtual double maxYPlus() const = 0;
    virtual bool hasTurbulence() const = 0;
    virtual bool hasEnergy() const = 0;

    // Live state (solver fields if one exists, otherwise the installed state).
    // Safe to call at a pause boundary or after the run finished; it must not
    // be called while the solver is actively writing.
    virtual SolutionSnapshot capture() const = 0;

    virtual std::shared_ptr<const RenderMesh> buildResult(
        const std::shared_ptr<const RenderMesh>& base,
        const SolutionSnapshot& state,
        const CaseSettings& settings,
        const std::vector<PatchBC>& bcs) const = 0;

    virtual void exportVtu(const std::string& path, const SolutionSnapshot& state) const = 0;
    virtual void exportTurbulence(const std::string& path, const SolutionSnapshot& state) const = 0;
    // ".vtu" for unstructured meshes, ".vti"/".vtr" for structured ones.
    virtual std::string outputExtension() const = 0;
};

// Runtime dispatch: mesh3 -> CfdSession<3>, mesh2 -> CfdSession<2>.
std::unique_ptr<ICfdSession> makeSession(const MeshLoadResult& mesh);

} // namespace cfd
