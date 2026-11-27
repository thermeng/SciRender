#pragma once

#include "mesh/Mesh.h"
#include "field/Field.h"
#include "fvm/Types.h"
#include <array>
#include <cstddef>
#include <vector>

namespace fvm {

enum class LimiterKind {
    MinMod,
    Venkatakrishnan,
    Cubic,
};

enum class LimiterAggregation {
    CellWide,      // one scale factor per cell
    ComponentWise, // one scale factor per face
};

enum class LimiterSpan {
    FaceCentre,    // d = x_face - x_upwind
    CentroidLine,  // d along the centroid line, scaled to where it crosses the
                   // face plane
};

struct SlopeLimiterConfig {
    LimiterKind kind = LimiterKind::Venkatakrishnan;
    LimiterAggregation aggregation = LimiterAggregation::CellWide;
    LimiterSpan span = LimiterSpan::FaceCentre;
    double k = 0.1;
    double cubicTransition = 1.5;
};

template<std::size_t Dim>
class SlopeLimiter {
public:
    explicit SlopeLimiter(const Mesh<Dim>& mesh);

    void configure(const SlopeLimiterConfig& config);
    const SlopeLimiterConfig& config() const { return config_; }

    // Bound set [lo,hi] over the cell and its face neighbours; prescribed cells use their value.
    void bounds(std::size_t cell, const Field<Dim>& phi,
                const std::vector<char>* mask, const std::vector<double>* values,
                double& lo, double& hi) const;

    double increment(std::size_t cell, std::size_t face,
                     const std::array<Field<Dim>, Dim>& grad) const;

    double alpha(double lo, double hi, double phiUp, double corr) const;

    void prepare(const Field<Dim>& phi,
                 const std::array<Field<Dim>, Dim>& grad,
                 const std::vector<char>* mask,
                 const std::vector<double>* values);

    double correction(std::size_t up, std::size_t face) const;

    double alphaCell(std::size_t cell) const { return alphaCell_[cell]; }

private:
    double value(std::size_t cell, const Field<Dim>& phi,
                 const std::vector<char>* mask, const std::vector<double>* values) const;

    std::size_t otherCell(std::size_t cell, std::size_t face) const;

    void validate(std::size_t cellCount,
                  const std::vector<char>* mask,
                  const std::vector<double>* values) const;

    std::size_t slot(std::size_t cell, std::size_t face) const {
        return 2 * face + (mesh_.owner(face) == cell ? 0 : 1);
    }

    const Mesh<Dim>& mesh_;
    SlopeLimiterConfig config_;
    std::vector<double> alphaCell_;
    std::vector<double> limited_;
};

extern template class SlopeLimiter<2>;
extern template class SlopeLimiter<3>;

} // namespace fvm
