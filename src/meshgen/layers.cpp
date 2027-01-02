#include "meshgen/layers.h"

#include "meshgen/classify3d.h"
#include "meshgen/geometry_common.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <set>
#include <unordered_map>
#include <vector>

namespace meshgen {
namespace {

using Pt = std::array<double, 3>;

Pt sub(const Pt& a, const Pt& b) { return {a[0] - b[0], a[1] - b[1], a[2] - b[2]}; }
double dot(const Pt& a, const Pt& b) { return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; }
double len(const Pt& a) { return std::sqrt(dot(a, a)); }

struct MiterDirections {
    std::vector<double> guardRoom; // room along patch normals for sharp vertices
    std::vector<char> use;
};

bool solve3(double a[3][3], const double b[3], double* x) {
    double m[3][4];
    for (int i = 0; i < 3; ++i) {
        for (int j = 0; j < 3; ++j) m[i][j] = a[i][j];
        m[i][3] = b[i];
    }
    for (int col = 0; col < 3; ++col) {
        int piv = col;
        for (int r = col + 1; r < 3; ++r)
            if (std::abs(m[r][col]) > std::abs(m[piv][col])) piv = r;
        if (std::abs(m[piv][col]) < 1e-15) return false;
        if (piv != col)
            for (int c = col; c < 4; ++c) std::swap(m[col][c], m[piv][c]);
        for (int r = col + 1; r < 3; ++r) {
            const double f = m[r][col] / m[col][col];
            for (int c = col; c < 4; ++c) m[r][c] -= f * m[col][c];
        }
    }
    for (int i = 2; i >= 0; --i) {
        for (int j = i + 1; j < 3; ++j) m[i][3] -= m[i][j] * x[j];
        x[i] = m[i][3] / m[i][i];
    }
    return true;
}

// For vertices on sharp edges, an averaged-normal offset can leave a gap at
// convex rims and make side/cap prisms overlap in the corner. The miter
// vector m with n_i·m = 1 is computed as a validity/guard test: a usable,
// outside-solid miter lets the vertex use the tighter miter guard room. The
// offset itself still uses the smoothed vertex normal (see
// buildBoundaryLayers), which keeps the front recoverable.
MiterDirections computeMiterDirections(const SurfaceMesh& wall, bool extrudeInward,
                                      double sharpAngleDeg, double guardSearchRadius) {
    MiterDirections out;
    const int nv = static_cast<int>(wall.verts.size());
    const int nf = static_cast<int>(wall.tris.size());
    out.guardRoom.assign(nv, 0.0);
    out.use.assign(nv, 0);
    if (nv == 0 || nf == 0) return out;

    std::vector<Pt> fn(static_cast<std::size_t>(nf));
    std::vector<double> fa(static_cast<std::size_t>(nf), 0.0);
    for (int t = 0; t < nf; ++t) {
        const auto& a = wall.verts[wall.tris[static_cast<std::size_t>(t)][0]];
        const auto& b = wall.verts[wall.tris[static_cast<std::size_t>(t)][1]];
        const auto& c = wall.verts[wall.tris[static_cast<std::size_t>(t)][2]];
        const Pt u{b[0] - a[0], b[1] - a[1], b[2] - a[2]};
        const Pt v{c[0] - a[0], c[1] - a[1], c[2] - a[2]};
        const Pt n{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                   u[0] * v[1] - u[1] * v[0]};
        const double l = len(n);
        if (l > 0.0) {
            fn[static_cast<std::size_t>(t)] = {n[0] / l, n[1] / l, n[2] / l};
            fa[static_cast<std::size_t>(t)] = 0.5 * l;
        }
    }

    // Same edges/faces as the old std::map<pair, vector<uint32_t>>, but one
    // sorted array with the incident ids inline: no map node and no per-edge
    // heap block per wall build. Sorting the (edge, face) pairs first keeps
    // the iteration order identical to std::map, so the union-find roots
    // and every derived value stay bit-for-bit the same.
    struct EdgeFaces {
        std::pair<std::uint32_t, std::uint32_t> key;
        std::uint32_t f[2];
        std::uint32_t n = 0;
    };
    std::vector<std::pair<std::pair<std::uint32_t, std::uint32_t>, std::uint32_t>>
        edgeFacePairs;
    edgeFacePairs.reserve(static_cast<std::size_t>(nf) * 3);
    for (int t = 0; t < nf; ++t)
        for (int e = 0; e < 3; ++e) {
            auto a = wall.tris[static_cast<std::size_t>(t)][static_cast<std::size_t>(e)];
            auto b = wall.tris[static_cast<std::size_t>(t)]
                           [static_cast<std::size_t>((e + 1) % 3)];
            if (a > b) std::swap(a, b);
            edgeFacePairs.push_back({{a, b}, static_cast<std::uint32_t>(t)});
        }
    std::sort(edgeFacePairs.begin(), edgeFacePairs.end(),
              [](const auto& x, const auto& y) { return x.first < y.first; });
    std::vector<EdgeFaces> edgeFaces;
    edgeFaces.reserve(edgeFacePairs.size());
    for (const auto& [key, t] : edgeFacePairs) {
        if (!edgeFaces.empty() && edgeFaces.back().key == key) {
            EdgeFaces& ef = edgeFaces.back();
            if (ef.n < 2) ef.f[ef.n] = t;
            ++ef.n;
        } else {
            edgeFaces.push_back(EdgeFaces{key, {t, 0}, 1});
        }
    }

    std::vector<int> parent(static_cast<std::size_t>(nf));
    for (int i = 0; i < nf; ++i) parent[i] = i;
    auto find = [&parent](int x) {
        while (parent[x] != x) {
            parent[x] = parent[parent[x]];
            x = parent[x];
        }
        return x;
    };
    auto unite = [&parent, &find](int a, int b) {
        a = find(a);
        b = find(b);
        if (a != b) parent[b] = a;
    };

    std::vector<std::vector<int>> vfaces(static_cast<std::size_t>(nv));
    std::vector<char> vSharp(static_cast<std::size_t>(nv), 0);
    const double sharpRad = 3.14159265358979323846 * sharpAngleDeg / 180.0;
    for (const auto& ef : edgeFaces) {
        if (ef.n != 2) continue;
        const int f0 = static_cast<int>(ef.f[0]);
        const int f1 = static_cast<int>(ef.f[1]);
        const double c = std::clamp(dot(fn[f0], fn[f1]), -1.0, 1.0);
        if (std::acos(c) > sharpRad) {
            vSharp[ef.key.first] = 1;
            vSharp[ef.key.second] = 1;
        } else {
            unite(f0, f1);
        }
    }
    for (int t = 0; t < nf; ++t)
        for (const auto v : wall.tris[static_cast<std::size_t>(t)])
            vfaces[v].push_back(t);

    std::map<int, Pt> psum;
    std::map<int, double> par;
    for (int t = 0; t < nf; ++t) {
        const int r = find(t);
        for (int d = 0; d < 3; ++d) psum[r][d] += fn[t][d] * fa[t];
        par[r] += fa[t];
    }
    std::map<int, Pt> pnorm;
    for (auto& [r, s] : psum) {
        if (par[r] <= 0.0) continue;
        const double l = len(s);
        if (l > 0.0) pnorm[r] = {s[0] / l, s[1] / l, s[2] / l};
    }

    const SurfaceClassifier solid(wall);
    TriIndex wallIndex(wall);
    std::vector<std::vector<std::uint32_t>> guardTris(static_cast<std::size_t>(nv));
    std::vector<std::vector<std::uint32_t>> guardNbrs(static_cast<std::size_t>(nv));
    for (int t = 0; t < nf; ++t) {
        for (const auto v : wall.tris[static_cast<std::size_t>(t)])
            guardTris[v].push_back(static_cast<std::uint32_t>(t));
        for (int e = 0; e < 3; ++e) {
            const auto a = wall.tris[static_cast<std::size_t>(t)][static_cast<std::size_t>(e)];
            const auto b = wall.tris[static_cast<std::size_t>(t)]
                           [static_cast<std::size_t>((e + 1) % 3)];
            guardNbrs[a].push_back(b);
            guardNbrs[b].push_back(a);
        }
    }
    for (int v = 0; v < nv; ++v) {
        if (!vSharp[v]) continue;
        std::vector<int> roots;
        for (const int t : vfaces[v]) {
            const int r = find(t);
            if (std::find(roots.begin(), roots.end(), r) == roots.end()) roots.push_back(r);
        }
        std::vector<Pt> ns;
        for (const int r : roots) {
            const auto it = pnorm.find(r);
            if (it == pnorm.end()) continue;
            bool dup = false;
            for (const auto& n : ns)
                if (dot(n, it->second) > 0.999) { dup = true; break; }
            if (!dup) ns.push_back(it->second);
        }
        if (ns.size() < 2) continue;
        {
            std::set<std::uint32_t> exclude;
            for (const auto x : guardTris[v]) exclude.insert(x);
            for (const auto u : guardNbrs[v])
                for (const auto x : guardTris[u]) exclude.insert(x);
            double minRoom = guardSearchRadius;
            for (const auto& n : ns) {
                const Pt neg{-n[0], -n[1], -n[2]};
                const double fwd = wallIndex.rayDistance(wall.verts[v], n, exclude, guardSearchRadius);
                const double bwd = wallIndex.rayDistance(wall.verts[v], neg, exclude, guardSearchRadius);
                minRoom = std::min(minRoom, fwd);
                minRoom = std::min(minRoom, bwd);
            }
            out.guardRoom[v] = std::isfinite(minRoom) ? minRoom : guardSearchRadius;
        }
        Pt m{0.0, 0.0, 0.0};
        if (ns.size() == 2) {
            const double c = std::clamp(dot(ns[0], ns[1]), -0.999999, 0.999999);
            if (1.0 + c < 1e-12) continue;
            m = {(ns[0][0] + ns[1][0]) / (1.0 + c),
                 (ns[0][1] + ns[1][1]) / (1.0 + c),
                 (ns[0][2] + ns[1][2]) / (1.0 + c)};
        } else {
            double ata[3][3] = {{0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}, {0.0, 0.0, 0.0}};
            double at1[3] = {0.0, 0.0, 0.0};
            for (const auto& n : ns) {
                for (int i = 0; i < 3; ++i) {
                    at1[i] += n[i];
                    for (int j = 0; j < 3; ++j) ata[i][j] += n[i] * n[j];
                }
            }
            if (!solve3(ata, at1, m.data())) continue;
            bool ok = true;
            for (const auto& n : ns)
                if (std::abs(dot(n, m) - 1.0) > 1e-6) ok = false;
            if (!ok) continue;
        }
        if (len(m) < 1e-12) continue;
        const Pt check = extrudeInward ? sub(wall.verts[v], m) : (Pt{wall.verts[v][0] + m[0],
                                                                     wall.verts[v][1] + m[1],
                                                                     wall.verts[v][2] + m[2]});
        if (solid.inside(check)) continue; // concave/invalid miter stays smooth
        out.use[v] = 1;
    }
    return out;
}

} // namespace

std::string validateBoundaryLayerSettings(const BoundaryLayerSettings& s) {
    if (s.nLayers < 1 || s.nLayers > 255)
        return "boundary layers: nLayers must be in [1, 255]";
    if (!(s.expansionRatio >= 1.0 && s.expansionRatio <= 2.0))
        return "boundary layers: expansionRatio must be in [1, 2]";
    if (s.minThicknessPct < 0.0 || s.minThicknessPct > 100.0)
        return "boundary layers: minThicknessPct must be in [0, 100]";
    if (!(s.gapFillPct > 0.0 && s.gapFillPct <= 100.0))
        return "boundary layers: gapFillPct must be in (0, 100]";
    if (s.maxFaceThicknessRatio < 0.0)
        return "boundary layers: maxFaceThicknessRatio must be >= 0";
    if (s.nSmoothSurfaceNormals < 0)
        return "boundary layers: nSmoothSurfaceNormals must be >= 0";
    if (s.layerRetries < 0)
        return "boundary layers: layerRetries must be >= 0";
    if (s.totalThickness < 0.0 || s.firstLayerThickness < 0.0)
        return "boundary layers: thicknesses must be >= 0";
    if (!std::isfinite(s.firstAspectRatio) || s.firstAspectRatio < 0.0)
        return "boundary layers: firstAspectRatio must be finite and >= 0 (0 = off)";
    return {};
}

BoundaryLayerMesh buildBoundaryLayers(const SurfaceMesh& wall,
                                      const BoundaryLayerSettings& settings,
                                      BoundaryLayerReport& report) {
    report = BoundaryLayerReport{};
    auto fail = [&](const std::string& msg) {
        report.error = msg;
        return BoundaryLayerMesh{};
    };
    if (wall.tris.empty()) return fail("boundary layers: empty wall surface");
    if (const std::string invalid = validateBoundaryLayerSettings(settings);
        !invalid.empty())
        return fail(invalid);
    for (const auto& t : wall.tris)
        if (t[0] >= wall.verts.size() || t[1] >= wall.verts.size() || t[2] >= wall.verts.size())
            return fail("boundary layers: wall index out of range");

    double wallMin[3] = {std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::infinity(),
                         std::numeric_limits<double>::infinity()};
    double wallMax[3] = {-std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity(),
                         -std::numeric_limits<double>::infinity()};
    for (const auto& p : wall.verts)
        for (int d = 0; d < 3; ++d) {
            wallMin[d] = std::min(wallMin[d], p[d]);
            wallMax[d] = std::max(wallMax[d], p[d]);
        }
    const double wallExtent = std::max({wallMax[0] - wallMin[0], wallMax[1] - wallMin[1],
                                       wallMax[2] - wallMin[2]});
    double totalThickness = settings.totalThickness;
    double firstLayerThickness = settings.firstLayerThickness;
    if (firstLayerThickness == 0.0 && totalThickness == 0.0 &&
        !(settings.firstAspectRatio > 0.0))
        totalThickness = 0.01 * wallExtent;

    // Layer schedule: total = t1 (1 + r + r^2 + ...).
    double series = 0.0;
    for (int l = 0; l < settings.nLayers; ++l)
        series += std::pow(settings.expansionRatio, l);
    double t1 = firstLayerThickness;
    if (!(t1 > 0.0) && !(settings.firstAspectRatio > 0.0)) {
        if (!(totalThickness > 0.0) || series <= 0.0)
            return fail("boundary layers: thickness must be > 0");
        t1 = totalThickness / series;
    }
    // Per-vertex first thickness: aspect-ratio offset derives it from the
    // local mean incident edge length; otherwise the scalar schedule.
    std::vector<double> t1PerVertex(wall.verts.size(), t1);
    if (settings.firstAspectRatio > 0.0) {
        std::vector<double> esum(wall.verts.size(), 0.0);
        std::vector<int> ecnt(wall.verts.size(), 0);
        for (const auto& t : wall.tris)
            for (int e = 0; e < 3; ++e) {
                const std::uint32_t a = t[static_cast<std::size_t>(e)];
                const std::uint32_t b = t[static_cast<std::size_t>((e + 1) % 3)];
                const double dx = wall.verts[a][0] - wall.verts[b][0];
                const double dy = wall.verts[a][1] - wall.verts[b][1];
                const double dz = wall.verts[a][2] - wall.verts[b][2];
                const double len = std::sqrt(dx * dx + dy * dy + dz * dz);
                esum[a] += len;
                ecnt[a] += 1;
                esum[b] += len;
                ecnt[b] += 1;
            }
        const double fallback =
            totalThickness > 0.0 && series > 0.0 ? totalThickness / series : 0.01 * wallExtent;
        for (std::size_t v = 0; v < wall.verts.size(); ++v) {
            const double avg = ecnt[v] > 0 ? esum[v] / ecnt[v] : fallback;
            t1PerVertex[v] = avg / settings.firstAspectRatio;
        }
        double sumT1 = 0.0;
        for (const double x : t1PerVertex) sumT1 += x;
        t1 = wall.verts.empty() ? 0.0 : sumT1 / static_cast<double>(wall.verts.size());
    }
    auto cumAt = [&](std::size_t v, int s) {
        if (s <= 0) return 0.0;
        const double r = settings.expansionRatio;
        const double tv = t1PerVertex[v];
        return r == 1.0 ? tv * s : tv * (std::pow(r, s) - 1.0) / (r - 1.0);
    };
    std::vector<double> layerThickness(static_cast<std::size_t>(settings.nLayers));
    std::vector<double> cumulative(static_cast<std::size_t>(settings.nLayers) + 1, 0.0);
    for (int l = 0; l < settings.nLayers; ++l) {
        layerThickness[static_cast<std::size_t>(l)] = t1 * std::pow(settings.expansionRatio, l);
        cumulative[static_cast<std::size_t>(l + 1)] =
            cumulative[static_cast<std::size_t>(l)] + layerThickness[static_cast<std::size_t>(l)];
    }
    report.firstLayer = t1;
    report.totalThickness = cumulative.back();
    report.requestedTotalThickness = cumulative.back();
    report.achievedTotalThickness = cumulative.back();
    report.wallFaces = wall.tris.size();

    // Area-weighted vertex normals, then Laplacian smoothing passes.
    std::vector<Pt> normal(wall.verts.size(), Pt{0.0, 0.0, 0.0});
    std::vector<double> vertexArea(wall.verts.size(), 0.0);
    std::vector<std::vector<std::uint32_t>> vertNbrs(wall.verts.size());
    for (const auto& t : wall.tris) {
        const Pt u = sub(wall.verts[t[1]], wall.verts[t[0]]);
        const Pt v = sub(wall.verts[t[2]], wall.verts[t[0]]);
        const Pt n{u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2],
                   u[0] * v[1] - u[1] * v[0]}; // 2A * unit normal
        for (const auto vtx : t) {
            for (int d = 0; d < 3; ++d) normal[vtx][static_cast<std::size_t>(d)] += n[static_cast<std::size_t>(d)];
            vertexArea[vtx] += 0.5 * len(n);
        }
        for (int e = 0; e < 3; ++e) {
            const auto a = t[static_cast<std::size_t>(e)];
            const auto b = t[static_cast<std::size_t>((e + 1) % 3)];
            vertNbrs[a].push_back(b);
            vertNbrs[b].push_back(a);
        }
    }
    for (auto& n : normal) {
        const double l = len(n);
        if (l > 0.0)
            for (double& x : n) x /= l;
    }
    for (auto& nb : vertNbrs) {
        std::sort(nb.begin(), nb.end());
        nb.erase(std::unique(nb.begin(), nb.end()), nb.end());
    }
    for (int pass = 0; pass < settings.nSmoothSurfaceNormals; ++pass) {
        std::vector<Pt> next = normal;
        for (std::size_t v = 0; v < normal.size(); ++v) {
            if (vertNbrs[v].empty()) continue;
            Pt avg{0.0, 0.0, 0.0};
            for (const auto u : vertNbrs[v])
                for (int d = 0; d < 3; ++d) avg[static_cast<std::size_t>(d)] += normal[u][static_cast<std::size_t>(d)];
            for (double& x : avg) x /= static_cast<double>(vertNbrs[v].size());
            Pt blended{0.5 * normal[v][0] + 0.5 * avg[0], 0.5 * normal[v][1] + 0.5 * avg[1],
                       0.5 * normal[v][2] + 0.5 * avg[2]};
            const double l = len(blended);
            if (l > 0.0)
                for (double& x : blended) x /= l;
            next[v] = blended;
        }
        normal = next;
    }

