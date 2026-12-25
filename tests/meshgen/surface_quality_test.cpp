// Quality cleanup and minimum face quality (Task 5): 2r/R-aware flip
// acceptance when minFaceQuality is active, cleanup coarsening with link/angle
// quality guards, strict refusal, and default-off(old acceptance) behavior.
#include "doctest/doctest.h"

#include "meshgen/size_field.h"
#include "meshgen/surface.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/surface_remesh_staged.h"

#include "surface_fixtures.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <limits>
#include <vector>

namespace {

meshgen::SizeField makeSizes(const meshgen::SurfaceMesh& s, double hMin) {
    std::array<double, 3> mn{std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::infinity()};
    std::array<double, 3> mx{-std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity(),
                             -std::numeric_limits<double>::infinity()};
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) {
            mn[d] = std::min(mn[d], v[d]);
            mx[d] = std::max(mx[d], v[d]);
        }
    meshgen::SizeFieldLimits lim;
    lim.hMin = hMin;
    lim.lfsScale = 0.0;
    return meshgen::SizeField(s, mn, mx, lim);
}

meshgen::RemeshLimits qualityLimits(double minFaceQuality, bool strict) {
    meshgen::RemeshLimits lim;
    lim.minAngleDeg = 20.0;
    lim.minAngleFloorDeg = 5.0;
    lim.featureAngleDeg = 45.0;
    lim.maxAreaDrift = 2e-2;
    lim.minFaceQuality = minFaceQuality;
    lim.strictMinFaceQuality = strict;
    lim.coarsenFactor = 2.0;
    return lim;
}

double minAngleOf(const meshgen::SurfaceMesh& s) {
    double best = 180.0;
    for (const auto& t : s.tris)
        for (int i = 0; i < 3; ++i) {
            const auto& p = s.verts[t[i]];
            const auto& a = s.verts[t[(i + 1) % 3]];
            const auto& b = s.verts[t[(i + 2) % 3]];
            const auto ang = [&](const std::array<double, 3>& u,
                                 const std::array<double, 3>& v) {
                const double lu = std::sqrt(u[0]*u[0]+u[1]*u[1]+u[2]*u[2]);
                const double lv = std::sqrt(v[0]*v[0]+v[1]*v[1]+v[2]*v[2]);
                const double d = (u[0]*v[0]+u[1]*v[1]+u[2]*v[2]) / (lu*lv);
                return std::acos(std::clamp(d, -1.0, 1.0)) * 180.0 / 3.14159265358979323846;
            };
            best = std::min(best, ang({a[0]-p[0], a[1]-p[1], a[2]-p[2]},
                                     {b[0]-p[0], b[1]-p[1], b[2]-p[2]}));
        }
    return best;
}

} // namespace

TEST_CASE("meshgen.quality.quality_prefers_2r_over_min_angle_flip") {
    // Crafted convex, nearly planar quad: the a-c diagonal has the higher
    // minimum angle (28.235 deg) but the worse worst-2r/R (0.4544); the b-d
    // diagonal has a slightly lower minimum angle (24.004 deg) but better
    // 2r/R (0.5608). Both diagonals are far below the 45-degree feature
    // threshold. With minFaceQuality active the flip is accepted on quality;
    // with the default 0 the original min-angle-only rule rejects it; a
    // threshold above the alternate quality rejects it via the floor gate.
    const std::array<std::array<double, 3>, 4> p{{
        {0.0006939244339947415, -0.6569557745566892, -0.014988686343456643},
        {0.590415465305054, -0.3802717818898069, 0.0031208184642591064},
        {0.6596742848694861, 0.327462324397493, -0.00770391294847313},
        {-0.8074591017849491, 0.2635942116447676, 0.010909969357341683},
    }};
    auto makeQuad = [&]() {
        meshgen::SurfaceMesh s;
        for (const auto& v : p) s.verts.push_back(v);
        s.tris = {{0, 1, 2}, {0, 2, 3}}; // diagonal a-c (0-2)
        return s;
    };
    const auto hasDiagonal = [](const meshgen::SurfaceMesh& s, std::uint32_t u,
                                std::uint32_t v) {
        for (const auto& t : s.tris)
            if ((t[0] == u && t[1] == v) || (t[0] == v && t[1] == u) ||
                (t[1] == u && t[2] == v) || (t[1] == v && t[2] == u) ||
                (t[2] == u && t[0] == v) || (t[2] == v && t[0] == u))
                return true;
        return false;
    };

    meshgen::RemeshLimits lim = qualityLimits(0.51, false);
    auto quad = makeQuad();
    meshgen::RemeshReport rep;
    const auto qtri = [](const std::array<double, 3>& a, const std::array<double, 3>& b,
                         const std::array<double, 3>& c) {
        return meshgen::triangleQuality2rR(a, b, c);
    };
    INFO("oldQ=" << std::min({qtri(p[0], p[1], p[2]), qtri(p[0], p[2], p[3])})
                  << " newQ=" << std::min({qtri(p[0], p[3], p[1]), qtri(p[3], p[1], p[2])})
                  << " minFloor=" << lim.minAngleFloorDeg
                  << " minQ=" << lim.minFaceQuality);
    const auto flipped = meshgen::remesh_detail::flipPhase(quad, lim, rep);
    CHECK(rep.flips == 1);
    CHECK(hasDiagonal(flipped, 1, 3)); // b-d
    CHECK_FALSE(hasDiagonal(flipped, 0, 2)); // old a-c

    // Default (minFaceQuality == 0): original min-angle-only rule -> no flip.
    meshgen::RemeshLimits limOff = qualityLimits(0.0, false);
    auto quadOff = makeQuad();
    meshgen::RemeshReport repOff;
    const auto kept = meshgen::remesh_detail::flipPhase(quadOff, limOff, repOff);
    CHECK(repOff.flips == 0);
    CHECK(kept.tris == quadOff.tris);

    // Threshold above the alternate worst-2r/R: the quality branch is gated.
    meshgen::RemeshLimits limHigh = qualityLimits(0.57, false);
    auto quadHigh = makeQuad();
    meshgen::RemeshReport repHigh;
    const auto blocked = meshgen::remesh_detail::flipPhase(quadHigh, limHigh, repHigh);
    CHECK(repHigh.flips == 0);
    CHECK(blocked.tris == quadHigh.tris);
}

