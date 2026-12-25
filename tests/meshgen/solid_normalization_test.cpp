// Solid normalization: local orientation repair, containment-tree solid/
// cavity/nested-solid classification, material volume, and touching/overlap
// refusal. These tests use synthetic watertight shells; the service gates
// watertightness before calling normalizeShells.
#include "doctest/doctest.h"

#include "meshgen/solid_normalization.h"

#include "surface_fixtures.h"

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using Pt3 = std::array<double, 3>;

constexpr double kPi = 3.14159265358979323846;

meshgen::SurfaceMesh concatenate(std::vector<meshgen::SurfaceMesh> parts) {
    meshgen::SurfaceMesh s;
    for (auto& p : parts) {
        const auto offset = static_cast<std::uint32_t>(s.verts.size());
        s.verts.insert(s.verts.end(), p.verts.begin(), p.verts.end());
        for (const auto& t : p.tris)
            s.tris.push_back({t[0] + offset, t[1] + offset, t[2] + offset});
    }
    return s;
}

void flipTris(meshgen::SurfaceMesh& s, const std::vector<std::uint32_t>& tris) {
    for (auto ti : tris) std::reverse(s.tris[ti].begin(), s.tris[ti].end());
}

double signedVolume(const meshgen::SurfaceMesh& s) {
    long double v = 0.0L;
    for (const auto& t : s.tris) {
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        v += static_cast<long double>(a[0]) * (b[1] * c[2] - b[2] * c[1]) +
             static_cast<long double>(a[1]) * (b[2] * c[0] - b[0] * c[2]) +
             static_cast<long double>(a[2]) * (b[0] * c[1] - b[1] * c[0]);
    }
    return static_cast<double>(v / 6.0L);
}

double volumeRange(const meshgen::SurfaceMesh& s, std::size_t triCount) {
    long double v = 0.0L;
    for (std::size_t ti = 0; ti < triCount && ti < s.tris.size(); ++ti) {
        const auto& t = s.tris[ti];
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        v += static_cast<long double>(a[0]) * (b[1] * c[2] - b[2] * c[1]) +
             static_cast<long double>(a[1]) * (b[2] * c[0] - b[0] * c[2]) +
             static_cast<long double>(a[2]) * (b[0] * c[1] - b[1] * c[0]);
    }
    return static_cast<double>(v / 6.0L);
}

bool consistentOrientation(const meshgen::SurfaceMesh& s) {
    std::map<std::uint64_t, int> directed;
    auto key = [](std::uint32_t a, std::uint32_t b) {
        return (static_cast<std::uint64_t>(a) << 32) | b;
    };
    for (const auto& t : s.tris) {
        for (int e = 0; e < 3; ++e) {
            const auto k = key(t[static_cast<std::size_t>(e)],
                               t[static_cast<std::size_t>((e + 1) % 3)]);
            if (directed.count(k)) return false;
            directed[k] = 1;
        }
    }
    for (const auto& t : s.tris) {
        for (int e = 0; e < 3; ++e) {
            const auto a = t[static_cast<std::size_t>(e)];
            const auto b = t[static_cast<std::size_t>((e + 1) % 3)];
            const auto rev = key(b, a);
            if (directed.count(rev) == 0) return false;
        }
    }
    return true;
}

meshgen::SurfaceMesh torus(double R, double r, int seg, int ring) {
    meshgen::SurfaceMesh s;
    for (int i = 0; i < seg; ++i)
        for (int j = 0; j < ring; ++j) {
            const double u = 2.0 * kPi * i / seg;
            const double v = 2.0 * kPi * j / ring;
            const double cu = std::cos(u), su = std::sin(u);
            const double cv = std::cos(v), sv = std::sin(v);
            s.verts.push_back({(R + r * cv) * cu, (R + r * cv) * su, r * sv});
        }
    auto idx = [&](int i, int j) {
        return static_cast<std::uint32_t>((i % seg) * ring + (j % ring));
    };
    for (int i = 0; i < seg; ++i)
        for (int j = 0; j < ring; ++j) {
            const auto a = idx(i, j);
            const auto b = idx(i + 1, j);
            const auto c = idx(i + 1, j + 1);
            const auto d = idx(i, j + 1);
            s.tris.push_back({a, b, c});
            s.tris.push_back({a, c, d});
        }
    return s;
}

} // namespace

TEST_SUITE("meshgen") {

TEST_CASE("solid_normalization.local_flips_are_repaired") {
    auto s = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    flipTris(s, {0, 10});
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.localFlipped > 0);
    CHECK(rep.shells == 1);
    CHECK(rep.cavities == 0);
    CHECK(rep.nestedSolids == 0);
    CHECK(rep.materialVolume == doctest::Approx(1.0).epsilon(1e-9));
    CHECK(rep.signedVolumeSum == doctest::Approx(1.0).epsilon(1e-9));
    CHECK(consistentOrientation(s));
}

TEST_CASE("solid_normalization.hollow_inward_cavity_orientation") {
    auto outer = meshgen::fixtures::boxSurface({0, 0, 0}, {2, 2, 2});
    auto inner = meshgen::fixtures::boxSurface({0.5, 0.5, 0.5}, {1.5, 1.5, 1.5});
    flipTris(inner, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}); // inward cavity
    auto s = concatenate({outer, inner});
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.shells == 2);
    CHECK(rep.cavities == 1);
    CHECK(rep.nestedSolids == 0);
    CHECK(rep.materialVolume == doctest::Approx(7.0).epsilon(1e-9));
    CHECK(rep.signedVolumeSum == doctest::Approx(7.0).epsilon(1e-9));
}

