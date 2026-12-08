#pragma once

#include <optional>
#include <string>
#include <cstddef>

namespace fvm {

enum class SolverType { SIMPLE, PISO };

inline std::string solverTypeToString(SolverType t) {
    switch (t) {
        case SolverType::PISO: return "PISO";

        default: return "SIMPLE";
    }
}

enum class VelocityBCType { NoSlip, Inlet, Outlet, PressureOutlet, Symmetry, SlipWall, MovingWall };

struct VelocityBC {
    VelocityBCType type = VelocityBCType::NoSlip;
    double u = 0.0;
    double v = 0.0;
    double w = 0.0;
    double pressureValue = 0.0;
};

struct VelocityPatch {
    std::string name;
    std::size_t wallDim = 0;
    int wallSign = 0;
    VelocityBCType type = VelocityBCType::NoSlip;
    double u = 0.0;
    double v = 0.0;
    double w = 0.0;
};

struct FaceVelocityBC {
    VelocityBCType type = VelocityBCType::NoSlip;
    double u = 0.0;
    double v = 0.0;
    double w = 0.0;
    double pressureValue = 0.0;
    bool suppressBackflow = false; // if true, clamp U·n >=0 (prevent inflow through outlet)
    double backflowU = 0.0;
    double backflowV = 0.0;
    double backflowW = 0.0;
    double backflowK = 0.0;
    double backflowOmega = 0.0;
    // Passive-energy Dirichlet temperature (nullopt = adiabatic).
    std::optional<double> temperature;
};

} // namespace fvm
