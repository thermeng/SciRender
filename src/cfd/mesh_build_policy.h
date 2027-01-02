#pragma once

#include "core/cell_topology.h"
#include "io/mesh_loader.h"
#include "mesh/Mesh.h"
#include "meshgen/edge_key.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <unordered_set>
#include <utility>
#include <vector>

namespace cfd {
namespace mesh_build {

// Hash/edge helpers shared by the 3D surface extraction path.
using meshgen::geom::edgeKey;

constexpr std::size_t kNoNeighbor = static_cast<std::size_t>(-1);

// Dimension policy for building a RenderMesh from an fvm::Mesh<Dim>.
//
// Encapsulates every dimension-dependent emission decision (vertex z-component,
// 2D fan-triangulation vs. 3D boundary-surface extraction, cell topology/type,
// cell-center z-component) so buildRenderMesh() in cfd_mesh_adapter.cpp can be
// written once, dimension-agnostic, delegating to Policy<Dim>::*.
template<std::size_t Dim>
struct MeshBuildPolicy {
    static constexpr std::size_t dim = Dim;
    static constexpr bool is3D = (Dim == 3);

    // Emit one vertex's 3 components into rm.vertices.
    static void emitVertex(RenderMesh& rm, const auto& v) {
        rm.vertices.push_back(static_cast<float>(v[0]));
        rm.vertices.push_back(static_cast<float>(v[1]));
        if constexpr (Dim == 3) {
            rm.vertices.push_back(static_cast<float>(v[2]));
        } else {
            rm.vertices.push_back(0.0f); // 2D CFD lives in the z = 0 plane
        }
    }

    // Build all vertices.
    static void buildVertices(RenderMesh& rm, const fvm::Mesh<Dim>& m) {
        const auto& verts = m.vertices();
        rm.vertices.reserve(verts.size() * 3);
        for (const auto& v : verts) emitVertex(rm, v);
    }

