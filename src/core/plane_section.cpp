#include "core/plane_section.h"

#include "core/FieldStore.h"
#include "core/cell_topology.h"
#include "core/unstructured_volume.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <vector>

namespace plane_section {
namespace {

constexpr int kTetEdges[6][2] = {
    {0, 1}, {1, 2}, {2, 0}, {0, 3}, {1, 3}, {2, 3},
};

double boundsDiagonal(const BoundingVolume& b) {
    const double dx = b.maxX - b.minX;
    const double dy = b.maxY - b.minY;
    const double dz = b.maxZ - b.minZ;
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

void planeBasis(const glm::dvec3& n, glm::dvec3& u, glm::dvec3& v) {
    const glm::dvec3 ref = (std::abs(n.z) < 0.9999999) ? glm::dvec3(0, 0, 1) : glm::dvec3(0, 1, 0);
    u = glm::normalize(glm::cross(ref, n));
    v = glm::cross(n, u);
}

// Interpolated scalar at the source points that `cellConnectivity` indexes.
// Mirrors the isosurface extractor: vertex data first, cell centres extrapolated
// to the points second. Returns nullptr when nothing resolves (uncoloured cut).
const std::vector<float>* resolvePointScalars(const RenderMesh& mesh,
                                             const std::string& field,
                                             const postfields::ComputedSnapshot* snap,
                                             std::vector<float>& scratch) {
    float mn = 0.0f, mx = 1.0f;
    const std::vector<float>* cand =
        FieldStore::scalarData(mesh, field, mn, mx, FieldStore::Placement::Vertex, snap);
    if ((!cand || cand->empty()) && !mesh.scalars.empty()) cand = &mesh.scalars;

    const std::vector<float>* out = nullptr;
    if (cand && !cand->empty() && volume::sourcePointValues(mesh, *cand, scratch, out) && out) {
        return out;
    }

    const std::size_t nCells = mesh.topology ? mesh.topology->cellCount() : 0;
    const std::size_t nSrc = mesh.sourcePointCount > 0
        ? static_cast<std::size_t>(mesh.sourcePointCount)
        : mesh.vertices.size() / 3;
    if (nCells == 0 || nSrc == 0 || !mesh.attributes) return nullptr;

    const std::string eff = field.empty()
        ? FieldStore::resolveActiveScalar(mesh, "", FieldStore::Placement::CellCenter, snap)
        : field;
    if (eff.empty()) return nullptr;
    auto it = mesh.attributes->cellScalars.find(eff);
    if (it == mesh.attributes->cellScalars.end() || it->second.size() < nCells) return nullptr;

    scratch = mesh_utils::extrapolateCellToPoints<float>(mesh, it->second, nCells, nSrc);
    return scratch.empty() ? nullptr : &scratch;
}

} // namespace

bool canExtract(const RenderMesh& volumeMesh) { return volume::eligible(volumeMesh); }

Result extract(const RenderMesh& volumeMesh, const Plane& plane,
               const std::string& scalarField,
               const postfields::ComputedSnapshot* snap) {
    Result result;
    if (!canExtract(volumeMesh)) return result;

    glm::dvec3 n = plane.normal;
    const double nLen = glm::length(n);
    if (!std::isfinite(nLen) || nLen <= 1e-12) return result;
    n /= nLen;
    if (!std::isfinite(plane.origin.x) || !std::isfinite(plane.origin.y) || !std::isfinite(plane.origin.z))
        return result;

    const double eps = std::max(1e-12, boundsDiagonal(volumeMesh.bounds) * 1e-6);
    const glm::dvec3 origin = plane.origin + n * eps;
    glm::dvec3 basisU(0.0), basisV(0.0);
    planeBasis(n, basisU, basisV);

    std::vector<float> scratch;
    const std::vector<float>* values = resolvePointScalars(volumeMesh, scalarField, snap, scratch);

    if (!volumeMesh.topology) return result;
    const UnstructuredTopology& topo = *volumeMesh.topology;
    const std::size_t nCells = topo.cellCount();
    const std::size_t nVerts = volumeMesh.vertices.size() / 3;
    const std::size_t srcPoints = volumeMesh.sourcePointCount > 0
        ? static_cast<std::size_t>(volumeMesh.sourcePointCount)
        : nVerts;
    const std::size_t virtualBase = srcPoints;
    const float* verts = volumeMesh.vertices.data();

    // Every native vector run, not just the active one: switching the glyph
    // field then needs no re-cut. A run shorter than one value per source
    // point/cell would read its neighbour's data, so it is dropped.
    struct VecRun { std::string name; const glm::vec3* data; };
    std::vector<VecRun> pointRuns;
    std::vector<VecRun> cellRuns;
    {
        std::vector<std::string> names = volumeMesh.availableVectorNames;
        std::vector<std::string> extra;
        for (const auto& kv : volumeMesh.pointVectorOffset)
            if (std::find(names.begin(), names.end(), kv.first) == names.end()) extra.push_back(kv.first);
        std::sort(extra.begin(), extra.end());
        names.insert(names.end(), extra.begin(), extra.end());
        for (const auto& n : names) {
            std::size_t cnt = 0;
            const glm::vec3* d = volumeMesh.vectorFieldData(n, cnt);
            if (d && cnt >= srcPoints) pointRuns.push_back({n, d});
        }

        names = volumeMesh.availableCellVectorNames;
        extra.clear();
        for (const auto& kv : volumeMesh.cellVectorOffset)
            if (std::find(names.begin(), names.end(), kv.first) == names.end()) extra.push_back(kv.first);
        std::sort(extra.begin(), extra.end());
        names.insert(names.end(), extra.begin(), extra.end());
        for (const auto& n : names) {
            std::size_t cnt = 0;
            const glm::vec3* d = volumeMesh.cellVectorFieldData(n, cnt);
            if (d && cnt >= nCells && nCells > 0) cellRuns.push_back({n, d});
        }
    }

    RenderMesh& out = result.mesh;
    std::vector<std::array<std::uint32_t, 4>> tets;
    std::vector<std::uint32_t> gid;
    std::vector<float> cval;
    double centroid[3] = {0.0, 0.0, 0.0};

    const std::size_t nRuns = pointRuns.size();
    std::vector<glm::vec3> cornerVec;                  // per cell: corners + centroid (sized in loop)
    std::vector<glm::vec3> slotVec(nRuns * 4);         // per tet: the 4 slots
    std::vector<std::vector<glm::vec3>> runVals(nRuns);// per run: one value per section vertex
    std::vector<std::vector<glm::vec3>> cellRunVals(cellRuns.size());
    std::vector<glm::vec3> triCenters;

    for (std::size_t c = 0; c < nCells; ++c) {
        const std::uint8_t type = topo.cellTypes[c];
        const bool isPoly = (type == cell_topology::kPolyhedron);
        if (!cell_topology::isVolumeCell(type) && !isPoly) continue;

        const std::uint32_t begin = topo.cellOffsets[c];
        const std::uint32_t end = topo.cellOffsets[c + 1];
        std::vector<std::vector<std::uint32_t>> localLoops;
        int corners;
        if (isPoly) {
            corners = int(end - begin);
            if (corners < 4 || !volumeMesh.polyhedronLocalFaceLoops(c, localLoops)) continue;
        } else {
            corners = cell_topology::cornerCount(type);
            if (corners <= 0) continue;
        }
        if (end <= begin) continue;
        if (static_cast<std::size_t>(end - begin) < static_cast<std::size_t>(corners)) continue;
        gid.assign(static_cast<std::size_t>(corners), 0);
        cval.assign(static_cast<std::size_t>(corners) + 1, 0.0f);
        cornerVec.assign(nRuns * (static_cast<std::size_t>(corners) + 1), glm::vec3(0.0f));

        centroid[0] = centroid[1] = centroid[2] = 0.0;
        double valueSum = 0.0;
        bool ok = true;
        for (int k = 0; k < corners; ++k) {
            const std::uint32_t id = topo.cellConnectivity[begin + static_cast<std::size_t>(k)];
            if (id >= virtualBase || id >= nVerts) { ok = false; break; }
            gid[static_cast<std::size_t>(k)] = id;
            cval[static_cast<std::size_t>(k)] = values ? (*values)[id] : 0.0f;
            centroid[0] += verts[id * 3];
            centroid[1] += verts[id * 3 + 1];
            centroid[2] += verts[id * 3 + 2];
            valueSum += static_cast<double>(cval[static_cast<std::size_t>(k)]);
        }
        if (!ok) continue;
        for (double& v : centroid) v /= static_cast<double>(corners);
        cval[static_cast<std::size_t>(corners)] =
            static_cast<float>(valueSum / static_cast<double>(corners));

        // Vector at each cell corner, and at the centroid for the centroid slot.
        for (std::size_t r = 0; r < nRuns; ++r) {
            glm::vec3 sum(0.0f);
            for (int k = 0; k < corners; ++k) {
                const glm::vec3 v = pointRuns[r].data[gid[static_cast<std::size_t>(k)]];
                cornerVec[r * (static_cast<std::size_t>(corners) + 1) + static_cast<std::size_t>(k)] = v;
                sum += v;
            }
            cornerVec[r * (static_cast<std::size_t>(corners) + 1) + static_cast<std::size_t>(corners)] = sum / static_cast<float>(corners);
        }

        tets.clear();
        if (isPoly) {
            cell_topology::tetrahedralizePolyhedron(
                std::span<const std::uint32_t>(topo.cellConnectivity.data() + begin,
                                               static_cast<std::size_t>(corners)),
                localLoops, static_cast<std::uint32_t>(corners), tets);
        } else {
            cell_topology::tets(type,
                std::span<const std::uint32_t>(topo.cellConnectivity.data() + begin,
                                               static_cast<std::size_t>(corners)),
                tets);
        }
        if (tets.empty()) continue;

        for (const auto& tet : tets) {
            double pos[4][3];
            float val[4];
            double dist[4];
            for (int j = 0; j < 4; ++j) {
                const std::uint32_t slot = tet[static_cast<std::size_t>(j)];
                if (slot < static_cast<std::uint32_t>(corners)) {
                    const std::uint32_t id = gid[slot];
                    pos[j][0] = verts[id * 3];
                    pos[j][1] = verts[id * 3 + 1];
                    pos[j][2] = verts[id * 3 + 2];
                    val[j] = cval[slot];
                } else {
                    pos[j][0] = centroid[0];
                    pos[j][1] = centroid[1];
                    pos[j][2] = centroid[2];
                    val[j] = cval[static_cast<std::size_t>(corners)];
                }
                dist[j] = glm::dot(n, glm::dvec3(pos[j][0], pos[j][1], pos[j][2]) - origin);
                for (std::size_t r = 0; r < nRuns; ++r) {
                    slotVec[r * 4 + static_cast<std::size_t>(j)] =
                        cornerVec[r * 9 + (slot < static_cast<std::uint32_t>(corners)
                                               ? slot
                                               : static_cast<std::uint32_t>(corners))];
                }
            }

            int above = 0;
            for (int j = 0; j < 4; ++j) if (dist[j] >= 0.0) ++above;
            if (above == 0 || above == 4) continue;

            // Crossings of the 6 tet edges. A plane meets a tet in a convex
            // polygon of 3 or 4 points.
            double hit[4][3];
            float hitVal[4];
            int hitA[4], hitB[4];
            float hitS[4];
            int nHits = 0;
            for (const auto& e : kTetEdges) {
                const int a = e[0], b = e[1];
                if ((dist[a] >= 0.0) == (dist[b] >= 0.0)) continue;
                const double denom = dist[a] - dist[b];
                const double s = denom != 0.0 ? std::clamp(dist[a] / denom, 0.0, 1.0) : 0.5;
                for (int k = 0; k < 3; ++k) hit[nHits][k] = pos[a][k] + s * (pos[b][k] - pos[a][k]);
                hitVal[nHits] = val[a] + static_cast<float>(s) * (val[b] - val[a]);
                hitA[nHits] = a;
                hitB[nHits] = b;
                hitS[nHits] = static_cast<float>(s);
                ++nHits;
            }
            if (nHits < 3) continue;

            // Order the polygon counter-clockwise in the cut plane so the fan
            // below triangulates a convex loop rather than a crossing one.
            double cx = 0.0, cy = 0.0, cz = 0.0;
            for (int i = 0; i < nHits; ++i) { cx += hit[i][0]; cy += hit[i][1]; cz += hit[i][2]; }
            cx /= nHits; cy /= nHits; cz /= nHits;
            const glm::dvec3 centre(cx, cy, cz);

            int order[4] = {0, 1, 2, 3};
            double angle[4] = {0.0, 0.0, 0.0, 0.0};
            for (int i = 0; i < nHits; ++i) {
                const glm::dvec3 h(hit[i][0], hit[i][1], hit[i][2]);
                const glm::dvec3 d = h - centre;
                angle[i] = std::atan2(glm::dot(d, basisV), glm::dot(d, basisU));
            }
            std::sort(order, order + nHits, [&](int a, int b) { return angle[a] < angle[b]; });

            int tri[2][3] = {{0, 1, 2}, {0, 2, 3}};
            int triCount = 1;
            if (nHits == 4) {
                triCount = 2;
                // Split along the shorter diagonal: better shaped triangles.
                auto d2 = [&](int a, int b) {
                    return (hit[a][0] - hit[b][0]) * (hit[a][0] - hit[b][0])
                         + (hit[a][1] - hit[b][1]) * (hit[a][1] - hit[b][1])
                         + (hit[a][2] - hit[b][2]) * (hit[a][2] - hit[b][2]);
                };
                if (d2(0, 2) > d2(1, 3)) {
                    tri[0][0] = 1; tri[0][1] = 2; tri[0][2] = 3;
                    tri[1][0] = 1; tri[1][1] = 3; tri[1][2] = 0;
                }
            }

            for (int k = 0; k < triCount; ++k) {
                int i0 = order[tri[k][0]], i1 = order[tri[k][1]], i2 = order[tri[k][2]];

                double ex = hit[i1][0] - hit[i0][0], ey = hit[i1][1] - hit[i0][1], ez = hit[i1][2] - hit[i0][2];
                double fx = hit[i2][0] - hit[i0][0], fy = hit[i2][1] - hit[i0][1], fz = hit[i2][2] - hit[i0][2];
                const double nx = ey * fz - ez * fy;
                const double ny = ez * fx - ex * fz;
                const double nz = ex * fy - ey * fx;
                if (!(std::sqrt(nx * nx + ny * ny + nz * nz) > 1e-12)) continue;

                // Face +n so the flat normal agrees with the winding.
                if (nx * n.x + ny * n.y + nz * n.z < 0.0) std::swap(i1, i2);

                const int idx[3] = {i0, i1, i2};
                for (int m = 0; m < 3; ++m) {
                    const int h = idx[m];
                    out.vertices.push_back(static_cast<float>(hit[h][0]));
                    out.vertices.push_back(static_cast<float>(hit[h][1]));
                    out.vertices.push_back(static_cast<float>(hit[h][2]));
                    out.normals.push_back(static_cast<float>(n.x));
                    out.normals.push_back(static_cast<float>(n.y));
                    out.normals.push_back(static_cast<float>(n.z));
                    out.scalars.push_back(hitVal[h]);
                    for (std::size_t r = 0; r < nRuns; ++r) {
                        const glm::vec3& va = slotVec[r * 4 + static_cast<std::size_t>(hitA[h])];
                        const glm::vec3& vb = slotVec[r * 4 + static_cast<std::size_t>(hitB[h])];
                        runVals[r].push_back(va + hitS[h] * (vb - va));
                    }
                    out.indices.push_back(static_cast<std::uint32_t>(out.vertices.size() / 3 - 1));
                }

                triCenters.emplace_back(
                    static_cast<float>(hit[i0][0] + hit[i1][0] + hit[i2][0]) / 3.0f,
                    static_cast<float>(hit[i0][1] + hit[i1][1] + hit[i2][1]) / 3.0f,
                    static_cast<float>(hit[i0][2] + hit[i1][2] + hit[i2][2]) / 3.0f);
                for (std::size_t r = 0; r < cellRuns.size(); ++r)
                    cellRunVals[r].push_back(cellRuns[r].data[c]);
            }
        }
    }

    if (out.indices.empty()) return Result{};

    const std::size_t sectionVerts = out.vertices.size() / 3;

    // Point runs, concatenated run-major; pointVectorCount clamps each run.
    if (nRuns > 0 && sectionVerts > 0) {
        std::size_t offset = 0;
        for (std::size_t r = 0; r < nRuns; ++r) {
            out.pointVectorOffset[pointRuns[r].name] = offset;
            out.pointVectorsData.insert(out.pointVectorsData.end(),
                                        runVals[r].begin(), runVals[r].end());
            out.availableVectorNames.push_back(pointRuns[r].name);
            offset += runVals[r].size();
        }
        out.pointVectorCount = sectionVerts;
        out.vectorName = pointRuns.front().name;
        for (const auto& run : pointRuns)
            if (run.name == volumeMesh.vectorName) out.vectorName = run.name;
    }

    // Cell runs, same layout; cellVectorCount clamps each run to nTris.
    if (!cellRuns.empty() && !triCenters.empty()) {
        out.cellCenters = triCenters;
        std::size_t offset = 0;
        for (std::size_t r = 0; r < cellRuns.size(); ++r) {
            out.cellVectorOffset[cellRuns[r].name] = offset;
            out.cellVectorsData.insert(out.cellVectorsData.end(),
                                       cellRunVals[r].begin(), cellRunVals[r].end());
            out.availableCellVectorNames.push_back(cellRuns[r].name);
            offset += cellRunVals[r].size();
        }
        out.cellVectorCount = triCenters.size();
        out.cellVectorName = cellRuns.front().name;
        for (const auto& run : cellRuns)
            if (run.name == volumeMesh.cellVectorName) out.cellVectorName = run.name;
    }

    out.scalarName = scalarField;
    out.datasetType = "PLANE_SECTION";
    out.bounds = volumeMesh.bounds;
    out.hasBounds = true;
    out.sourcePointCount = static_cast<int>(sectionVerts);
    out.gridDimX = out.gridDimY = out.gridDimZ = 0;
    result.scalarMin = *std::min_element(out.scalars.begin(), out.scalars.end());
    result.scalarMax = *std::max_element(out.scalars.begin(), out.scalars.end());
    return result;
}

} // namespace plane_section
