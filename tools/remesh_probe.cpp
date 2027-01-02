// CPU-only surface-remesher reproduction/calibration probe (not a doctest
// test). Loads an STL, runs the staged remesher with default settings through the
// production mesher service, prints the input/final metrics and the service
// report (stage blocks + quality histogram), and optionally writes the preview
// surface as ASCII STL.
//
// Usage:
//   remesh_probe --stl samples/Cylinder.stl [--out out.stl]
//   remesh_probe --stl in.stl --h-min 0.1 --min-size-frac 10 --gradation 1.3 \
//                --min-quality 0.05
#include "cfd/mesher_service.h"
#include "io/mesh_loader.h"

#include "meshgen/classify3d.h"
#include "meshgen/surface.h"
#include "meshgen/surface_repair.h"
#include "meshgen/triangle_quality.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <limits>
#include <map>
#include <string>
#include <vector>

namespace {

meshgen::SurfaceMesh loadSurface(const std::string& path, std::string& err) {
    meshgen::SurfaceMesh surf;
    RenderMesh rm;
    try {
        rm = loadMeshFile(path);
    } catch (const std::exception& ex) {
        err = std::string("Could not load STL: ") + ex.what();
        return surf;
    }
    if (rm.vertices.empty() || rm.indices.empty()) {
        err = "Could not load STL: no triangles found";
        return surf;
    }
    std::map<std::array<std::int64_t, 3>, std::uint32_t> weld;
    auto vid = [&](std::size_t vi) {
        const double x = rm.vertices[vi * 3 + 0];
        const double y = rm.vertices[vi * 3 + 1];
        const double z = rm.vertices[vi * 3 + 2];
        const std::array<std::int64_t, 3> key{
            static_cast<std::int64_t>(std::llround(x * 1e9)),
            static_cast<std::int64_t>(std::llround(y * 1e9)),
            static_cast<std::int64_t>(std::llround(z * 1e9))};
        auto it = weld.find(key);
        if (it != weld.end()) return it->second;
        const auto id = static_cast<std::uint32_t>(surf.verts.size());
        weld[key] = id;
        surf.verts.push_back({x, y, z});
        return id;
    };
    for (std::size_t i = 0; i + 2 < rm.indices.size(); i += 3)
        surf.tris.push_back({vid(rm.indices[i]), vid(rm.indices[i + 1]),
                             vid(rm.indices[i + 2])});
    if (surf.tris.empty()) err = "Could not load STL: no triangles found";
    return surf;
}

struct Stats {
    std::size_t tris = 0;
    std::size_t verts = 0;
    double area = 0.0;
    double minEdge = 0.0;
    double maxEdge = 0.0;
    double worstQ = 0.0;
    std::size_t subQ = 0;
    std::size_t intersections = 0;
    bool watertight = false;
};

Stats computeStats(const meshgen::SurfaceMesh& s, double minQ) {
    Stats st;
    st.tris = s.tris.size();
    st.verts = s.verts.size();
    st.minEdge = std::numeric_limits<double>::infinity();
    st.maxEdge = 0.0;
    std::map<std::pair<std::uint32_t, std::uint32_t>, char> edges;
    for (const auto& t : s.tris) {
        st.area += meshgen::repair_detail::triangleArea(s.verts[t[0]], s.verts[t[1]],
                                                        s.verts[t[2]]);
        for (int e = 0; e < 3; ++e) {
            const auto a = t[e], b = t[(e + 1) % 3];
            const auto key = std::make_pair(std::min(a, b), std::max(a, b));
            edges[key] = 1;
            const double len = std::sqrt(
                std::pow(s.verts[a][0] - s.verts[b][0], 2) +
                std::pow(s.verts[a][1] - s.verts[b][1], 2) +
                std::pow(s.verts[a][2] - s.verts[b][2], 2));
            st.minEdge = std::min(st.minEdge, len);
            st.maxEdge = std::max(st.maxEdge, len);
        }
    }
    if (st.minEdge == std::numeric_limits<double>::infinity()) st.minEdge = 0.0;
    const auto q = meshgen::assessSurfaceQuality(s, minQ);
    st.worstQ = q.worst;
    st.subQ = q.subQuality;
    st.intersections = meshgen::countSelfIntersections(s);
    st.watertight = meshgen::watertightReport(s).watertight;
    return st;
}

void printStats(const char* label, const Stats& s) {
    std::printf("%s: tris=%zu verts=%zu area=%.6g minEdge=%.6g maxEdge=%.6g "
                "watertight=%s worstQ=%.6g subQ=%zu intersections=%zu\n",
                label, s.tris, s.verts, s.area, s.minEdge, s.maxEdge,
                s.watertight ? "yes" : "no", s.worstQ, s.subQ, s.intersections);
}

void writeAsciiStl(const meshgen::SurfaceMesh& s, const std::string& path) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return;
    std::fprintf(f, "solid remesh_probe\n");
    for (const auto& t : s.tris) {
        const auto& a = s.verts[t[0]];
        const auto& b = s.verts[t[1]];
        const auto& c = s.verts[t[2]];
        const double ux = b[0] - a[0], uy = b[1] - a[1], uz = b[2] - a[2];
        const double vx = c[0] - a[0], vy = c[1] - a[1], vz = c[2] - a[2];
        const double nx = uy * vz - uz * vy;
        const double ny = uz * vx - ux * vz;
        const double nz = ux * vy - uy * vx;
        const double nl = std::sqrt(nx * nx + ny * ny + nz * nz);
        const double ox = nl > 0.0 ? nx / nl : 0.0;
        const double oy = nl > 0.0 ? ny / nl : 0.0;
        const double oz = nl > 0.0 ? nz / nl : 0.0;
        std::fprintf(f,
                     "  facet normal %.9g %.9g %.9g\n"
                     "    outer loop\n"
                     "      vertex %.9g %.9g %.9g\n"
                     "      vertex %.9g %.9g %.9g\n"
                     "      vertex %.9g %.9g %.9g\n"
                     "    endloop\n  endfacet\n",
                     ox, oy, oz, a[0], a[1], a[2], b[0], b[1], b[2], c[0], c[1], c[2]);
    }
    std::fprintf(f, "endsolid remesh_probe\n");
    std::fclose(f);
}

