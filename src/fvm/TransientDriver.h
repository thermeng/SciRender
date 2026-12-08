#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/SIMPLETypes.h"
#include "fvm/Momentum.h"

#include <array>
#include <cstddef>
#include <string>
#include <vector>

namespace fvm {

template<std::size_t Dim>
class CFDSolver;

template<std::size_t Dim>
class TransientDriver {
public:
    explicit TransientDriver(CFDSolver<Dim>& solver) : solver_(solver) {}

    void run(VectorField<Dim>& velocity, Field<Dim>& pressure);

    double time() const { return time_; }
    double dt() const { return dt_; }
    double dtPrev() const { return dtPrev_; }
    int step() const { return step_; }

    const VectorField<Dim>& velocityN() const { return velocityN_; }
    const VectorField<Dim>& velocityNM1() const { return velocityNM1_; }
    const Field<Dim>& kN() const { return kN_; }
    const Field<Dim>& omegaN() const { return omegaN_; }
    const Field<Dim>& kNM1() const { return kNM1_; }
    const Field<Dim>& omegaNM1() const { return omegaNM1_; }
    const Field<Dim>& temperatureN() const { return temperatureN_; }
    const Field<Dim>& temperatureNM1() const { return temperatureNM1_; }

private:
    friend class CFDSolver<Dim>;

    void solveMomentumTransient_(VectorField<Dim>& uStar, const VectorField<Dim>& velocityOld);
    TransientParams<Dim> momentumTp_(std::size_t d) const;
    void performPISOPredictor_();
    void performPISOCorrector_();
    double computeAdaptiveDt_() const;
    void saveTransientCheckpoint_(int step, double time);

    CFDSolver<Dim>& solver_;
    double time_ = 0.0;
    double dt_ = 0.0;
    double dtPrev_ = 0.0;
    int step_ = 0;
    VectorField<Dim> velocityN_;
    VectorField<Dim> velocityNM1_;
    Field<Dim> kN_;
    Field<Dim> omegaN_;
    Field<Dim> kNM1_;
    Field<Dim> omegaNM1_;
    Field<Dim> temperatureN_;
    Field<Dim> temperatureNM1_;

    std::vector<std::string> pvdEntries_;
    std::string pvdBaseName_;
};

extern template class TransientDriver<2>;
extern template class TransientDriver<3>;

} // namespace fvm
