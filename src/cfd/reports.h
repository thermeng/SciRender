#pragma once
// Boundary reports for CFD meshes: force, force coefficients, surface
// integrals and simple statistics over named boundary patches.
//
// Pure CPU: mesh + solution snapshot + case settings in, named values out.
// The UI, a future CLI and the tests share this module; add a new report by
// extending ReportType and its value block in evaluateReports, not by
// touching callers. Scalar reports resolve spec.field through the snapshot
// field registry (reportFieldCatalog).

#include "cfd/cfd_types.h"
#include "cfd/solution_state.h"
#include "mesh/Mesh.h"

#include <glm/vec3.hpp>

#include <cstddef>
#include <string>
#include <vector>

namespace cfd {

enum class ReportType {
    Force,             // pressure + viscous + total force vector on the patches
    PressureForce,     // pressure part of the force vector
    ViscousForce,      // wall-shear part of the force vector
    Moment,            // moment of the total force about momentCenter
    ForceCoefficients, // Cd, Cl, Cs and pitching moment coefficient
    SurfaceIntegral,   // integral of a scalar over the patch area
    Area,              // total patch area
    AreaAverage,       // area-weighted mean of a scalar
    Average,           // plain mean of the face values
    Sum,               // plain sum of the face scalar values
    MinMax,            // minimum and maximum face scalar value
    MassFlow,          // rho * integral of U.n over the patches (kg/s)
    VolumeFlow         // integral of U.n over the patches (m^3/s)
};

// Scalar fields reports can consume, resolved against the solution
// snapshot. `name` is the canonical key stored in ReportSpec; `label` is
// the display text (identical to name in v1). Adding a solver field to
// reports = one catalog row + snapshot storage.
struct ReportFieldInfo {
    std::string name;
    std::string label;
};

const char* reportTypeName(ReportType t);
const std::vector<ReportFieldInfo>& reportFieldCatalog();

// Reference values follow the usual CFD force-coefficient convention:
//   C = F / (0.5 * rhoRef * uRef^2 * aRef),   Cm = M / (... * lRef)
// aRef = 0 or lRef = 0 means "derive from the selected patches / bbox".
struct ReportSpec {
    std::string name;
    ReportType type = ReportType::Force;
    std::vector<std::string> patches; // empty = every boundary face
    std::string field = "pressure";   // reportFieldCatalog() name; unknown reads NaN
    double rhoRef = 1.0;
    double uRef = 1.0;
    double aRef = 0.0;
    double lRef = 0.0;
    // Frame: x downstream (drag), y cross-flow (lift — in-plane for 2D XY
    // meshes), z spanwise (side; moment axis for Cm).
    glm::dvec3 dragDir{1.0, 0.0, 0.0};
    glm::dvec3 liftDir{0.0, 1.0, 0.0};
    glm::dvec3 sideDir{0.0, 0.0, 1.0};
    glm::dvec3 momentCenter{0.0};
};

struct ReportValue {
    std::string label;
    double value = 0.0;
};

struct ReportSample {
    std::string specName;
    int iteration = 0;
    double time = 0.0;
    std::vector<ReportValue> values;
};

// Prescribed wall velocity of a patch (zero for a no-slip wall, the moving
// wall's own velocity otherwise). Unknown patches are treated as at rest.
glm::dvec3 patchWallVelocity(const std::vector<PatchBC>& bcs, const std::string& patch);

// One sample per spec. Returns an empty vector when the snapshot has no
// fields or does not match the mesh; missing data (e.g. turbulence on a
// laminar run) yields NaN values rather than dropping the sample.
template<std::size_t Dim>
std::vector<ReportSample> evaluateReports(const fvm::Mesh<Dim>& mesh,
                                          const SolutionSnapshot& state,
                                          const CaseSettings& settings,
                                          const std::vector<ReportSpec>& specs,
                                          const std::vector<PatchBC>& patchBCs = {},
                                          int iteration = 0, double time = 0.0);

extern template std::vector<ReportSample> evaluateReports<2>(
    const fvm::Mesh<2>&, const SolutionSnapshot&, const CaseSettings&,
    const std::vector<ReportSpec>&, const std::vector<PatchBC>&, int, double);
extern template std::vector<ReportSample> evaluateReports<3>(
    const fvm::Mesh<3>&, const SolutionSnapshot&, const CaseSettings&,
    const std::vector<ReportSpec>&, const std::vector<PatchBC>&, int, double);

} // namespace cfd
