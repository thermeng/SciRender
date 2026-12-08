#include "cfd/reports.h"

#include <glm/geometric.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace cfd {
namespace {

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();

template<std::size_t Dim>
using Vec = std::array<double, Dim>;

struct PatchFace {
    std::size_t face = 0;
    glm::dvec3 wallVelocity{0.0};
};

template<std::size_t Dim>
std::vector<PatchFace> resolvePatchFaces(const fvm::Mesh<Dim>& mesh,
                                         const std::vector<std::string>& patches,
                                         const std::vector<PatchBC>& patchBCs) {
    std::vector<PatchFace> out;
    auto push = [&out](std::size_t f, const glm::dvec3& wv) {
        for (const auto& e : out)
            if (e.face == f) return;
        out.push_back({f, wv});
    };
    if (patches.empty()) {
        for (std::size_t f = 0; f < mesh.nFaces(); ++f)
            if (mesh.neighbor(f) == std::size_t(-1)) push(f, glm::dvec3(0.0));
        return out;
    }
    for (const auto& name : patches) {
        const auto* group = mesh.boundaryGroupFaces(name);
        if (!group) continue;
        const glm::dvec3 wv = patchWallVelocity(patchBCs, name);
        for (std::size_t f : *group) push(f, wv);
    }
    return out;
}

// Per-call field provider over the snapshot: name -> cell values.
// Missing velocity components read 0.0 (historical comp() semantics);
// every other missing/unknown field reads NaN.
struct FieldProvider {
    std::vector<double> magnitude;
    const std::vector<double>* pressure = nullptr;
    const std::vector<double>* velocity[3] = {nullptr, nullptr, nullptr};
    const std::vector<double>* k = nullptr;
    const std::vector<double>* omega = nullptr;
    const std::vector<double>* nut = nullptr;
    const std::vector<double>* temperature = nullptr;
    bool hasMagnitude = false;

