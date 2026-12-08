#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/Types.h"
#include "fvm/ScalarTransport.h"
#include "fvm/SIMPLETypes.h"
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace fvm {

// Passive temperature transport: solves
//   dT/dt + u . grad(T) = div(alpha_eff grad T),
//   alpha_eff = alphaThermal + max(nut, 0) / Pr_t   (nut term only with SST).
// Constant properties, no source terms, no feedback into momentum.
template<std::size_t Dim>
class EnergyModel {
public:
    struct Config {
        double alphaThermal = 0.01; // k_cond / (rho * cp)
        double alphaT = 0.9;        // under-relaxation
        double prt = 0.85;          // turbulent Prandtl number (fixed in v1)
        cfd::AmgSettings amgConfig = cfd::AmgSettings::momentumDefaults();
        int amgCycles = 1;
        double amgMaxResidual = 0.1;
        fvm::SlopeLimiterConfig limiter;
    };

    EnergyModel(const Mesh<Dim>& mesh, Config config);
    void initialize(const Field<Dim>& initial);
    void setBoundaryConditions(const std::vector<FaceVelocityBC>& faceBCs);

    void solveIteration(const VectorField<Dim>& velocity,
                        ConvectionScheme scheme,
                        const Field<Dim>* nut);
    void solveIterationTransient(const VectorField<Dim>& velocity,
                                 ConvectionScheme scheme,
                                 double dt,
                                 double dtPrev,
                                 TimeScheme timeScheme,
                                 const Field<Dim>& old,
                                 const Field<Dim>* oldPrev,
                                 const Field<Dim>* nut);

    const Field<Dim>& temperature() const { return temperature_; }
    Field<Dim>& temperature() { return temperature_; }
    // Re-apply Dirichlet values + BC-bounds clamp (restart parity with SST).
    void clampFields();
    double finalResid() const { return residual_; }
    double alphaThermal() const { return config_.alphaThermal; }
    double prt() const { return config_.prt; }

private:
    // Effective clamp bounds: Dirichlet extremes widened by the current
    // field extrema (maximum principle over boundary + initial data).
    void effectiveBounds_(double& lo, double& hi) const {
        lo = clampLo_;
        hi = clampHi_;
        for (std::size_t i = 0; i < temperature_.size(); ++i) {
            const double v = temperature_[i];
            if (!std::isfinite(v)) continue;
            lo = std::min(lo, v);
            hi = std::max(hi, v);
        }
        if (lo > hi) { // no Dirichlet faces and empty field: clamp off
            lo = -std::numeric_limits<double>::max();
            hi = std::numeric_limits<double>::max();
        }
    }

    static typename ScalarTransport<Dim>::Config transportConfig_(const Config& c) {
        return typename ScalarTransport<Dim>::Config{c.amgConfig, c.amgCycles,
                                                     c.amgMaxResidual, c.limiter, "energy"};
    }

    double solveCommon_(const VectorField<Dim>& velocity,
                        ConvectionScheme scheme,
                        double dt, double dtPrev, TimeScheme timeScheme,
                        const Field<Dim>* old, const Field<Dim>* oldPrev,
                        const Field<Dim>* nut);

    const Mesh<Dim>& mesh_;
    Config config_;
    ScalarTransport<Dim> transport_;
    Field<Dim> temperature_;
    std::vector<FaceVelocityBC> faceBCs_;
    std::vector<char> bcMask_;
    std::vector<double> bcVals_;
    // Maximum-principle clamp from the Dirichlet values (off when no mask).
    double clampLo_ = -std::numeric_limits<double>::max();
    double clampHi_ = std::numeric_limits<double>::max();
    double residual_ = 0.0;
};

extern template class EnergyModel<2>;
extern template class EnergyModel<3>;

} // namespace fvm