TEST_CASE("solid_normalization.hollow_outward_cavity_orientation") {
    auto outer = meshgen::fixtures::boxSurface({0, 0, 0}, {2, 2, 2});
    auto inner = meshgen::fixtures::boxSurface({0.5, 0.5, 0.5}, {1.5, 1.5, 1.5});
    // Input wound outward (positive), but geometrically it is a cavity.
    auto s = concatenate({outer, inner});
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.shells == 2);
    CHECK(rep.cavities == 1);
    CHECK(rep.nestedSolids == 0);
    CHECK(rep.materialVolume == doctest::Approx(7.0).epsilon(1e-9));
    CHECK(rep.signedVolumeSum == doctest::Approx(7.0).epsilon(1e-9));
    CHECK(rep.componentsFlipped >= 1);
}

TEST_CASE("solid_normalization.nested_solid_in_cavity") {
    auto outer = meshgen::fixtures::boxSurface({0, 0, 0}, {2, 2, 2});
    auto cavity = meshgen::fixtures::boxSurface({0.5, 0.5, 0.5}, {1.5, 1.5, 1.5});
    flipTris(cavity, {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11}); // cavity
    auto nested = meshgen::fixtures::boxSurface({0.75, 0.75, 0.75}, {1.25, 1.25, 1.25});
    auto s = concatenate({outer, cavity, nested});
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.shells == 3);
    CHECK(rep.cavities == 1);
    CHECK(rep.nestedSolids == 1);
    // 8 - 1 + 0.125
    CHECK(rep.materialVolume == doctest::Approx(7.125).epsilon(1e-9));
    CHECK(rep.signedVolumeSum == doctest::Approx(7.125).epsilon(1e-9));
}

TEST_CASE("solid_normalization.disjoint_solids") {
    auto a = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    auto b = meshgen::fixtures::boxSurface({2, 2, 2}, {3, 3, 3});
    auto s = concatenate({a, b});
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.shells == 2);
    CHECK(rep.cavities == 0);
    CHECK(rep.nestedSolids == 0);
    CHECK(rep.materialVolume == doctest::Approx(2.0).epsilon(1e-9));
}

TEST_CASE("solid_normalization.touching_overlap_refuse") {
    auto lim = meshgen::RepairLimits{};
    const auto diag = std::sqrt(3.0); // unit box diagonal
    const double tol = 1e-6 * diag;

    struct Case {
        const char* name;
        meshgen::SurfaceMesh a;
        meshgen::SurfaceMesh b;
    };
    const auto cases = std::vector<Case>{
        {"touching_face", meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1}),
         meshgen::fixtures::boxSurface({1, 0, 0}, {2, 1, 1})},
        {"overlapping", meshgen::fixtures::boxSurface({0, 0, 0}, {1.5, 1.5, 1.5}),
         meshgen::fixtures::boxSurface({0.5, 0.5, 0.5}, {2, 2, 2})},
        {"within_tol", meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1}),
         meshgen::fixtures::boxSurface({1 + 0.5 * tol, 0, 0}, {2, 1, 1})},
    };
    for (const auto& c : cases) {
        INFO(c.name);
        auto s = concatenate({c.a, c.b});
        meshgen::NormalizationReport rep;
        REQUIRE_FALSE(meshgen::normalizeShells(s, lim, rep));
        const bool refused = rep.error.find("touch") != std::string::npos ||
                             rep.error.find("overlap") != std::string::npos ||
                             rep.error.find("CAD") != std::string::npos;
        CHECK(refused);
    }
}

TEST_CASE("solid_normalization.open_component_not_reoriented") {
    auto cube = meshgen::fixtures::boxSurface({0, 0, 0}, {1, 1, 1});
    meshgen::SurfaceMesh open;
    open.verts = {{10, 10, 10}, {11, 10, 10}, {10, 11, 10}};
    open.tris = {{0, 1, 2}};
    auto s = concatenate({cube, open});
    const auto openTri = s.tris.back();
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE_FALSE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.openComponents == 1);
    CHECK(rep.error.find("open") != std::string::npos);
    CHECK(s.tris.back() == openTri); // open winding untouched
    CHECK(rep.materialVolume == doctest::Approx(1.0).epsilon(1e-9));
    CHECK(volumeRange(s, cube.tris.size()) > 0.0); // closed shell oriented solid
}

TEST_CASE("solid_normalization.torus_genus_accepted") {
    auto s = torus(2.0, 0.5, 48, 24);
    meshgen::RepairLimits lim;
    meshgen::NormalizationReport rep;
    REQUIRE(meshgen::normalizeShells(s, lim, rep));
    CHECK(rep.ok);
    CHECK(rep.shells == 1);
    CHECK(rep.cavities == 0);
    CHECK(rep.nestedSolids == 0);
    // 2*pi^2*R*r^2
    CHECK(rep.materialVolume == doctest::Approx(2.0 * kPi * kPi * 2.0 * 0.25).epsilon(0.02));
}

} // TEST_SUITE("meshgen")
