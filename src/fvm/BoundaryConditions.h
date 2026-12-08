#pragma once

#include "fvm/SIMPLETypes.h"
#include "mesh/Mesh.h"
#include <array>
#include <string>
#include <unordered_map>
#include <vector>
#include <cstddef>

namespace fvm {

struct BCSpec {
    std::vector<VelocityBC> velBcs;
    std::vector<VelocityPatch> velPatches;
    std::unordered_map<std::size_t, FaceVelocityBC> faceVelBCs;
};

struct BCDiscretization {
    std::vector<std::vector<char>> dirichletMask_;
    std::vector<std::vector<double>> dirichletVals_;
    std::vector<std::vector<char>> slipWallMask_;
    std::vector<char> isPressureNeumann_;
    std::vector<std::pair<std::size_t, double>> pressureOutletCells_;

    std::vector<FaceVelocityBC> faceBCs_;
    std::vector<char> faceHasBC_;

    const std::vector<std::vector<char>>& dirichletMask() const noexcept { return dirichletMask_; }
    const std::vector<std::vector<double>>& dirichletVals() const noexcept { return dirichletVals_; }
    const std::vector<std::vector<char>>& slipWallMask() const noexcept { return slipWallMask_; }

    const std::vector<char>& dirichletMask(std::size_t d) const noexcept { return dirichletMask_[d]; }
    const std::vector<double>& dirichletVals(std::size_t d) const noexcept { return dirichletVals_[d]; }
    const std::vector<char>& slipWallMask(std::size_t d) const noexcept { return slipWallMask_[d]; }

    const std::vector<FaceVelocityBC>& faceBCs() const noexcept { return faceBCs_; }
    bool hasFaceBC(std::size_t f) const noexcept { return f < faceHasBC_.size() && faceHasBC_[f] != 0; }
    bool isPressureDirichletFace(std::size_t f) const noexcept { return f < faceBCs_.size() && faceBCs_[f].type == VelocityBCType::PressureOutlet; }
};

template<std::size_t Dim>
class BoundaryConditions {
public:
    explicit BoundaryConditions(const Mesh<Dim>& mesh);

    void setVelocityBC(std::size_t d, int sign, VelocityBCType type,
                       double u = 0.0, double v = 0.0, double w = 0.0);
    void setPressureOutlet(std::size_t d, int sign, double pressure);

    void addVelocityPatch(const std::string& name, std::size_t d, int sign,
                          VelocityBCType type, double u = 0.0, double v = 0.0, double w = 0.0);
    const VelocityPatch* findVelocityPatch(const std::string& name) const;
    const std::unordered_map<std::size_t, FaceVelocityBC>& faceVelBCs() const noexcept { return faceVelBCs_; }

    void setVelocityBCOnFaces(const std::vector<std::size_t>& faceIndices,
                              VelocityBCType type,
                              double u = 0.0, double v = 0.0, double w = 0.0);
    void setVelocityInletNormalOnFaces(const std::vector<std::size_t>& faceIndices,
                                       double magnitude);
    void setVelocityBCOnFacesWithSlip(const std::vector<std::size_t>& faceIndices,
                                      const std::string& typeStr,
                                      double u, double v, double w,
                                      bool slip,
                                      double pressure = 0.0);
    void setPressureOutletOnFaces(const std::vector<std::size_t>& faceIndices, double pressure);
    void setPressureOutletOnFacesWithBackflow(const std::vector<std::size_t>& faceIndices,
                                              double pressure,
                                              bool suppressBackflow,
                                              double backflowU, double backflowV, double backflowW,
                                              double backflowK, double backflowOmega);
    // Passive-energy Dirichlet temperature on the given faces (orthogonal to
    // the velocity BC recorded for the same faces).
    void setTemperatureOnFaces(const std::vector<std::size_t>& faceIndices,
                               double temperature);

    bool isDirty() const noexcept { return dirty_; }
    const BCDiscretization& discretization() const;

    double maxPrescribedSpeed(double fallback = 1.0) const;

private:
    const Mesh<Dim>& mesh_;

    std::vector<VelocityBC> velBcs_;
    std::vector<VelocityPatch> velPatches_;
    std::unordered_map<std::size_t, FaceVelocityBC> faceVelBCs_;

    mutable bool dirty_ = true;
    mutable BCDiscretization discretization_;
};

extern template class BoundaryConditions<2>;
extern template class BoundaryConditions<3>;

} // namespace fvm