    // Sharp edges need a miter-based guard. The smoothed vertex normal is
    // wrong there, but replacing the offset direction with the miter changed
    // the front/recovery behavior, so offsets stay on the smoothed normal.
    // The miter validity/guard room still limits the stack height.
    const double layerRatio = settings.gapFillPct / 100.0;
    const double guardSearch = (layerRatio > 0.0 && cumulative.back() > 0.0)
                                  ? cumulative.back() * 4.0 / layerRatio
                                  : 0.0;
    const MiterDirections miters =
        computeMiterDirections(wall, settings.extrudeInward, 30.0, guardSearch);
    // Offsets intentionally use the smoothed normal at every vertex; the
    // miter result is used only through miters.use/guardRoom below.
    std::vector<Pt> offsetDir = normal;
    std::vector<double> offsetScale(wall.verts.size(), 1.0);

    // Medial guard per vertex: only wall vertices roughly along the normal
    // direction limit the extrusion (coplanar neighbours must not), and a face
    // may never be thicker than a fraction of its size.
    double wallArea = 0.0;
    for (const auto& t : wall.tris) {
        const Pt u = sub(wall.verts[t[1]], wall.verts[t[0]]);
        const Pt w = sub(wall.verts[t[2]], wall.verts[t[0]]);
        wallArea += 0.5 * len(Pt{u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                                u[0] * w[1] - u[1] * w[0]});
    }
    report.wallArea = wallArea;
    std::vector<double> shortestEdge(wall.verts.size(), std::numeric_limits<double>::infinity());
    for (const auto& t : wall.tris)
        for (int e = 0; e < 3; ++e) {
            const auto a = t[static_cast<std::size_t>(e)];
            const auto b = t[static_cast<std::size_t>((e + 1) % 3)];
            const double l = len(sub(wall.verts[a], wall.verts[b]));
            shortestEdge[a] = std::min(shortestEdge[a], l);
            shortestEdge[b] = std::min(shortestEdge[b], l);
        }
    std::vector<double> maxPlaneDistance(wall.verts.size(), std::numeric_limits<double>::infinity());
    {
        // Medial guard: the room along the extrusion direction, measured by
        // casting rays both ways from each vertex and taking the first wall
        // triangle hit (the local surface stencil is excluded). Forward
        // catches a gap or a concave wall in the way; backward bounds a
        // convex body, whose offset surface folds at its curvature radius.
        // Beyond searchRadius the term cannot bind (ratio * radius is the
        // whole requested stack), so the queries are capped there.
        const double extrudeSign = settings.extrudeInward ? -1.0 : 1.0;
        double maxScale = 1.0;
        for (const double s : offsetScale) maxScale = std::max(maxScale, s);
        if (!(layerRatio > 0.0) || !(cumulative.back() > 0.0)) {
            for (std::size_t v = 0; v < wall.verts.size(); ++v) maxPlaneDistance[v] = 0.0;
        } else {
            const double searchRadius = cumulative.back() * maxScale / layerRatio;
            std::vector<std::vector<std::uint32_t>> vertTris(wall.verts.size());
            for (std::uint32_t ti = 0; ti < wall.tris.size(); ++ti)
                for (const auto v : wall.tris[ti]) vertTris[v].push_back(ti);
            const TriIndex wallIndex(wall);
            for (std::size_t v = 0; v < wall.verts.size(); ++v) {
                double cap = std::numeric_limits<double>::infinity();
                if (settings.maxFaceThicknessRatio > 0.0 && std::isfinite(shortestEdge[v]))
                    cap = settings.maxFaceThicknessRatio * shortestEdge[v];
                std::set<std::uint32_t> exclude;
                for (const auto x : vertTris[v]) exclude.insert(x);
                for (const auto u : vertNbrs[v])
                    for (const auto x : vertTris[u]) exclude.insert(x);
                const Pt fwd{extrudeSign * normal[v][0], extrudeSign * normal[v][1],
                             extrudeSign * normal[v][2]};
                const Pt bwd{-fwd[0], -fwd[1], -fwd[2]};
                double normalMedial = wallIndex.rayDistance(wall.verts[v], fwd, exclude, searchRadius);
                normalMedial = std::min(
                    normalMedial, wallIndex.rayDistance(wall.verts[v], bwd, exclude, searchRadius));
                if (!std::isfinite(normalMedial)) normalMedial = searchRadius;
                if (miters.use[v]) {
                    const double room = std::min(miters.guardRoom[v], normalMedial);
                    maxPlaneDistance[v] = layerRatio * room;
                    maxPlaneDistance[v] = std::min(maxPlaneDistance[v], cap);
                    continue;
                }
                const double scale = std::max(1e-12, offsetScale[v]);
                maxPlaneDistance[v] = normalMedial / scale;
                maxPlaneDistance[v] = std::min(maxPlaneDistance[v], layerRatio * normalMedial / scale);
                maxPlaneDistance[v] = std::min(maxPlaneDistance[v], cap);
            }
        }
    }

