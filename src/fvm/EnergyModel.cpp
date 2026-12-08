#include "fvm/EnergyModel.h"

#include <algorithm>
#include <limits>

namespace fvm {

template<std::size_t Dim>
EnergyModel<Dim>::EnergyModel(const Mesh<Dim>& mesh, Config config)
    : mesh_(mesh),
      config_(config),
      transport_(mesh, transportConfig_(config)),
      temperature_(mesh, 0.0),
      bcMask_(mesh.nCells(), 0),
      bcVals_(mesh.nCells(), 0.0) {}

template<std::size_t Dim>
void EnergyModel<Dim>::initialize(const Field<Dim>& initial) {
    const std::size_t n = mesh_.nCells();
    for (std::size_t i = 0; i < n && i < initial.size(); ++i) temperature_[i] = initial[i];
    residual_ = 0.0;
}

template<std::size_t Dim>
void EnergyModel<Dim>::setBoundaryConditions(const std::vector<FaceVelocityBC>& faceBCs) {
    faceBCs_ = faceBCs;
    const std::size_t n = mesh_.nCells();
    bcMask_.assign(n, 0);
    bcVals_.assign(n, 0.0);
    clampLo_ = std::numeric_limits<double>::max();
    clampHi_ = -std::numeric_limits<double>::max();
    for (std::size_t f = 0; f < faceBCs.size() && f < mesh_.nFaces(); ++f) {
        const auto& fb = faceBCs[f];
        // Thermal BC is orthogonal to the velocity BC type: any patch with a
        // temperature is Dirichlet, except Symmetry (adiabatic by definition)
        // and outlets (zero-gradient; backflow convects interior T).
        if (!fb.temperature.has_value() || fb.type == VelocityBCType::Symmetry ||
            fb.type == VelocityBCType::Outlet || fb.type == VelocityBCType::PressureOutlet)
            continue;
        const std::size_t owner = mesh_.owner(f);
        bcMask_[owner] = 1;
        bcVals_[owner] = *fb.temperature;
        clampLo_ = std::min(clampLo_, *fb.temperature);
        clampHi_ = std::max(clampHi_, *fb.temperature);
    }
    if (clampLo_ > clampHi_) { // no Dirichlet faces: clamp off
        clampLo_ = -std::numeric_limits<double>::max();
        clampHi_ = std::numeric_limits<double>::max();
    }
}

template<std::size_t Dim>
double EnergyModel<Dim>::solveCommon_(const VectorField<Dim>& velocity,
                                      ConvectionScheme scheme,
                                      double dt, double dtPrev, TimeScheme timeScheme,
                                      const Field<Dim>* old, const Field<Dim>* oldPrev,
                                      const Field<Dim>* nut) {
    const std::size_t n = mesh_.nCells();
    Field<Dim> diffCoeff(mesh_, 0.0);
    Field<Dim> zeroSource(mesh_, 0.0);
    for (std::size_t i = 0; i < n; ++i) {
        double d = config_.alphaThermal;
        if (nut != nullptr) d += std::max((*nut)[i], 0.0) / config_.prt;
        diffCoeff[i] = d;
    }

    typename ScalarTransport<Dim>::Inputs inputs;
    inputs.diffCoeff = &diffCoeff;
    inputs.source = &zeroSource;
    inputs.diagCoeff = nullptr;
    inputs.bcMask = &bcMask_;
    inputs.bcVals = &bcVals_;
    inputs.faceBCs = &faceBCs_;
    inputs.scheme = scheme;
    inputs.underRelax = config_.alphaT;
    effectiveBounds_(inputs.clampLo, inputs.clampHi);
    return transport_.solve(temperature_, velocity, inputs, dt, dtPrev, timeScheme, old, oldPrev);
}

template<std::size_t Dim>
void EnergyModel<Dim>::clampFields() {
    double lo = 0.0, hi = 0.0;
    effectiveBounds_(lo, hi);
    transport_.clamp(temperature_, lo, hi, bcMask_, bcVals_);
}

template<std::size_t Dim>
void EnergyModel<Dim>::solveIteration(const VectorField<Dim>& velocity,
                                      ConvectionScheme scheme,
                                      const Field<Dim>* nut) {
    residual_ = solveCommon_(velocity, scheme, 0.0, 0.0, TimeScheme::Euler, nullptr, nullptr, nut);
}

template<std::size_t Dim>
void EnergyModel<Dim>::solveIterationTransient(const VectorField<Dim>& velocity,
                                               ConvectionScheme scheme,
                                               double dt,
                                               double dtPrev,
                                               TimeScheme timeScheme,
                                               const Field<Dim>& old,
                                               const Field<Dim>* oldPrev,
                                               const Field<Dim>* nut) {
    residual_ = solveCommon_(velocity, scheme, dt, dtPrev, timeScheme, &old, oldPrev, nut);
}

template class EnergyModel<2>;
template class EnergyModel<3>;

} // namespace fvm
