#pragma once

#include "mesh/BoundaryUtils.h"
#include "mesh/Mesh.h"
#include "field/Field.h"
#include "field/VectorField.h"
#include "fvm/SIMPLETypes.h"

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

namespace fvm {

inline constexpr std::size_t kNoNeighbor = static_cast<std::size_t>(-1);

inline bool prescribedValue(const std::vector<std::vector<char>>* mask,
                            const std::vector<std::vector<double>>* values,
                            std::size_t component, std::size_t cell, double& out) {
    if (!mask || !values) return false;
    if (component >= mask->size() || component >= values->size()) return false;
    if (cell >= (*mask)[component].size() || cell >= (*values)[component].size()) return false;
    if (!(*mask)[component][cell]) return false;
    out = (*values)[component][cell];
    return true;
}

inline bool prescribedValue(const std::vector<std::vector<char>>& mask,
                            const std::vector<std::vector<double>>& values,
                            std::size_t component, std::size_t cell, double& out) {
    return prescribedValue(&mask, &values, component, cell, out);
}

inline bool prescribedValue(const std::vector<char>& mask,
                            const std::vector<double>& values,
                            std::size_t cell, double& out) {
    if (cell >= mask.size() || cell >= values.size()) return false;
    if (!mask[cell]) return false;
    out = values[cell];
    return true;
}

template<std::size_t Dim>
inline double dotNormal(const std::array<double, Dim>& v, const double* normal) {
    double sum = 0.0;
    for (std::size_t d = 0; d < Dim; ++d) sum += v[d] * normal[d];
    return sum;
}

template<std::size_t Dim>
inline std::size_t dominantNormalComponent(const double* normal) {
    std::size_t dominant = 0;
    double maxAbs = 0.0;
    for (std::size_t d = 0; d < Dim; ++d) {
        const double a = std::abs(normal[d]);
        if (a > maxAbs) { maxAbs = a; dominant = d; }
    }
    return dominant;
}

// Use the mesh face weight; a plain 0.5 average drops to first order on skewed meshes.
template<typename T>
inline T faceValueFromCentres(const T& pVal, const T& nVal, double weight) {
    return (1.0 - weight) * pVal + weight * nVal;
}

// A prescribed-velocity cell owns the whole face; the neighbour takes priority.
template<std::size_t Dim>
inline std::array<double, Dim> interpolateFaceVelocity(
    const VectorField<Dim>& velocity,
    std::size_t P, std::size_t N, double weight,
    const std::vector<std::vector<char>>* mask = nullptr,
    const std::vector<std::vector<double>>* values = nullptr) {
    std::array<double, Dim> face{};
    for (std::size_t d = 0; d < Dim; ++d) {
        double prescribed = 0.0;
        if (N != kNoNeighbor && prescribedValue(mask, values, d, N, prescribed)) {
            face[d] = prescribed;
        } else if (prescribedValue(mask, values, d, P, prescribed)) {
            face[d] = prescribed;
        } else if (N != kNoNeighbor) {
            face[d] = (1.0 - weight) * velocity[d][P] + weight * velocity[d][N];
        } else {
            face[d] = velocity[d][P];
        }
    }
    return face;
}

enum class FaceVelocityKind {
    Wall,       // NoSlip, Symmetry, SlipWall: no penetration, U.n = 0
    Prescribed, // Inlet, MovingWall: the whole face velocity is given
    Outflow,    // Outlet, PressureOutlet: zero gradient + backflow rule
};

inline bool isPrescribedVelocityBC(VelocityBCType t) {
    return t == VelocityBCType::Inlet || t == VelocityBCType::MovingWall;
}

inline bool isOutflowVelocityBC(VelocityBCType t) {
    return t == VelocityBCType::Outlet || t == VelocityBCType::PressureOutlet;
}

inline bool isSlipVelocityBC(VelocityBCType t) {
    return t == VelocityBCType::Symmetry || t == VelocityBCType::SlipWall;
}

template<std::size_t Dim>
struct BoundaryFaceState {
    FaceVelocityKind kind = FaceVelocityKind::Outflow;
    std::array<double, Dim> velocity{};
    std::array<double, Dim> inflowVelocity{};
    double normalVelocity = 0.0;
};

template<std::size_t Dim>
inline double boundaryFaceVelAt(const VectorField<Dim>& velocity, std::size_t d, std::size_t P) {
    return velocity[d][P];
}
template<std::size_t Dim>
inline double boundaryFaceVelAt(const std::array<const Field<Dim>*, Dim>& velocity,
                                std::size_t d, std::size_t P) {
    return (*velocity[d])[P];
}

template<std::size_t Dim, typename VelocityContainer>
inline BoundaryFaceState<Dim> boundaryFaceState(
    const VelocityContainer& velocity, std::size_t P,
    const double* normal, const FaceVelocityBC& fbc) {
    BoundaryFaceState<Dim> state;
    const auto at = [&](std::size_t d) { return boundaryFaceVelAt(velocity, d, P); };

    switch (fbc.type) {
        case VelocityBCType::NoSlip:
            state.kind = FaceVelocityKind::Wall;
            state.normalVelocity = 0.0;
            return state;

        case VelocityBCType::Symmetry:
        case VelocityBCType::SlipWall: {
            state.kind = FaceVelocityKind::Wall;
            std::array<double, Dim> interior{};
            for (std::size_t d = 0; d < Dim; ++d) interior[d] = at(d);
            const double un = dotNormal(interior, normal);
            for (std::size_t d = 0; d < Dim; ++d)
                state.velocity[d] = interior[d] - un * normal[d];
            state.normalVelocity = 0.0;
            return state;
        }

        case VelocityBCType::MovingWall:
        case VelocityBCType::Inlet:
            state.kind = FaceVelocityKind::Prescribed;
            state.velocity[0] = fbc.u;
            state.velocity[1] = fbc.v;
            if constexpr (Dim == 3) state.velocity[2] = fbc.w;
            state.normalVelocity = dotNormal(state.velocity, normal);
            return state;

        default: // Outlet, PressureOutlet
            state.kind = FaceVelocityKind::Outflow;
            for (std::size_t d = 0; d < Dim; ++d) state.velocity[d] = at(d);
            {
                const double unOwner = dotNormal(state.velocity, normal);
                std::array<double, Dim> normalArr{};
                for (std::size_t d = 0; d < Dim; ++d) normalArr[d] = normal[d];
                const double unCorrected = applyBackflowCorrection<Dim>(
                    unOwner, normalArr, fbc);
                state.normalVelocity = unCorrected;
                for (std::size_t d = 0; d < Dim; ++d)
                    state.inflowVelocity[d] = unCorrected * normal[d];
            }
            return state;
    }
    return state;
}

} // namespace fvm