    // Build the surface index buffer (+ cell edge indices in 3D).
    // For 3D, patchOfFace (when given) supplies a patch id per mesh face and
    // outTrianglePatch receives one id per emitted triangle, in index order.
    static void buildSurface(RenderMesh& rm, const fvm::Mesh<Dim>& m,
                             const std::vector<int>* patchOfFace = nullptr,
                             std::vector<int>* outTrianglePatch = nullptr) {
        (void)patchOfFace; (void)outTrianglePatch;
        if constexpr (Dim == 2) {
            // Every cell is a surface polygon: fan-triangulate it. Cell loops are
            // not guaranteed CCW, so each triangle is emitted facing +Z (the
            // plane 2D meshes are drawn in) or culling hides inverted cells.
            for (const auto& cell : m.cells()) {
                if (cell.size() < 3) continue;
                bool inRange = true;
                for (std::size_t v : cell) {
                    if (v >= m.vertices().size()) { inRange = false; break; }
                }
                if (!inRange) continue;
                auto emitTriangle = [&](std::size_t a, std::size_t b, std::size_t c) {
                    const auto& pa = m.vertices()[a];
                    const auto& pb = m.vertices()[b];
                    const auto& pc = m.vertices()[c];
                    const double area2 = (pb[0] - pa[0]) * (pc[1] - pa[1]) -
                                         (pb[1] - pa[1]) * (pc[0] - pa[0]);
                    rm.indices.push_back(static_cast<std::uint32_t>(a));
                    if (area2 < 0.0) {
                        rm.indices.push_back(static_cast<std::uint32_t>(c));
                        rm.indices.push_back(static_cast<std::uint32_t>(b));
                    } else {
                        rm.indices.push_back(static_cast<std::uint32_t>(b));
                        rm.indices.push_back(static_cast<std::uint32_t>(c));
                    }
                };
                for (std::size_t i = 1; i + 1 < cell.size(); ++i) {
                    emitTriangle(cell[0], cell[i], cell[i + 1]);
                }
            }
            // Wireframe: emit boundary cycle edges of every cell, deduped so
            // shared edges between adjacent cells draw once. Without this the
            // wireframe pass falls back to GL_LINE on the triangulated index
            // buffer and draws the diagonal of every quad.
            std::vector<std::uint32_t> edges;
            std::unordered_set<std::uint64_t> seenEdges;
            seenEdges.reserve(m.cells().size() * 4);
            auto emitEdge = [&](std::uint32_t a, std::uint32_t b) {
                if (a > b) std::swap(a, b);
                const std::uint64_t key =
                    (static_cast<std::uint64_t>(a) << 32) | static_cast<std::uint64_t>(b);
                if (seenEdges.insert(key).second) {
                    edges.push_back(a);
                    edges.push_back(b);
                }
            };
            for (const auto& cell : m.cells()) {
                if (cell.size() < 3) continue;
                bool inRange = true;
                for (std::size_t v : cell) {
                    if (v >= m.vertices().size()) { inRange = false; break; }
                }
                if (!inRange) continue;
                for (std::size_t i = 0; i < cell.size(); ++i) {
                    emitEdge(static_cast<std::uint32_t>(cell[i]),
                             static_cast<std::uint32_t>(cell[(i + 1) % cell.size()]));
                }
            }
            rm.cellEdgeIndices = std::move(edges);
        } else {
            // A volume mesh renders its external surface: only faces without a
            // neighbour on the other side.
            std::vector<std::uint32_t> edges;
            std::unordered_set<std::uint64_t> seenEdges;
            for (std::size_t f = 0; f < m.nFaces(); ++f) {
                if (m.neighbor(f) != kNoNeighbor) continue;
                const auto& loop = m.faceVertices(f);
                if (loop.size() < 3) continue;
                bool inRange = true;
                for (std::size_t v : loop) {
                    if (v >= m.vertices().size()) { inRange = false; break; }
                }
                if (!inRange) continue;
                const int patchId = (patchOfFace && f < patchOfFace->size() && (*patchOfFace)[f] >= 0)
                                  ? (*patchOfFace)[f] : 0;
                // The stored loop follows the owner cell's order, while
                // faceNormal() is oriented outward separately. Emit every
                // triangle facing outward, or back-face culling deletes half
                // the visible surface and shading normals point inward.
                const auto& fn = m.faceNormal(f);
                auto emitTriangle = [&](std::size_t a, std::size_t b, std::size_t c) {
                    const auto& pa = m.vertices()[a];
                    const auto& pb = m.vertices()[b];
                    const auto& pc = m.vertices()[c];
                    double gx = 0.0, gy = 0.0, gz = 0.0;
                    if constexpr (Dim == 3) {
                        const double e1[3] = {pb[0] - pa[0], pb[1] - pa[1], pb[2] - pa[2]};
                        const double e2[3] = {pc[0] - pa[0], pc[1] - pa[1], pc[2] - pa[2]};
                        gx = e1[1] * e2[2] - e1[2] * e2[1];
                        gy = e1[2] * e2[0] - e1[0] * e2[2];
                        gz = e1[0] * e2[1] - e1[1] * e2[0];
                    }
                    const double dot = gx * fn[0] + gy * fn[1] + gz * fn[2];
                    rm.indices.push_back(static_cast<std::uint32_t>(a));
                    if (dot < 0.0) {
                        rm.indices.push_back(static_cast<std::uint32_t>(c));
                        rm.indices.push_back(static_cast<std::uint32_t>(b));
                    } else {
                        rm.indices.push_back(static_cast<std::uint32_t>(b));
                        rm.indices.push_back(static_cast<std::uint32_t>(c));
                    }
                    if (outTrianglePatch) outTrianglePatch->push_back(patchId);
                };
                for (std::size_t i = 1; i + 1 < loop.size(); ++i) {
                    emitTriangle(loop[0], loop[i], loop[i + 1]);
                }
                for (std::size_t i = 0; i < loop.size(); ++i) {
                    const auto a = static_cast<std::uint32_t>(loop[i]);
                    const auto b = static_cast<std::uint32_t>(loop[(i + 1) % loop.size()]);
                    if (seenEdges.insert(edgeKey(a, b)).second) {
                        edges.push_back(a);
                        edges.push_back(b);
                    }
                }
            }
            rm.cellEdgeIndices = std::move(edges);
        }
    }