TEST_CASE("meshgen.quality.cleanup_reduces_coarse_icosphere_preserving_validity") {
    auto surf = meshgen::fixtures::icosphere(1.0, 1); // 80 faces, fine enough
    for (auto& v : surf.verts) v[0] *= 2.0; // a few long edges only
    const auto sizes = makeSizes(surf, 0.5);
    meshgen::RemeshLimits lim = qualityLimits(0.0, false);
    lim.coarsenFactor = 2.0;
    const auto origIndex = meshgen::TriIndex(surf);
    const double area0 = meshgen::remesh_detail::totalArea(surf);

    meshgen::RemeshReport rep;
    auto cleaned = meshgen::remesh_detail::cleanupPhase(surf, origIndex, sizes, lim, rep, 8);
    INFO("faces " << surf.tris.size() << " -> " << cleaned.tris.size()
                  << " collapses=" << rep.collapses);
    CHECK(cleaned.tris.size() < surf.tris.size());
    CHECK(meshgen::watertightReport(cleaned).watertight);
    const double area1 = meshgen::remesh_detail::totalArea(cleaned);
    CHECK(std::abs(area1 - area0) / area0 < 0.02);
    CHECK(minAngleOf(cleaned) >= lim.minAngleFloorDeg - 1e-9);

    // NOTE: a second cleanupPhase call starts a fresh 1% area budget and is
    // allowed to coarsen further; the staged driver invokes cleanupPhase once
    // per cleanup stage, where the internal cumulative guard keeps the stage
    // within budget. Stability is the no-candidate/no-collapse case, covered
    // by the min-face-quality gate test below.
}

TEST_CASE("meshgen.quality.cleanup_respects_min_face_quality") {
    auto surf = meshgen::fixtures::icosphere(1.0, 2); // subdivided: lower 2r/R
    const auto sizes = makeSizes(surf, 0.5);
    meshgen::RemeshLimits lim = qualityLimits(1.001, false); // above any possible 2r/R
    lim.coarsenFactor = 2.0;
    const auto origIndex = meshgen::TriIndex(surf);
    meshgen::RemeshReport rep;
    const auto cleaned = meshgen::remesh_detail::cleanupPhase(surf, origIndex, sizes, lim, rep, 8);
    // Every affected triangle must be at/above the target, so a threshold no
    // face meets blocks the whole cleanup.
    CHECK(rep.collapses == 0);
    CHECK(cleaned.tris.size() == surf.tris.size());
}

TEST_CASE("meshgen.quality.strict_min_face_quality_refuses_in_staged_driver") {
    auto surf = meshgen::fixtures::boxSurface({-1, -1, -1}, {1, 1, 1});
    const auto sizes = makeSizes(surf, 1.0); // coarse: no splits/collapses
    meshgen::RemeshLimits lim = qualityLimits(0.95, true); // box tris ~0.83 2r/R
    lim.surfaceGrowthRate = 1.0;
    meshgen::RemeshStageOptions opts;
    opts.useGrading = false;
    opts.useQualityCleanup = false;

    auto work = surf;
    const auto rep = meshgen::remeshSurfaceStaged(work, sizes, lim, opts);
    INFO("kept=" << rep.keptStage << " subQ=" << rep.final.subQualityTriangles
                 << " ok=" << rep.final.ok << " err=" << rep.final.error);
    CHECK_FALSE(rep.final.ok);
    CHECK(rep.final.error.find("strict min face quality") != std::string::npos);
    CHECK(rep.final.subQualityTriangles > 0);

    // Non-strict: the sub-quality set is reported but does not fail the mesh.
    meshgen::RemeshLimits limWarn = qualityLimits(0.95, false);
    auto work2 = surf;
    const auto rep2 = meshgen::remeshSurfaceStaged(work2, sizes, limWarn, opts);
    CHECK(rep2.final.ok);
    CHECK(rep2.final.subQualityTriangles > 0);
    CHECK(meshgen::watertightReport(work2).watertight);
}
