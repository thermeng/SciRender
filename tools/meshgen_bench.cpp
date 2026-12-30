// Equivalence harness: meshes fixed inputs through the three changed paths and
// prints an order-sensitive hash of the resulting mesh. Same hash before and
// after an optimization => identical output.
#include "meshgen/front_recovery.h"
#include "meshgen/prism_volume.h"
#include "meshgen/surface_remesh.h"
#include "meshgen/size_field.h"
#include "meshgen/volume_mesh.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstdint>
#include <cstdio>
#include <iostream>
#include <cstring>
#include <string>
#include <vector>

using namespace meshgen;

static std::uint64_t g_fnv = 1469598103934665603ull;
static bool g_quiet = false;

static void mixBytes(const void* data, std::size_t n) {
    const auto* p = static_cast<const unsigned char*>(data);
    for (std::size_t i = 0; i < n; ++i) {
        g_fnv ^= p[i];
        g_fnv *= 1099511628211ull;
    }
}
static void mixF(double x) {
    std::uint64_t u = 0;
    std::memcpy(&u, &x, sizeof u);
    mixBytes(&u, sizeof u);
}
static void mixI(std::uint64_t x) { mixBytes(&x, sizeof x); }

static std::uint64_t hashVolumeMesh(const fvm::Mesh<3>& m) {
    g_fnv = 1469598103934665603ull;
    mixI(m.nCells());
    mixI(m.nFaces());
    mixI(m.nonManifoldFaces());
    for (const auto& v : m.vertices())
        for (int d = 0; d < 3; ++d) mixF(v[d]);
    for (std::size_t c = 0; c < m.nCells(); ++c) {
        mixI(static_cast<std::uint64_t>(c));
        for (auto v : m.cellVertices(c)) mixI(v);
    }
    for (std::size_t f = 0; f < m.nFaces(); ++f) {
        mixI(static_cast<std::uint64_t>(f));
        for (auto v : m.faceVertices(f)) mixI(v);
    }
    for (std::size_t c = 0; c < m.nCells(); ++c) mixF(m.cellVolume(c));
    return g_fnv;
}

static std::uint64_t hashSurface(const SurfaceMesh& s) {
    g_fnv = 1469598103934665603ull;
    mixI(s.verts.size());
    mixI(s.tris.size());
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) mixF(v[d]);
    for (const auto& t : s.tris)
        for (auto v : t) mixI(v);
    return g_fnv;
}

static SurfaceMesh cube(std::array<double, 3> lo, std::array<double, 3> hi) {
    SurfaceMesh s;
    const double x0 = lo[0], y0 = lo[1], z0 = lo[2];
    const double x1 = hi[0], y1 = hi[1], z1 = hi[2];
    s.verts = {{x0, y0, z0}, {x1, y0, z0}, {x1, y1, z0}, {x0, y1, z0},
               {x0, y0, z1}, {x1, y0, z1}, {x1, y1, z1}, {x0, y1, z1}};
    s.tris = {{0, 2, 1}, {0, 3, 2},  // bottom -z
              {4, 5, 6}, {4, 6, 7},  // top +z
              {0, 1, 5}, {0, 5, 4},  // front -y (diagonal 0-5 wound consistently)
              {1, 2, 6}, {1, 6, 5},  // right +x
              {2, 3, 7}, {2, 7, 6},  // back +y
              {3, 0, 4}, {3, 4, 7}}; // left -x
    return s;
}

static SurfaceMesh cylinder(std::array<double, 3> center, double radius, double z0,
                            double z1, int nSeg, int nRow) {
    SurfaceMesh s;
    const double cx = center[0], cy = center[1];
    auto ring = [&](int i, double z) {
        const double th = 2.0 * 3.14159265358979323846 * static_cast<double>(i) / nSeg;
        s.verts.push_back({cx + radius * std::cos(th), cy + radius * std::sin(th), z});
        return static_cast<std::uint32_t>(s.verts.size() - 1);
    };
    std::vector<std::vector<std::uint32_t>> rows(nRow + 1);
    for (int j = 0; j <= nRow; ++j) {
        const double z = z0 + (z1 - z0) * static_cast<double>(j) / nRow;
        for (int i = 0; i < nSeg; ++i) rows[j].push_back(ring(i, z));
    }
    for (int j = 0; j < nRow; ++j)
        for (int i = 0; i < nSeg; ++i) {
            const std::uint32_t i2 = (i + 1) % nSeg;
            const std::uint32_t a = rows[j][i], b = rows[j][i2];
            const std::uint32_t c = rows[j + 1][i2], d = rows[j + 1][i];
            s.tris.push_back({a, b, d});
            s.tris.push_back({b, c, d});
        }
    const std::uint32_t cb0 = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({cx, cy, z0});
    const std::uint32_t cb1 = static_cast<std::uint32_t>(s.verts.size());
    s.verts.push_back({cx, cy, z1});
    for (int i = 0; i < nSeg; ++i) {
        const std::uint32_t i2 = (i + 1) % nSeg;
        s.tris.push_back({cb0, rows[0][i2], rows[0][i]});        // bottom -z
        s.tris.push_back({cb1, rows[nRow][i], rows[nRow][i2]});  // top +z
    }
    return s;
}

