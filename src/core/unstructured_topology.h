#pragma once

#include <cstdint>
#include <vector>

// Shared flat (CSR) topology of an unstructured/volume mesh.
//
// One immutable-ish block is owned by `fvm::Mesh` and shared (via
// std::shared_ptr) with the render-side `RenderMesh`, so the CFD ingestion
// path keeps a single copy of cell/face/adjacency connectivity instead of
// rebuilding and storing a second, 32-bit copy for the GPU-facing structures.
//
// Index convention: every id/offset is a std::uint32_t. The scientific
// solver addresses cells/faces with std::size_t; values widen implicitly at
// those boundaries. Every offsets array is an n+1 CSR start table: row i
// spans [off[i], off[i+1]) in the paired data array, and off[0] == 0.
//
// The block is mutable only during construction/enrichment: readers build
// it, and the CFD adapter's MeshBuildPolicy fills `cellTypes` and the
// polyhedron face streams once before the RenderMesh is published. After
// publication consumers hold `shared_ptr<const UnstructuredTopology>` —
// Mesh::topology() enforces this at compile time; the policy reaches the
// block through friend access to Mesh::topo_ for the pre-publication pass.
struct UnstructuredTopology {
    // Cell -> node ids (canonical VTK order for supported cell types).
    // nCells = cellOffsets.size() - 1.
    std::vector<std::uint32_t> cellOffsets;
    std::vector<std::uint32_t> cellConnectivity;

    // Unique faces -> ordered node loop (one canonical loop per face).
    // nFaces = faceOffsets.size() - 1.
    std::vector<std::uint32_t> faceOffsets;
    std::vector<std::uint32_t> faceConnectivity;

    // Cell -> incident face ids (owner and neighbour occurrences).
    std::vector<std::uint32_t> cellFaceOffsets;
    std::vector<std::uint32_t> cellFaceIds;

    // Cell -> neighbouring cell ids (interior faces only; boundary faces
    // contribute no entry).
    std::vector<std::uint32_t> cellNeighborOffsets;
    std::vector<std::uint32_t> cellNeighborIds;

    // VTK/cell_topology type tag per cell (cell_topology::kTetra/kHexahedron/
    // kWedge/kPyramid/kPolyhedron, or VTK 5/9 for 2D). nCells entries.
    std::vector<std::uint8_t> cellTypes;

    // Polyhedron face loops are NOT stored separately: they are reconstructed
    // from cellFaceIds -> faceOffsets/faceConnectivity, which holds each
    // unique face once. A second count-prefixed per-cell stream duplicated
    // every interior face loop for each incident cell (~2x face storage).

    std::size_t cellCount() const {
        return cellOffsets.empty() ? 0 : cellOffsets.size() - 1;
    }
    std::size_t faceCount() const {
        return faceOffsets.empty() ? 0 : faceOffsets.size() - 1;
    }
    bool hasCells() const {
        return cellOffsets.size() >= 2 && !cellConnectivity.empty();
    }
    bool hasFaces() const {
        return faceOffsets.size() >= 2 && !faceConnectivity.empty();
    }
};