    double at(const std::string& name, std::size_t cell) const {
        if (name == "pressure") return pressure ? (*pressure)[cell] : kNaN;
        if (name == "velocity [X]") return velocity[0] ? (*velocity[0])[cell] : 0.0;
        if (name == "velocity [Y]") return velocity[1] ? (*velocity[1])[cell] : 0.0;
        if (name == "velocity [Z]") return velocity[2] ? (*velocity[2])[cell] : 0.0;
        if (name == "velocity [Magnitude]") return hasMagnitude ? magnitude[cell] : 0.0;
        if (name == "k") return k ? (*k)[cell] : kNaN;
        if (name == "omega") return omega ? (*omega)[cell] : kNaN;
        if (name == "nut") return nut ? (*nut)[cell] : kNaN;
        if (name == "Temperature") return temperature ? (*temperature)[cell] : kNaN;
        return kNaN;
    }
};

inline FieldProvider buildFieldProvider(const SolutionSnapshot& s) {
    FieldProvider p;
    const std::size_t n = s.cells;
    if (s.pressure.size() == n) p.pressure = &s.pressure;
    bool anyVelocity = false;
    for (std::size_t d = 0; d < 3 && d < s.velocity.size(); ++d) {
        if (s.velocity[d].size() == n) {
            p.velocity[d] = &s.velocity[d];
            anyVelocity = true;
        }
    }
    if (anyVelocity) {
        p.hasMagnitude = true;
        p.magnitude.assign(n, 0.0);
        for (std::size_t i = 0; i < n; ++i) {
            double sum = 0.0;
            for (std::size_t d = 0; d < 3; ++d)
                if (p.velocity[d]) {
                    const double v = (*p.velocity[d])[i];
                    sum += v * v;
                }
            p.magnitude[i] = std::sqrt(sum);
        }
    }
    if (s.turbulence.matches(n)) {
        p.k = &s.turbulence.k;
        p.omega = &s.turbulence.omega;
        p.nut = &s.turbulence.nut;
    }
    if (s.energy.matches(n)) p.temperature = &s.energy.temperature;
    return p;
}

template<std::size_t Dim>
double bboxDiagonal(const fvm::Mesh<Dim>& mesh) {
    const auto& verts = mesh.vertices();
    if (verts.empty()) return 1.0;
    Vec<Dim> lo = verts.front(), hi = verts.front();
    for (const auto& v : verts)
        for (std::size_t d = 0; d < Dim; ++d) {
            lo[d] = std::min(lo[d], v[d]);
            hi[d] = std::max(hi[d], v[d]);
        }
    double sum = 0.0;
    for (std::size_t d = 0; d < Dim; ++d) sum += (hi[d] - lo[d]) * (hi[d] - lo[d]);
    const double diag = std::sqrt(sum);
    return diag > 0.0 ? diag : 1.0;
}

template<std::size_t Dim>
glm::dvec3 cellVelocity(const SolutionSnapshot& s, std::size_t cell) {
    glm::dvec3 u(0.0);
    for (std::size_t d = 0; d < Dim && d < s.velocity.size() && d < 3; ++d)
        if (cell < s.velocity[d].size()) u[static_cast<int>(d)] = s.velocity[d][cell];
    return u;
}

template<std::size_t Dim>
ReportSample evaluateOne(const fvm::Mesh<Dim>& mesh, const SolutionSnapshot& state,
                         const CaseSettings& settings, const std::vector<PatchBC>& patchBCs,
                         const ReportSpec& spec, const FieldProvider& fields,
                         int iteration, double time) {
    ReportSample sample;
    sample.specName = spec.name.empty() ? reportTypeName(spec.type) : spec.name;
    sample.iteration = iteration;
    sample.time = time;

    const std::vector<PatchFace> faces = resolvePatchFaces(mesh, spec.patches, patchBCs);
    const double mu = settings.rho * settings.nu;
    const bool needsForce = spec.type == ReportType::Force
                         || spec.type == ReportType::PressureForce
                         || spec.type == ReportType::ViscousForce
                         || spec.type == ReportType::Moment
                         || spec.type == ReportType::ForceCoefficients;
    const bool needsFlux = spec.type == ReportType::MassFlow
                        || spec.type == ReportType::VolumeFlow;

    double area = 0.0;
    double scalarIntegral = 0.0;
    double scalarSum = 0.0;
    double scalarMin = std::numeric_limits<double>::infinity();
    double scalarMax = -std::numeric_limits<double>::infinity();
    double flux = 0.0;
    glm::dvec3 pressureForce(0.0), viscousForce(0.0), moment(0.0);

    for (const auto& pf : faces) {
        const std::size_t f = pf.face;
        const std::size_t owner = mesh.owner(f);
        if (owner >= state.cells) continue;
        const double a = mesh.faceArea(f);
        const glm::dvec3 n(mesh.faceNormal(f)[0], mesh.faceNormal(f)[1],
                          Dim > 2 ? mesh.faceNormal(f)[2] : 0.0);
        const glm::dvec3 xf(mesh.faceCenter(f)[0], mesh.faceCenter(f)[1],
                           Dim > 2 ? mesh.faceCenter(f)[2] : 0.0);

        area += a;
        const double val = fields.at(spec.field, owner);
        scalarIntegral += val * a;
        scalarSum += val;
        scalarMin = std::min(scalarMin, val);
        scalarMax = std::max(scalarMax, val);

        const glm::dvec3 uCell = cellVelocity<Dim>(state, owner);
        if (needsFlux) flux += glm::dot(uCell, n) * a;

        if (!needsForce) continue;

        const glm::dvec3 xc(mesh.cellCenter(owner)[0], mesh.cellCenter(owner)[1],
                            Dim > 2 ? mesh.cellCenter(owner)[2] : 0.0);
        const double p = owner < state.pressure.size() ? state.pressure[owner] : 0.0;

        // Pressure pushes the boundary along its outward fluid normal.
        const glm::dvec3 dFp = p * n * a;
        // First-order wall shear: the tangential velocity difference between
        // the cell and the wall over the normal distance. Exact for a linear
        // profile, approximate near a no-slip wall (documented v1 limit).
        glm::dvec3 rel = uCell - pf.wallVelocity;
        rel -= n * glm::dot(rel, n);
        double d = std::abs(glm::dot(xf - xc, n));
        if (!(d > 1e-12)) d = 1e-12;
        const glm::dvec3 dFv = mu * a / d * rel;

        pressureForce += dFp;
        viscousForce += dFv;
        moment += glm::cross(xf - spec.momentCenter, dFp + dFv);
    }

    auto value = [&sample](const char* label, double v) {
        sample.values.push_back({label, v});
    };
    const glm::dvec3 totalForce = pressureForce + viscousForce;

    switch (spec.type) {
    case ReportType::Force:
        value("Fp_x", pressureForce.x); value("Fp_y", pressureForce.y); value("Fp_z", pressureForce.z);
        value("Fv_x", viscousForce.x);   value("Fv_y", viscousForce.y);   value("Fv_z", viscousForce.z);
        value("F_x", totalForce.x);      value("F_y", totalForce.y);      value("F_z", totalForce.z);
        value("F_mag", glm::length(totalForce));
        break;
    case ReportType::PressureForce:
        value("Fp_x", pressureForce.x); value("Fp_y", pressureForce.y); value("Fp_z", pressureForce.z);
        value("Fp_mag", glm::length(pressureForce));
        break;
    case ReportType::ViscousForce:
        value("Fv_x", viscousForce.x); value("Fv_y", viscousForce.y); value("Fv_z", viscousForce.z);
        value("Fv_mag", glm::length(viscousForce));
        break;
    case ReportType::Moment:
        value("M_x", moment.x); value("M_y", moment.y); value("M_z", moment.z);
        value("M_mag", glm::length(moment));
        break;
    case ReportType::ForceCoefficients: {
        const double q = 0.5 * spec.rhoRef * spec.uRef * spec.uRef;
        const double refArea = spec.aRef > 0.0 ? spec.aRef : area;
        const double refLen = spec.lRef > 0.0 ? spec.lRef : bboxDiagonal(mesh);
        const double denom = q * refArea;
        const bool ok = denom > 0.0 && std::isfinite(denom);
        value("Cd", ok ? glm::dot(totalForce, spec.dragDir) / denom : kNaN);
        value("Cl", ok ? glm::dot(totalForce, spec.liftDir) / denom : kNaN);
        value("Cs", ok ? glm::dot(totalForce, spec.sideDir) / denom : kNaN);
        value("Cm", ok && refLen > 0.0 ? glm::dot(moment, spec.sideDir) / (denom * refLen) : kNaN);
        break;
    }
    case ReportType::SurfaceIntegral:
        value("integral", scalarIntegral);
        break;
    case ReportType::Area:
        value("area", area);
        break;
    case ReportType::AreaAverage:
        value("average", area > 0.0 ? scalarIntegral / area : kNaN);
        break;
    case ReportType::Average:
        value("average", faces.empty() ? kNaN : scalarSum / static_cast<double>(faces.size()));
        break;
    case ReportType::Sum:
        value("sum", scalarSum);
        break;
    case ReportType::MinMax:
        value("min", faces.empty() ? kNaN : scalarMin);
        value("max", faces.empty() ? kNaN : scalarMax);
        break;
    case ReportType::MassFlow:
        value("mdot", settings.rho * flux);
        break;
    case ReportType::VolumeFlow:
        value("Q", flux);
        break;
    }
    return sample;
}

} // namespace

