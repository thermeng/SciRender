#pragma once

// Flow-domain resolution for the mesher (docs/flow-domain.md FD-P0-1/P0-2).
// Pure and unit-testable: given the surface bbox and the requested domain
// settings, resolve the domain box and the derived seed (validity checked). Auto pads the surface bbox by a preset (upstream/downstream/sides
// in D, where D is the largest bbox extent); Custom uses explicit bounds.
// Defaults (Auto, +X, Standard = 3/6/3) reproduce the previous hidden auto
// box exactly, so default meshing results are unchanged.

#include "meshgen/flow.h"
#include "meshgen/surface.h"

#include <array>
#include <cmath>
#include <iomanip>
#include <limits>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

namespace cfd {

enum class DomainMode { Auto, Custom };
enum class DomainPreset { Compact, Standard, Large };

struct DomainSettings {
    DomainMode mode = DomainMode::Auto;
    meshgen::FlowDir flow = meshgen::FlowDir::PosX;
    DomainPreset preset = DomainPreset::Standard;
    // Custom bounds (used when mode == Custom); hasCustomBounds gates them.
    bool hasCustomBounds = false;
    std::array<double, 3> customMin{0.0, 0.0, 0.0};
    std::array<double, 3> customMax{0.0, 0.0, 0.0};
    // Optional explicit seed (P1-3); empty = derived (domainMin + 1e-3*D).
    std::optional<std::array<double, 3>> seed;
    // Optional names for the six domain-box faces: xmin, xmax, ymin, ymax,
    // zmin, zmax. Empty entries fall back to surface_1..surface_6.
    std::array<std::string, 6> patchNames{};
};

struct DomainResolution {
    std::array<double, 3> min{};
    std::array<double, 3> max{};
    std::array<double, 3> seed{};
    meshgen::FlowDir flow = meshgen::FlowDir::PosX;
    DomainMode mode = DomainMode::Auto;
    DomainPreset preset = DomainPreset::Standard;
    // Effective preset multipliers (in D) echoed for the report/UI.
    double upstream = 3.0;
    double downstream = 6.0;
    double sides = 3.0;
    bool valid = true;
    std::vector<std::string> errors;
};

struct DomainPresetValues {
    double upstream;
    double downstream;
    double sides;
};

inline DomainPresetValues presetMultipliers(DomainPreset p) {
    switch (p) {
        case DomainPreset::Compact:
            return {2.0, 4.0, 2.0}; // 2D / 4D / 2D
        case DomainPreset::Large:
            return {5.0, 10.0, 5.0}; // 5D / 10D / 5D
        case DomainPreset::Standard:
        default:
            return {3.0, 6.0, 3.0}; // 3D / 6D / 3D (current default)
    }
}

// Useful default boundary patch names for external aerodynamics, ordered as
// [xmin, xmax, ymin, ymax, zmin, zmax]. Upstream is Inlet, downstream is
// Outlet; the other faces are Top/Bottom/Left/Right walls relative to flow.
inline std::array<std::string, 6> defaultBoxPatchNames(meshgen::FlowDir f) {
    std::array<std::string, 6> n;
    const int axis = meshgen::detail::flowAxisOf(f);
    const bool positive = meshgen::detail::flowPositive(f);
    if (positive) {
        n[static_cast<std::size_t>(axis * 2)] = "Inlet";
        n[static_cast<std::size_t>(axis * 2 + 1)] = "Outlet";
    } else {
        n[static_cast<std::size_t>(axis * 2 + 1)] = "Inlet";
        n[static_cast<std::size_t>(axis * 2)] = "Outlet";
    }
    const int upAxis = axis == 1 ? 2 : 1;
    int sideAxis = 3 - axis - upAxis; // remaining axis
    n[static_cast<std::size_t>(upAxis * 2 + 1)] = "Top-Wall";
    n[static_cast<std::size_t>(upAxis * 2)] = "Bottom-Wall";
    if (positive) {
        n[static_cast<std::size_t>(sideAxis * 2)] = "Left-Wall";
        n[static_cast<std::size_t>(sideAxis * 2 + 1)] = "Right-Wall";
    } else {
        n[static_cast<std::size_t>(sideAxis * 2 + 1)] = "Left-Wall";
        n[static_cast<std::size_t>(sideAxis * 2)] = "Right-Wall";
    }
    return n;
}

inline const char* flowName(meshgen::FlowDir f) {
    switch (f) {
        case meshgen::FlowDir::PosX: return "PosX";
        case meshgen::FlowDir::NegX: return "NegX";
        case meshgen::FlowDir::PosY: return "PosY";
        case meshgen::FlowDir::NegY: return "NegY";
        case meshgen::FlowDir::PosZ: return "PosZ";
        case meshgen::FlowDir::NegZ: return "NegZ";
    }
    return "PosX";
}

inline const char* presetName(DomainPreset p) {
    switch (p) {
        case DomainPreset::Compact: return "compact";
        case DomainPreset::Large: return "large";
        case DomainPreset::Standard:
        default: return "standard";
    }
}

namespace detail {

inline bool finiteBox(const std::array<double, 3>& mn,
                      const std::array<double, 3>& mx) {
    for (int d = 0; d < 3; ++d)
        if (!std::isfinite(mn[d]) || !std::isfinite(mx[d]) || !(mx[d] > mn[d]))
            return false;
    return true;
}

// The resolved box + effective multipliers.
struct DomainBox {
    std::array<double, 3> min{};
    std::array<double, 3> max{};
    double upstream = 3.0;
    double downstream = 6.0;
    double sides = 3.0;
    bool valid = true;
    std::string error;
};

inline DomainBox computeDomainBox(const std::array<double, 3>& mn,
                                 const std::array<double, 3>& mx,
                                 const DomainSettings& s) {
    DomainBox b;
    if (s.mode == DomainMode::Custom) {
        if (!s.hasCustomBounds || !finiteBox(s.customMin, s.customMax)) {
            b.valid = false;
            b.error =
                "Custom domain bounds must be finite with min < max on every axis.";
            return b;
        }
        b.min = s.customMin;
        b.max = s.customMax;
        const auto p = presetMultipliers(s.preset);
        b.upstream = p.upstream;
        b.downstream = p.downstream;
        b.sides = p.sides;
    } else {
        const auto p = presetMultipliers(s.preset);
        b.upstream = p.upstream;
        b.downstream = p.downstream;
        b.sides = p.sides;
        double D = 1.0; // degenerate bbox still resolves (avoid zero volume)
        for (int d = 0; d < 3; ++d) D = std::max(D, mx[d] - mn[d]);
        // Sides padding on all axes first...
        for (int d = 0; d < 3; ++d) {
            b.min[d] = mn[d] - p.sides * D;
            b.max[d] = mx[d] + p.sides * D;
        }
        // ...then the flow axis gets the upstream/downstream multipliers:
        // positive flow enters at min, negative at max.
        const int fa = meshgen::detail::flowAxisOf(s.flow);
        if (meshgen::detail::flowPositive(s.flow)) {
            b.min[fa] = mn[fa] - p.upstream * D;
            b.max[fa] = mx[fa] + p.downstream * D;
        } else {
            b.min[fa] = mn[fa] - p.downstream * D;
            b.max[fa] = mx[fa] + p.upstream * D;
        }
    }
    for (int d = 0; d < 3; ++d)
        if (!std::isfinite(b.min[d]) || !std::isfinite(b.max[d]) ||
            !(b.max[d] > b.min[d])) {
            b.valid = false;
            b.error =
                "Resolved domain is not a finite box with min < max on every axis.";
            break;
        }
    return b;
}

} // namespace detail

inline DomainResolution resolveDomain(const std::array<double, 3>& surfMn,
                                     const std::array<double, 3>& surfMx,
                                     const DomainSettings& s) {
    DomainResolution r;
    r.flow = s.flow;
    r.mode = s.mode;
    r.preset = s.preset;

    const detail::DomainBox b = detail::computeDomainBox(surfMn, surfMx, s);
    if (!b.valid) {
        r.valid = false;
        r.errors.push_back(b.error);
        return r;
    }
    r.min = b.min;
    r.max = b.max;
    r.upstream = b.upstream;
    r.downstream = b.downstream;
    r.sides = b.sides;

    const double Dd = [&] {
        double e = 1.0;
        for (int d = 0; d < 3; ++d) e = std::max(e, r.max[d] - r.min[d]);
        return e;
    }();
    r.seed = s.seed.value_or(std::array<double, 3>{
        r.min[0] + 1e-3 * Dd, r.min[1] + 1e-3 * Dd, r.min[2] + 1e-3 * Dd});

    bool inside = true;
    for (int d = 0; d < 3; ++d)
        if (!(r.seed[d] >= r.min[d] && r.seed[d] <= r.max[d])) inside = false;
    if (!inside) {
        r.valid = false;
        r.errors.push_back("Seed is outside the resolved domain.");
    }
    return r;
}

inline DomainResolution resolveDomain(const meshgen::SurfaceMesh& s,
                                     const DomainSettings& settings) {
    std::array<double, 3> mn{0.0, 0.0, 0.0}, mx{0.0, 0.0, 0.0};
    if (!s.verts.empty()) {
        mn = {std::numeric_limits<double>::infinity(),
              std::numeric_limits<double>::infinity(),
              std::numeric_limits<double>::infinity()};
        mx = {-std::numeric_limits<double>::infinity(),
              -std::numeric_limits<double>::infinity(),
              -std::numeric_limits<double>::infinity()};
        for (const auto& v : s.verts)
            for (int d = 0; d < 3; ++d) {
                mn[d] = std::min(mn[d], v[d]);
                mx[d] = std::max(mx[d], v[d]);
            }
    }
    return resolveDomain(mn, mx, settings);
}

inline std::string domainRecipe(const DomainResolution& r) {
    std::ostringstream os;
    os << std::setprecision(6);
    os << "[Domain] mode=" << (r.mode == DomainMode::Custom ? "custom" : "auto")
       << " flow=" << flowName(r.flow) << " preset=" << presetName(r.preset)
       << " up=" << r.upstream << "D down=" << r.downstream << "D sides="
       << r.sides << "D"
       << " min=(" << r.min[0] << "," << r.min[1] << "," << r.min[2] << ")"
       << " max=(" << r.max[0] << "," << r.max[1] << "," << r.max[2] << ")"
       << " seed=(" << r.seed[0] << "," << r.seed[1] << "," << r.seed[2] << ")"
       << " valid=" << (r.valid ? 1 : 0);
    for (const auto& e : r.errors) os << " error=" << e;
    return os.str();
}

inline std::string joinErrors(const std::vector<std::string>& errors) {
    std::string out;
    for (std::size_t i = 0; i < errors.size(); ++i) {
        if (i) out += "; ";
        out += errors[i];
    }
    return out;
}

} // namespace cfd
