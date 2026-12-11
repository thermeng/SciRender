#pragma once

// Boussinesq buoyancy source term (pure math, header-only for tests).
//
// Density variations appear only in the gravity term:
//   rho(T) = rho0 * (1 - beta * (T - Tref))
// The constant part rho0*g is absorbed into the modified pressure, so
// momentum receives only the temperature-dependent remainder per unit
// volume:  source_i = -rho * beta * (T - Tref) * g_i.
// With g = (0, -9.81, 0), hot fluid (T > Tref) gets a +Y force (rises).

#include <array>
#include <cstddef>

namespace fvm {

inline void computeBuoyancySources(double rho, double beta, double tRef,
                                   const std::array<double, 3>& gravity,
                                   const double* temperature, std::size_t n,
                                   double* out[3]) {
    for (int d = 0; d < 3; ++d) {
        double* o = out[d];
        const double coeff = -rho * beta * gravity[static_cast<std::size_t>(d)];
        if (coeff == 0.0) {
            for (std::size_t i = 0; i < n; ++i) o[i] = 0.0;
            continue;
        }
        for (std::size_t i = 0; i < n; ++i)
            o[i] = coeff * (temperature[i] - tRef);
    }
}

} // namespace fvm