const char* reportTypeName(ReportType t) {
    switch (t) {
    case ReportType::Force: return "Force";
    case ReportType::PressureForce: return "Pressure Force";
    case ReportType::ViscousForce: return "Viscous Force";
    case ReportType::Moment: return "Moment";
    case ReportType::ForceCoefficients: return "Force Coefficients";
    case ReportType::SurfaceIntegral: return "Surface Integral";
    case ReportType::Area: return "Area";
    case ReportType::AreaAverage: return "Area Average";
    case ReportType::Average: return "Average";
    case ReportType::Sum: return "Sum";
    case ReportType::MinMax: return "Min/Max";
    case ReportType::MassFlow: return "Mass Flow";
    case ReportType::VolumeFlow: return "Volume Flow";
    }
    return "Report";
}

const std::vector<ReportFieldInfo>& reportFieldCatalog() {
    // Names match the Scalar page exactly: published scalars by their
    // attribute name, velocity via its derived [X]/[Y]/[Z]/[Magnitude] forms.
    static const std::vector<ReportFieldInfo> kCatalog{
        {"pressure", "pressure"},
        {"velocity [X]", "velocity [X]"},
        {"velocity [Y]", "velocity [Y]"},
        {"velocity [Z]", "velocity [Z]"},
        {"velocity [Magnitude]", "velocity [Magnitude]"},
        {"k", "k"},
        {"omega", "omega"},
        {"nut", "nut"},
        {"Temperature", "Temperature"},
    };
    return kCatalog;
}

glm::dvec3 patchWallVelocity(const std::vector<PatchBC>& bcs, const std::string& patch) {
    for (const auto& bc : bcs) {
        if (bc.patchName != patch) continue;
        if (bc.type == BCType::MovingWall) return {bc.u, bc.v, bc.w};
        return glm::dvec3(0.0);
    }
    return glm::dvec3(0.0);
}

template<std::size_t Dim>
std::vector<ReportSample> evaluateReports(const fvm::Mesh<Dim>& mesh,
                                          const SolutionSnapshot& state,
                                          const CaseSettings& settings,
                                          const std::vector<ReportSpec>& specs,
                                          const std::vector<PatchBC>& patchBCs,
                                          int iteration, double time) {
    std::vector<ReportSample> out;
    if (specs.empty() || !state.hasFields() || state.cells != mesh.nCells()) return out;
    out.reserve(specs.size());
    const FieldProvider fields = buildFieldProvider(state);
    for (const auto& spec : specs)
        out.push_back(evaluateOne(mesh, state, settings, patchBCs, spec, fields, iteration, time));
    return out;
}

template std::vector<ReportSample> evaluateReports<2>(
    const fvm::Mesh<2>&, const SolutionSnapshot&, const CaseSettings&,
    const std::vector<ReportSpec>&, const std::vector<PatchBC>&, int, double);
template std::vector<ReportSample> evaluateReports<3>(
    const fvm::Mesh<3>&, const SolutionSnapshot&, const CaseSettings&,
    const std::vector<ReportSpec>&, const std::vector<PatchBC>&, int, double);

} // namespace cfd