static SurfaceMesh subdivide(const SurfaceMesh& in) {
    SurfaceMesh out = in;
    std::vector<std::array<std::uint32_t, 2>> edges;
    for (const auto& t : in.tris)
        for (int e = 0; e < 3; ++e) {
            std::uint32_t a = t[e], b = t[(e + 1) % 3];
            if (a > b) std::swap(a, b);
            edges.push_back({a, b});
        }
    std::sort(edges.begin(), edges.end());
    edges.erase(std::unique(edges.begin(), edges.end()), edges.end());
    std::vector<std::uint32_t> mid(edges.size(), UINT32_MAX);
    for (std::size_t i = 0; i < edges.size(); ++i) {
        const auto& e = edges[i];
        const auto& p = in.verts[e[0]];
        const auto& q = in.verts[e[1]];
        out.verts.push_back({(p[0] + q[0]) * 0.5, (p[1] + q[1]) * 0.5, (p[2] + q[2]) * 0.5});
        mid[i] = static_cast<std::uint32_t>(out.verts.size() - 1);
    }
    auto midId = [&](std::uint32_t a, std::uint32_t b) {
        if (a > b) std::swap(a, b);
        const auto it = std::lower_bound(edges.begin(), edges.end(), std::array<std::uint32_t, 2>{a, b});
        return mid[static_cast<std::size_t>(it - edges.begin())];
    };
    out.tris.clear();
    for (const auto& t : in.tris) {
        const std::uint32_t a = t[0], b = t[1], c = t[2];
        const std::uint32_t ab = midId(a, b), bc = midId(b, c), ca = midId(c, a);
        out.tris.push_back({a, ab, ca});
        out.tris.push_back({ab, b, bc});
        out.tris.push_back({ca, bc, c});
        out.tris.push_back({ab, bc, ca});
    }
    return out;
}

static SizeField makeField(const SurfaceMesh& s, double hMin, double growth, double hMax) {
    SizeFieldLimits lim;
    lim.hMin = hMin;
    lim.growth = growth;
    lim.hMax = hMax;
    double mn[3] = {1e300, 1e300, 1e300}, mx[3] = {-1e300, -1e300, -1e300};
    for (const auto& v : s.verts)
        for (int d = 0; d < 3; ++d) {
            mn[d] = std::min(mn[d], v[d]);
            mx[d] = std::max(mx[d], v[d]);
        }
    for (int d = 0; d < 3; ++d) {
        mn[d] -= 1.0;
        mx[d] += 1.0;
    }
    return SizeField(s, {mn[0], mn[1], mn[2]}, {mx[0], mx[1], mx[2]}, lim);
}

struct Case {
    const char* name;
    SurfaceMesh surf;
    std::array<double, 3> lo, hi;
    std::array<double, 3> seed;
};

static void runCase(const Case& c, const char* kind) {
    if (std::string(kind) == "prism") {
        auto w = watertightReport(c.surf);
        std::printf("  [wt] tris=%d deg=%d open=%d nmEdge=%d nmVert=%d\n", w.tris, w.degenerate,
                    w.openEdges, w.nonManifoldEdges, w.nonManifoldVerts);
        PrismVolumeSettings ps;
        ps.layers.nLayers = 3;
        ps.layers.firstLayerThickness = 0.4;
        ps.layers.expansionRatio = 1.3;
        ps.layers.totalThickness = 0.0;
        ps.hMax = 4.0;
        ps.seed = c.seed;
        PrismVolumeReport rep;
        auto m = generatePrismVolumeMesh(c.surf, c.lo, c.hi, ps, rep);
        if (!g_quiet) std::printf("%-24s PRISM   cells=%zu faces=%zu verts=%zu nm=%zu vol=%.6f h=%016llx err=%s\n", c.name,
                    m.nCells(), m.nFaces(), m.vertices().size(), m.nonManifoldFaces(),
                    rep.fluidVolume, static_cast<unsigned long long>(hashVolumeMesh(m)),
                    rep.error.empty() ? "-" : rep.error.c_str());
    } else if (std::string(kind) == "volume") {
        VolumeMeshSettings vs;
        vs.hMin = 0.5;
        vs.hMax = 6.0;
        vs.seed = c.seed;
        VolumeMeshReport rep;
        auto m = generateVolumeMesh(c.surf, c.lo, c.hi, vs, rep);
        if (!g_quiet) std::printf("%-24s VOLUME  cells=%zu faces=%zu verts=%zu nm=%zu vol=%.6f h=%016llx err=%s\n", c.name,
                    m.nCells(), m.nFaces(), m.vertices().size(), m.nonManifoldFaces(),
                    rep.fluidVolume, static_cast<unsigned long long>(hashVolumeMesh(m)),
                    rep.error.empty() ? "-" : rep.error.c_str());
    } else {
        SizeField sf = makeField(c.surf, 0.3, 1.6, 3.0);
        RemeshLimits lim;
        lim.iterations = 3;
        SurfaceMesh s = c.surf;
        RemeshReport rep = remeshSurface(s, sf, lim);
        if (!g_quiet) std::printf("%-24s REMESH  tris=%zu h=%016llx ok=%d err=%s\n", c.name, s.tris.size(),
                    static_cast<unsigned long long>(hashSurface(s)), rep.ok ? 1 : 0,
                    rep.error.empty() ? "-" : rep.error.c_str());
    }
}