    // Enrich the SHARED topology block for one cell. The block already holds
    // cell/face/adjacency CSR built by fvm::Mesh; this only (a) rewrites the
    // cell's connectivity slice into canonical VTK order when the adapter's
    // canonicalizer reorders it, (b) tags the cell type, and (c) appends the
    // count-prefixed polyhedron face stream. canonicalCell is supplied by the
    // adapter for 3D (it needs the mesh's face loops); 2D typing is trivial.
    static void emitCellTopology(RenderMesh& rm, const fvm::Mesh<Dim>& m,
                                std::size_t cellIndex,
                                const std::function<void(const fvm::Mesh<Dim>&, std::size_t,
                                                         std::vector<std::size_t>&,
                                                         std::uint8_t&)>& canonicalCell) {
        UnstructuredTopology& topo = *m.topo_; // friend, pre-publication
        if constexpr (Dim == 3) {
            std::vector<std::size_t> canonical;
            std::uint8_t type = cell_topology::kPolyhedron;
            canonicalCell(m, cellIndex, canonical, type);
            const std::uint32_t c0 = topo.cellOffsets[cellIndex];
            const std::uint32_t c1 = topo.cellOffsets[cellIndex + 1];
            if (canonical.size() == static_cast<std::size_t>(c1 - c0)) {
                for (std::size_t k = 0; k < canonical.size(); ++k)
                    topo.cellConnectivity[c0 + k] =
                        static_cast<std::uint32_t>(canonical[k]);
            }
            topo.cellTypes[cellIndex] = type;
            if (cell_topology::isVolumeCell(type)) {
                ++rm.unstructuredVolumeCellCount;
            } else if (type == cell_topology::kPolyhedron) {
                // Polyhedron face loops are reconstructed on demand from the
                // shared face CSR (RenderMesh::polyhedronLocalFaceLoops); only
                // count cells that actually carry usable faces.
                bool anyFace = false;
                for (std::size_t f : m.cellFaces(cellIndex)) {
                    if (m.faceVertices(f).size() >= 3) { anyFace = true; break; }
                }
                if (anyFace) ++rm.unstructuredVolumeCellCount;
            }
        } else {
            const auto cell = m.cellVertices(cellIndex);
            topo.cellTypes[cellIndex] = static_cast<std::uint8_t>(
                cell.size() == 3 ? 5 : (cell.size() == 4 ? 9 : 7));
        }
    }

    // Share the Mesh's CSR topology and enrich it once with render-side
    // cell types (face loops are reconstructed from the shared face CSR).
    static void buildCellTopology(RenderMesh& rm, const fvm::Mesh<Dim>& m,
                                 const std::function<void(const fvm::Mesh<Dim>&, std::size_t,
                                                          std::vector<std::size_t>&,
                                                          std::uint8_t&)>& canonicalCell) {
        rm.topology = m.topology();
        UnstructuredTopology& topo = *m.topo_; // friend, pre-publication
        topo.cellTypes.assign(m.nCells(), 0);
        std::size_t cellIndex = 0;
        for (const auto& cell : m.cells()) {
            (void)cell;
            emitCellTopology(rm, m, cellIndex, canonicalCell);
            ++cellIndex;
        }
    }

    // Emit one cell center's 3 components.
    static void emitCellCenter(RenderMesh& rm, const auto& cc) {
        if constexpr (Dim == 3) {
            rm.cellCenters.emplace_back(static_cast<float>(cc[0]),
                                        static_cast<float>(cc[1]),
                                        static_cast<float>(cc[2]));
        } else {
            rm.cellCenters.emplace_back(static_cast<float>(cc[0]),
                                        static_cast<float>(cc[1]),
                                        0.0f);
        }
    }

    // Build all cell centers.
    static void buildCellCenters(RenderMesh& rm, const fvm::Mesh<Dim>& m) {
        rm.cellCenters.reserve(m.nCells());
        for (std::size_t c = 0; c < m.nCells(); ++c) {
            const auto cc = m.cellCenter(c);
            emitCellCenter(rm, cc);
        }
    }
};

} // namespace mesh_build
} // namespace cfd