    // Supported layers per vertex: each vertex rises as far as its medial and
    // shortest-edge guards allow. The stack is terraced, so a triangle ends at
    // the minimum of its three vertices and a vertex that can go higher gets a
    // "tent" cell above it (a wedge with a collapsed edge, or a pyramid).
    std::vector<int> supported(wall.verts.size(), 0);
    int maxSupported = 0;
    int minBuilt = std::numeric_limits<int>::max();
    double minBuiltThickness = std::numeric_limits<double>::infinity();
    double minSupported = std::numeric_limits<double>::infinity();
    for (const double m : maxPlaneDistance) minSupported = std::min(minSupported, m);
    if (!std::isfinite(minSupported)) minSupported = 0.0; // no guard ever bound
    report.minSupportedThickness = minSupported;
    // Minimum-thickness floor: a stack thinner than this share of the
    // schedule's total is retracted to zero rather than left as a sliver.
    double minFirstLayer = std::numeric_limits<double>::infinity();
    for (std::size_t v = 0; v < wall.verts.size(); ++v) {
        const double totalV = cumAt(v, settings.nLayers);
        int s = 0;
        double offset = 0.0;
        for (int l = 0; l < settings.nLayers; ++l) {
            const double t = t1PerVertex[v] * std::pow(settings.expansionRatio, l);
            if (offset + t > maxPlaneDistance[v] + 1e-12) break;
            offset += t;
            ++s;
        }
        if (s > 0 && settings.minThicknessPct > 0.0 &&
            cumAt(v, s) < settings.minThicknessPct / 100.0 * totalV)
            s = 0;
        // A hole in the boundary layer is worse than a locally thinner one:
        // where the requested first layer does not fit but the room is above
        // the floor, build a compressed first layer instead of nothing. The
        // node offset already clamps it to maxPlaneDistance[v].
        if (s == 0 && maxPlaneDistance[v] >= settings.minThicknessPct / 100.0 * totalV)
            s = 1;
        if (s > 0)
            minFirstLayer = std::min(minFirstLayer, std::min(cumAt(v, 1), maxPlaneDistance[v]));
        supported[v] = s;
        report.collapsedLayers += static_cast<std::size_t>(settings.nLayers - s);
        if (s == 0) ++report.zeroLayerVertices;
        else {
            minBuilt = std::min(minBuilt, s);
            minBuiltThickness = std::min(
                minBuiltThickness,
                std::min(cumAt(v, s), maxPlaneDistance[v]));
        }
        maxSupported = std::max(maxSupported, s);
    }
    if (minBuilt != std::numeric_limits<int>::max())
        report.minLayersBuilt = static_cast<std::size_t>(minBuilt);
    report.achievedMinThickness = std::isfinite(minBuiltThickness) ? minBuiltThickness : 0.0;
    report.minFirstLayer = std::isfinite(minFirstLayer) ? minFirstLayer : 0.0;
    if (maxSupported <= 0) {
        report.zeroLayerAreaFraction = 1.0;
        return fail("E_LAYER_COLLAPSE: no wall vertex supports a full layer");
    }
    report.layersBuilt = static_cast<std::size_t>(maxSupported);
    // Wall area that gets no prism at all (all three vertices collapsed).
    {
        double zeroArea = 0.0;
        for (const auto& t : wall.tris) {
            if (supported[t[0]] != 0 || supported[t[1]] != 0 || supported[t[2]] != 0) continue;
            const Pt u = sub(wall.verts[t[1]], wall.verts[t[0]]);
            const Pt w = sub(wall.verts[t[2]], wall.verts[t[0]]);
            zeroArea += 0.5 * len(Pt{u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2],
                                    u[0] * w[1] - u[1] * w[0]});
        }
        report.zeroLayerAreaFraction = wallArea > 0.0 ? zeroArea / wallArea : 0.0;
    }

    // Prism block: one node per (wall vertex, level).
    std::vector<Pt> positions;
    std::vector<int> nodeLevel; // layer level of each node
    std::vector<std::vector<std::size_t>> cells;
    std::vector<std::vector<std::vector<std::size_t>>> cellFaces;
    std::unordered_map<std::uint64_t, std::uint32_t> ids;
    auto node = [&](std::uint32_t v, int level) -> std::uint32_t {
        const std::uint64_t key =
            (static_cast<std::uint64_t>(v) << 8) | static_cast<std::uint64_t>(level);
        const auto it = ids.find(key);
        if (it != ids.end()) return it->second;
        const double offset = std::min(cumAt(v, level), maxPlaneDistance[v]);
        const auto id = static_cast<std::uint32_t>(positions.size());
        const double dir = settings.extrudeInward ? -1.0 : 1.0;
        const double scale = std::max(1e-12, offsetScale[v]);
        positions.push_back({wall.verts[v][0] + dir * offset * scale * offsetDir[v][0],
                             wall.verts[v][1] + dir * offset * scale * offsetDir[v][1],
                             wall.verts[v][2] + dir * offset * scale * offsetDir[v][2]});
        nodeLevel.push_back(level);
        ids.emplace(key, id);
        return id;
    };
    for (const auto& t : wall.tris) {
        for (int l = 0; l < maxSupported; ++l) {
            std::array<std::uint32_t, 3> bottom{};
            std::array<std::uint32_t, 3> top{};
            bool lifts = false;
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t v = t[static_cast<std::size_t>(k)];
                bottom[static_cast<std::size_t>(k)] = node(v, std::min(l, supported[v]));
                top[static_cast<std::size_t>(k)] = node(v, std::min(l + 1, supported[v]));
                if (top[static_cast<std::size_t>(k)] != bottom[static_cast<std::size_t>(k)]) lifts = true;
            }
            if (!lifts) break; // nothing above this level for this triangle
            std::vector<std::size_t> cellVerts;
            std::vector<std::vector<std::size_t>> faces;
            auto pushLoop = [&](std::vector<std::uint32_t> loop) {
                if (!geom::cleanFaceLoop(loop)) return; // collapsed face
                cellVerts.insert(cellVerts.end(), loop.begin(), loop.end());
                faces.emplace_back(loop.begin(), loop.end());
            };
            // Winding follows the extrusion direction. An outward layer has its bottom
            // reversed relative to the wall and its roof in the wall's sense; an
            // inward layer is the opposite. The cell loops stay consistently
            // wound so the exposed faces copied into the front match.
            const bool outward = !settings.extrudeInward;
            pushLoop(outward ? std::vector<std::uint32_t>{bottom[2], bottom[1], bottom[0]}
                            : std::vector<std::uint32_t>{bottom[0], bottom[1], bottom[2]});
            pushLoop(outward ? std::vector<std::uint32_t>{top[0], top[1], top[2]}
                            : std::vector<std::uint32_t>{top[2], top[1], top[0]});
            for (int e = 0; e < 3; ++e) {
                const int e2 = (e + 1) % 3;
                pushLoop(outward ? std::vector<std::uint32_t>{top[e], top[e2], bottom[e2], bottom[e]}
                                : std::vector<std::uint32_t>{bottom[e], bottom[e2], top[e2], top[e]});
            }
            std::sort(cellVerts.begin(), cellVerts.end());
            cellVerts.erase(std::unique(cellVerts.begin(), cellVerts.end()), cellVerts.end());
            cells.push_back(std::move(cellVerts));
            cellFaces.push_back(std::move(faces));
        }
    }
    if (cells.empty()) return fail("E_LAYER_COLLAPSE: no prism layer could be built");

    // Front surface: the prism block's whole outer interface. It starts with
    // the roof - one triangle per wall triangle, each vertex at its own
    // supported top, wound outward like the cell tops - and then every other
    // exposed face of the block: the step walls of a terraced stack and the
    // lateral sides of an open wall patch. Exposed quads are split into two
    // triangles both in the front and in their prism cell (along the shorter
    // diagonal, so both sides agree), so prism and fill share exact faces.
    std::vector<std::array<std::uint32_t, 3>> frontTris;
    {
        for (const auto& t : wall.tris)
            frontTris.push_back(!settings.extrudeInward
                                    ? std::array<std::uint32_t, 3>{node(t[0], supported[t[0]]),
                                                                 node(t[1], supported[t[1]]),
                                                                 node(t[2], supported[t[2]])}
                                    : std::array<std::uint32_t, 3>{node(t[2], supported[t[2]]),
                                                                  node(t[1], supported[t[1]]),
                                                                  node(t[0], supported[t[0]])});
        std::set<std::array<std::uint32_t, 3>> roofKeys;
        for (auto ft : frontTris) {
            std::sort(ft.begin(), ft.end());
            roofKeys.insert(ft);
        }
        // Face use count with the first owning (cell, face) for each face.
        std::map<std::vector<std::size_t>, std::pair<int, std::pair<std::size_t, std::size_t>>> use;
        for (std::size_t c = 0; c < cellFaces.size(); ++c)
            for (std::size_t fi = 0; fi < cellFaces[c].size(); ++fi) {
                std::vector<std::size_t> key(cellFaces[c][fi].begin(), cellFaces[c][fi].end());
                std::sort(key.begin(), key.end());
                auto& u = use[key];
                if (u.first == 0) u.second = {c, fi};
                ++u.first;
            }
        for (const auto& [key, u] : use) {
            if (u.first != 1) continue; // interior face of the block
            if (key.size() == 3) {
                std::array<std::uint32_t, 3> roofKey{static_cast<std::uint32_t>(key[0]),
                                                    static_cast<std::uint32_t>(key[1]),
                                                    static_cast<std::uint32_t>(key[2])};
                std::sort(roofKey.begin(), roofKey.end());
                if (roofKeys.count(roofKey)) continue; // the roof, already in
            }
            const auto [c, fi] = u.second;
            auto& loop = cellFaces[c][fi];
            bool allWall = true;
            for (const auto vid : loop)
                if (nodeLevel[vid] > 0) allWall = false;
            if (allWall) continue; // the wall itself
            if (loop.size() == 3) {
                frontTris.push_back({static_cast<std::uint32_t>(loop[0]),
                                     static_cast<std::uint32_t>(loop[1]),
                                     static_cast<std::uint32_t>(loop[2])});
            } else if (loop.size() == 4) {
                // Split into four triangles around the centroid: smaller,
                // better-shaped faces recover more reliably than two very thin
                // triangles, and both sides use the same four.
                Pt centroid{0.0, 0.0, 0.0};
                for (const auto vid : loop)
                    for (int d = 0; d < 3; ++d) centroid[static_cast<std::size_t>(d)] +=
                        positions[vid][static_cast<std::size_t>(d)] / 4.0;
                const auto mid = static_cast<std::uint32_t>(positions.size());
                positions.push_back(centroid);
                nodeLevel.push_back(1); // not on the wall
                std::vector<std::array<std::uint32_t, 3>> quadTris;
                for (int k = 0; k < 4; ++k) {
                    quadTris.push_back({static_cast<std::uint32_t>(loop[static_cast<std::size_t>(k)]),
                                        static_cast<std::uint32_t>(loop[static_cast<std::size_t>((k + 1) % 4)]),
                                        mid});
                }
                frontTris.push_back(quadTris[0]);
                loop = {quadTris[0][0], quadTris[0][1], quadTris[0][2]};
                for (int k = 1; k < 4; ++k) {
                    frontTris.push_back(quadTris[static_cast<std::size_t>(k)]);
                    cellFaces[c].push_back({quadTris[static_cast<std::size_t>(k)][0],
                                           quadTris[static_cast<std::size_t>(k)][1],
                                           quadTris[static_cast<std::size_t>(k)][2]});
                }
                cells[c].push_back(mid);
            }
        }
    }
    SurfaceMesh front;
    {
        std::unordered_map<std::uint32_t, std::uint32_t> compact;
        for (const auto& ft : frontTris) {
            std::array<std::uint32_t, 3> out{};
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t id = ft[static_cast<std::size_t>(k)];
                const auto it = compact.find(id);
                if (it == compact.end()) {
                    const auto nid = static_cast<std::uint32_t>(front.verts.size());
                    compact.emplace(id, nid);
                    front.verts.push_back(positions[id]);
                    out[static_cast<std::size_t>(k)] = nid;
                } else {
                    out[static_cast<std::size_t>(k)] = it->second;
                }
            }
            front.tris.push_back(out);
        }
    }

    fvm::Mesh<3> mesh(std::move(positions), std::move(cells), std::move(cellFaces));
    for (std::size_t c = 0; c < mesh.nCells(); ++c) {
        const double v = mesh.cellVolume(c);
        // A degenerate wall (collinear triangle, zero normal) would otherwise
        // emit zero-volume cells that only the volume driver's validation
        // catches, with no index to explain it.
        if (!std::isfinite(v) || !(v > 0.0))
            return fail("boundary layers: cell " + std::to_string(c) +
                        " has non-positive volume");
        report.volume += v;
    }
    report.ok = true;
    return BoundaryLayerMesh{std::move(mesh), std::move(front)};
}

} // namespace meshgen