static double benchCase(const Case& c, const char* kind, int reps) {
    g_quiet = true;
    const auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < reps; ++i) runCase(c, kind);
    const auto t1 = std::chrono::steady_clock::now();
    g_quiet = false;
    return std::chrono::duration<double, std::milli>(t1 - t0).count() / reps;
}

// Adjacency micro-benchmark (kept from the old tools/meshgen_bench.cpp) plus
// the end-to-end equivalence/benchmark harness for the volume/remesh paths:
//   meshgen_bench.exe adj          buildTetAdjacency timing, 200k tets
//   meshgen_bench.exe              order-sensitive hashes of 8 fixed meshes
//   meshgen_bench.exe bench        per-case milliseconds, 5 reps each
// Same hashes before/after a change => identical output; use bench for timing.
static int adjacencyBench() {
    const int N = 200000;
    std::vector<std::array<std::uint32_t, 4>> tets;
    tets.reserve(N);
    for (int i = 0; i < N; ++i)
        tets.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(i + 1),
                        static_cast<std::uint32_t>(i + 2), static_cast<std::uint32_t>(i + 3)});
    const auto t0 = std::chrono::high_resolution_clock::now();
    const auto adj = meshgen::buildTetAdjacency(std::move(tets));
    const auto t1 = std::chrono::high_resolution_clock::now();
    std::cout << "adj N=" << N << ": "
              << std::chrono::duration<double, std::milli>(t1 - t0).count() << " ms faces="
              << adj.faceToTets.size() << " edges=" << adj.edgeUse.size() << "\n";
    return 0;
}

int main(int argc, char** argv) {
    const std::string mode = argc > 1 ? argv[1] : "hash";
    if (mode == "adj") return adjacencyBench();
    const bool bench = mode == "bench";
    const int reps = bench ? 5 : 1;
    const auto cubeSurf = cube({0.0, 0.0, 0.0}, {10.0, 10.0, 10.0});
    const auto cylSurf = cylinder({20.0, 20.0, 0.0}, 3.0, 0.0, 10.0, 48, 6);
    const auto cubeFine = subdivide(cubeSurf);
    const auto cyl2Surf = cylinder({20.0, 20.0, 0.0}, 1.5, 0.0, 4.0, 32, 4);

    const Case cubeCase{"cube/prism3", cubeSurf, {-2.0, -2.0, -2.0}, {12.0, 12.0, 12.0}, {-1.0, -1.0, -1.0}};
    const Case cyl2Case{"cyl2/prism3", cyl2Surf, {10.0, 10.0, -1.0}, {30.0, 30.0, 5.0}, {11.0, 11.0, 2.0}};
    const Case cylCase{"cylinder/prism3", cylSurf, {10.0, 10.0, -1.0}, {30.0, 30.0, 11.0}, {11.0, 11.0, 5.0}};
    const Case cubeVol{"cube/volume", cubeSurf, {-2.0, -2.0, -2.0}, {12.0, 12.0, 12.0}, {-1.0, -1.0, -1.0}};
    const Case cylVol{"cylinder/volume", cylSurf, {10.0, 10.0, -1.0}, {30.0, 30.0, 11.0}, {11.0, 11.0, 5.0}};
    const Case cubeRemesh{"cube4x4/remesh", cubeFine, {-2.0, -2.0, -2.0}, {12.0, 12.0, 12.0}, {-1.0, -1.0, -1.0}};
    const Case cylRemesh{"cylinder/remesh", cylSurf, {10.0, 10.0, -1.0}, {30.0, 30.0, 11.0}, {11.0, 11.0, 5.0}};

    if (bench) {
        const struct { const Case& c; const char* k; } cases[] = {
            {cyl2Case, "prism"}, {cylCase, "prism"}, {cubeVol, "volume"},
            {cylVol, "volume"}, {cyl2Case, "volume"}, {cubeRemesh, "remesh"},
            {cylRemesh, "remesh"}, {cyl2Case, "remesh"},
        };
        for (const auto& e : cases)
            std::printf("BENCH %-24s %-8s %8.2f ms\n", e.c.name, e.k, benchCase(e.c, e.k, reps));
        return 0;
    }
    runCase(cyl2Case, "prism");
    runCase(cylCase, "prism");
    runCase(cubeVol, "volume");
    runCase(cylVol, "volume");
    runCase(cyl2Case, "volume");
    runCase(cubeRemesh, "remesh");
    runCase(cylRemesh, "remesh");
    runCase(cyl2Case, "remesh");
    return 0;
}