void usage(const char* exe) {
    std::printf(
        "Usage: %s --stl <file.stl> [options]\n"
        "  --out <file.stl>            write the preview surface as ASCII STL\n"
        "  --h-min <double>            Base Size (0 = auto/service default)\n"
        "  --min-size-frac <double>    min surface size %% of Base Size (0-100, default 10)\n"
        "  --target-pct <double>       target surface size %% of Base Size (default 100)\n"
        "  --max-tet-pct <double>      max tet size %% of Base Size (default 10000)\n"
        "  --vol-growth <double>       volume growth rate 1.0-2.0 (default 1.2)\n"
        "  --gradation <double>        size gradation ratio (1.0 off, 1.1-1.6; default 1.3)\n"
        "  --min-quality <double>      min face quality 2r/R (0 off, default 0.05)\n"
        "  --chordal-pct <double>      chordal deviation %% of Base Size (default 1)\n"
        "  --volume                    also generate the volume mesh\n"
        "  --polyhedra                 with --volume: dual polyhedral fill\n"
        "  --no-prisms                 with --volume: plain fill, no prism layers\n"
        "  --proximity                 enable proximity refinement\n"
        "  --help                      this text\n",
        exe);
}

} // namespace

int main(int argc, char** argv) {
    std::string stl, out;
    double hMin = 0.0, minSizeFrac = 10.0, gradation = 1.3, minQuality = 0.05;
    double targetPct = 100.0, maxTetPct = 10000.0, volGrowth = 1.2;
    int gradingPasses = 0, cleanupPasses = 0;
    bool volume = false;
    bool noPrisms = false;
    bool proximity = false;
    bool polyhedra = false;
    double coarsen = 0.0;
    double chordalPct = 1.0;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        auto next = [&]() -> std::string { return (i + 1 < argc) ? argv[++i] : std::string(); };
        if (a == "--stl") stl = next();
        else if (a == "--out") out = next();
        else if (a == "--h-min") hMin = std::stod(next());
        else if (a == "--min-size-frac") minSizeFrac = std::stod(next());
        else if (a == "--target-pct") targetPct = std::stod(next());
        else if (a == "--max-tet-pct") maxTetPct = std::stod(next());
        else if (a == "--vol-growth") volGrowth = std::stod(next());
        else if (a == "--gradation") gradation = std::stod(next());
        else if (a == "--min-quality") minQuality = std::stod(next());
        else if (a == "--chordal-pct") chordalPct = std::stod(next());
        else if (a == "--grading-passes") gradingPasses = std::stoi(next());
        else if (a == "--cleanup-passes") cleanupPasses = std::stoi(next());
        else if (a == "--coarsen") coarsen = std::stod(next());
        else if (a == "--volume") volume = true;
        else if (a == "--no-prisms") noPrisms = true;
        else if (a == "--polyhedra") polyhedra = true;
        else if (a == "--proximity") proximity = true;
        else if (a == "--help" || a == "-h") {
            usage(argv[0]);
            return 0;
        } else {
            std::fprintf(stderr, "Unknown argument: %s\n", a.c_str());
            usage(argv[0]);
            return 2;
        }
    }
    if (stl.empty()) {
        std::fprintf(stderr, "--stl is required\n");
        usage(argv[0]);
        return 2;
    }

    std::string err;
    const auto input = loadSurface(stl, err);
    if (!err.empty()) {
        std::fprintf(stderr, "%s\n", err.c_str());
        return 2;
    }
    const Stats inputStats = computeStats(input, 0.0);

    cfd::MesherRequest req;
    req.stlPath = stl;
    req.remeshPreview = true;
    req.volumeMesh = volume;
    req.hMin = hMin;
    req.remesh.useGrading = true;
    req.remesh.useQualityCleanup = true;
    req.remesh.proximityRefinement = proximity;
    if (noPrisms) req.remesh.prismLayers = false;
    if (polyhedra) req.coreFill = meshgen::CoreFillMode::Polyhedra;
    req.remesh.gradationRate = gradation;
    req.remesh.minSurfaceSizeFraction = minSizeFrac;
    req.remesh.minFaceQuality = minQuality;
    req.remesh.curvatureAngleDeg = 10.0;
    req.remesh.maxChordalErrorPct = chordalPct; // % of Base Size
    req.remesh.targetSurfaceSizePct = targetPct;
    req.remesh.maxSizePct = maxTetPct;
    req.remesh.volumeGrowthRate = volGrowth;
    if (gradingPasses > 0) req.remesh.gradingPasses = gradingPasses;
    if (cleanupPasses > 0) req.remesh.cleanupPasses = cleanupPasses;
    if (coarsen > 0.0) req.remesh.coarsenFactor = coarsen;

    std::printf("== remesh_probe ==\n");
    printStats("input", inputStats);
    std::printf("request: grading=%d cleanup=%d "
                "hMin=%g minSizeFrac=%g gradation=%g minQuality=%g targetPct=%g maxTetPct=%g volGrowth=%g\n",
                req.remesh.useGrading ? 1 : 0,
                req.remesh.useQualityCleanup ? 1 : 0,
                hMin, minSizeFrac, gradation,
                minQuality, targetPct, maxTetPct, volGrowth);

    const auto t0 = std::chrono::steady_clock::now();
    const cfd::MesherOutcome result = cfd::generateMeshFromStl(req, nullptr);
    const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();

    if (result.mode == cfd::MesherMode::Refused) {
        std::fprintf(stderr, "refused: %s\n", result.result.error.c_str());
        return 2;
    }
    std::printf("---\nreport:\n%s\n---\n", result.report.c_str());

    const Stats finalStats = computeStats(result.previewSurface, minQuality);
    printStats("final", finalStats);
    std::printf("runtime=%.3fs\n", dt);
    std::printf("calibration: inputTris=%zu finalTris=%zu ratio=%.3f keptStage=%s "
                "worstQ=%.6g subQ0_05=%zu intersections=%zu areaDrift=%.3g minEdge=%.6g\n",
                inputStats.tris, finalStats.tris,
                inputStats.tris > 0 ? static_cast<double>(finalStats.tris) / inputStats.tris : 0.0,
                "staged",
                finalStats.worstQ, finalStats.subQ, finalStats.intersections,
                std::fabs(finalStats.area - inputStats.area) /
                    (inputStats.area > 0.0 ? inputStats.area : 1.0),
                finalStats.minEdge);
    if (!out.empty()) {
        writeAsciiStl(result.previewSurface, out);
        std::printf("out: wrote %s (%zu triangles)\n", out.c_str(), result.previewSurface.tris.size());
    }
    return 0;
}
