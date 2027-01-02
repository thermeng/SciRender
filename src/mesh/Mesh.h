#pragma once

#include <array>
#include <cstddef>
#include <stdexcept>
#include <span>
#include <vector>
#include <cmath>
#include <map>
#include <string>
#include <algorithm>
#include <memory>
#include <unordered_map>

#include "core/unstructured_topology.h"

namespace cfd::mesh_build {
// Load-time topology enrichment (cell types, canonical connectivity slices)
// is the single post-construction mutation of a Mesh's shared topology
// block; Mesh grants it friend access (pre-publication only).
template<std::size_t Dim>
struct MeshBuildPolicy;
} // namespace cfd::mesh_build

namespace fvm {

// Lightweight row view over flat CSR topology storage (uint32 ids).
struct MeshRow {
    const std::uint32_t* b = nullptr;
    const std::uint32_t* e = nullptr;
    const std::uint32_t* begin() const { return b; }
    const std::uint32_t* end() const { return e; }
    std::size_t size() const { return static_cast<std::size_t>(e - b); }
    bool empty() const { return b == e; }
    const std::uint32_t& operator[](std::size_t i) const { return b[i]; }
    // Explicit materialization for callers that need a mutable/owning
    // size_t id list (sorting, map keys, legacy vector APIs).
    operator std::vector<std::size_t>() const {
        std::vector<std::size_t> out;
        out.reserve(size());
        for (auto v : *this) out.push_back(static_cast<std::size_t>(v));
        return out;
    }
};

struct MeshRows {
    const std::vector<std::uint32_t>* off = nullptr;
    const std::vector<std::uint32_t>* data = nullptr;
    struct iterator {
        const MeshRows* rows;
        std::size_t i;
        MeshRow operator*() const {
            const auto& o = *rows->off;
            return {rows->data->data() + o[i], rows->data->data() + o[i + 1]};
        }
        iterator& operator++() { ++i; return *this; }
        bool operator!=(const iterator& o) const { return i != o.i; }
    };
    MeshRow operator[](std::size_t i) const {
        const auto& o = *off;
        return {data->data() + o[i], data->data() + o[i + 1]};
    }
    std::size_t size() const { return off && off->size() >= 2 ? off->size() - 1 : 0; }
    iterator begin() const { return {this, 0}; }
    iterator end() const { return {this, size()}; }
};

// Flat replacement for vector<vector<vector<size_t>>> per-cell face loops.
// Cell c owns occurrence indices [cellOcc[c], cellOcc[c+1]); occurrence o is
// one ORDERED vertex loop spanning [loopOff[o], loopOff[o+1]) in verts. The
// per-occurrence winding is preserved (the geometry orientation pass and
// meshgen boundary extraction rely on it); this is NOT the canonical
// unique-face CSR owned by UnstructuredTopology.
struct FlatCellFaces {
    std::vector<std::uint32_t> cellOcc; // nCells+1: occurrence-index ranges
    std::vector<std::uint32_t> loopOff; // totalOcc+1: vertex ranges in verts
    std::vector<std::uint32_t> verts;   // all loop vertices, concatenated

    std::size_t cellCount() const { return cellOcc.empty() ? 0 : cellOcc.size() - 1; }
    std::size_t occurrenceCount() const { return loopOff.empty() ? 0 : loopOff.size() - 1; }
    bool empty() const { return occurrenceCount() == 0; }

    std::vector<std::size_t> loop(std::size_t o) const {
        return std::vector<std::size_t>(
            verts.begin() + static_cast<std::ptrdiff_t>(loopOff[o]),
            verts.begin() + static_cast<std::ptrdiff_t>(loopOff[o + 1]));
    }
    std::vector<std::vector<std::size_t>> cellLoops(std::size_t c) const {
        std::vector<std::vector<std::size_t>> out;
        if (cellOcc.empty() || c + 1 >= cellOcc.size()) return out;
        out.reserve(cellOcc[c + 1] - cellOcc[c]);
        for (std::uint32_t o = cellOcc[c]; o < cellOcc[c + 1]; ++o)
            out.push_back(loop(o));
        return out;
    }
    // Overwrite a cell's occurrence loops in place after the geometry pass
    // normalizes winding. Loop count and per-loop lengths are unchanged
    // (reversal only), matching the previous nested-vector write-back.
    void writeCellLoops(std::size_t c,
                        const std::vector<std::vector<std::size_t>>& loops) {
        if (cellOcc.empty() || c + 1 >= cellOcc.size()) return;
        for (std::size_t fi = 0; fi < loops.size(); ++fi) {
            const std::size_t o = cellOcc[c] + fi;
            if (o + 1 >= loopOff.size()) break;
            const std::size_t b = loopOff[o];
            const std::size_t len = loopOff[o + 1] - b;
            if (len != loops[fi].size()) break; // never happens for reversals
            for (std::size_t k = 0; k < len; ++k)
                verts[b + k] = static_cast<std::uint32_t>(loops[fi][k]);
        }
    }
    void clear() { cellOcc.clear(); loopOff.clear(); verts.clear(); }
    void shrinkToFit() {
        cellOcc.shrink_to_fit();
        loopOff.shrink_to_fit();
        verts.shrink_to_fit();
    }

    // --- Incremental construction for flat readers (CGNS/ANSYS/Gmsh) ---
    // Call start() once, then per cell: appendLoop() for every oriented face
    // loop, then finishCell(). The resulting CSR is byte-for-byte the same
    // layout fromNested() produces.
    void start(std::size_t cellHint = 0,
               std::size_t occHint = 0,
               std::size_t vertHint = 0) {
        cellOcc.clear();
        loopOff.clear();
        verts.clear();
        cellOcc.reserve(cellHint + 1);
        loopOff.reserve(occHint + 1);
        verts.reserve(vertHint);
        cellOcc.push_back(0);
        loopOff.push_back(0);
    }
    // Append one oriented loop from a vertex-id range. With reversed=true the
    // range is walked back-to-front, honouring a producer's sign convention
    // (CGNS negative face references) without a temporary reversed vector.
    template <class Iter>
    void appendLoop(Iter first, Iter last, bool reversed = false) {
        if (!reversed) {
            for (Iter it = first; it != last; ++it)
                verts.push_back(static_cast<std::uint32_t>(*it));
        } else {
            Iter it = last;
            while (it != first) {
                --it;
                verts.push_back(static_cast<std::uint32_t>(*it));
            }
        }
        loopOff.push_back(static_cast<std::uint32_t>(verts.size()));
    }
    void appendLoop(const std::vector<std::size_t>& loop) {
        appendLoop(loop.begin(), loop.end(), false);
    }
    // Record the end of the current cell's occurrence range. One call per
    // cell, even when the cell contributes zero explicit loops.
    void finishCell() {
        cellOcc.push_back(static_cast<std::uint32_t>(occurrenceCount()));
    }

    template <class NestedCellFaces>
    static FlatCellFaces fromNested(const NestedCellFaces& nested) {
        FlatCellFaces f;
        const std::size_t C = nested.size();
        f.cellOcc.resize(C + 1);
        f.loopOff.reserve(C * 6 + 1);
        f.verts.reserve(C * 24);
        f.loopOff.push_back(0);
        std::uint32_t occ = 0;
        for (std::size_t c = 0; c < C; ++c) {
            f.cellOcc[c] = occ;
            for (const auto& loop : nested[c]) {
                for (std::size_t v : loop)
                    f.verts.push_back(static_cast<std::uint32_t>(v));
                f.loopOff.push_back(static_cast<std::uint32_t>(f.verts.size()));
                ++occ;
            }
        }
        f.cellOcc[C] = occ;
        return f;
    }
};

template<std::size_t Dim>
class Mesh {
public:
    Mesh() = default;

    template<typename... Args>
     requires (sizeof...(Args) == 2 * Dim - 1)
    Mesh(std::size_t first, Args... rest) {
        std::array<std::size_t, Dim> n{};
        std::array<double, Dim> l{};
        std::size_t arr[] = {first, static_cast<std::size_t>(rest)...};
        double lengthsArr[] = {static_cast<double>(rest)...};
        for (std::size_t d = 0; d < Dim; ++d) {
            n[d] = arr[d];
            l[d] = lengthsArr[Dim - 1 + d];
        }
        initUniform_(n, l);
    }

    Mesh(std::array<std::size_t, Dim> n, std::array<double, Dim> l);

    static Mesh makeStretching(std::array<std::size_t, Dim> n,
                               std::array<double, Dim> l,
                               std::array<double, Dim> ratio);

    // Unstructured mesh.
    //
    // `cells` holds the vertex indices of every cell. `cellFaces` is optional:
    // when it is provided it holds, for every cell, the ordered vertex loop of
    // each of its faces. Supplying it is the only way to describe a cell whose
    // topology is not implied by its vertex count (a prism, a pyramid, a general
    // polyhedron) or whose vertices are not in the standard element order
    // (hexahedra read from other formats). When it is empty the topology is
    // inferred for exactly two 3D cell types: the four triangles of a
    // tetrahedron and the six VTK-ordered faces of a hexahedron. Any other 3D
    // vertex count is rejected rather than guessed.
    Mesh(std::vector<std::array<double, Dim>> vertices,
         std::vector<std::vector<std::size_t>> cells,
         std::vector<std::vector<std::vector<std::size_t>>> cellFaces = {});

    // Flat-CSR construction entry for readers that already walk flat buffers
    // (CGNS NFACE/NGON, ANSYS, Gmsh): no nested cell/face vectors are built or
    // re-flattened. `cellNodeOff` is nCells+1 offsets into `cellNodeVerts`
    // (the per-cell unique node lists); `cellFaces` is the oriented occurrence
    // CSR and may be empty, in which case tet/hex face topology is inferred.
    // The buffers are moved into the same build path as the nested constructor.
    static Mesh fromFlat(std::vector<std::array<double, Dim>> vertices,
                         std::vector<std::uint32_t> cellNodeOff,
                         std::vector<std::uint32_t> cellNodeVerts,
                         FlatCellFaces cellFaces);

    std::size_t nCells() const { return nCells_; }
    const std::array<std::size_t, Dim>& dims() const;
    const std::array<double, Dim>& lengths() const;
    const std::array<double, Dim>& spacings() const;
    const std::array<std::size_t, Dim>& strides() const;
    bool isUniform() const;
    bool isUnstructured() const;

    std::size_t n(std::size_t d) const;
    double dx(std::size_t d) const;
    double lx(std::size_t d) const;
    double dx(std::size_t d, std::size_t cellIdx) const;
    double faceCoord(std::size_t d, std::size_t faceIdx) const;
    std::array<double, Dim> cellCenter(std::size_t idx) const { return cellCenters_[idx]; }
    double faceArea(std::size_t d, std::size_t idx) const;
    double cellVolume(std::size_t idx) const { return cellVolumes_[idx]; }
    // Interpolation weight for face f: phi_f = (1-w)*phi_P + w*phi_N.
    // w is the parameter of the orthogonal projection of the face centre onto
    // the owner->neighbour segment, so it is the exact linear-interpolation
    // coefficient between the two cell centres. It is 0.5 on a uniform mesh.
    double faceWeight(std::size_t f) const { return faceWeights_[f]; }
    // Distance-weighted face value: (1-w)*phi_P + w*phi_N, or phi_P for boundary
    template<typename T>
    T faceValue(std::size_t f, const T& phiP, const T& phiN) const {
        if (neighbor_[f] == std::size_t(-1)) return phiP;
        double w = faceWeights_[f];
        return (1.0 - w) * phiP + w * phiN;
    }

    template<typename... Coord>
     requires (sizeof...(Coord) == Dim)
    std::size_t cellIndex(Coord... coords) const {
        std::array<std::size_t, Dim> c = {static_cast<std::size_t>(coords)...};
        return cellIndex_(c);
    }

    std::size_t cellIndex(const std::array<std::size_t, Dim>& c) const;
    std::array<std::size_t, Dim> cellCoords(std::size_t idx) const;
    bool isBoundary(std::size_t idx) const { return isBoundary_[idx]; }

    template<typename... Coord>
     requires (sizeof...(Coord) == Dim)
    bool isBoundary(Coord... coords) const {
        std::array<std::size_t, Dim> c = {static_cast<std::size_t>(coords)...};
        for (std::size_t d = 0; d < Dim; ++d) {
            if (c[d] == 0 || c[d] == dims_[d] - 1) return true;
        }
        return false;
    }

    std::pair<std::size_t, int> neighborOffset(std::size_t idx, std::size_t d, int sign) const;

    std::size_t nFaces() const { return nFaces_; }
    std::size_t nonManifoldFaces() const { return nonManifoldFaces_; }
    std::size_t owner(std::size_t f) const { return owner_[f]; }
    std::size_t neighbor(std::size_t f) const { return neighbor_[f]; }
    double faceArea(std::size_t f) const { return faceArea_[f]; }
    const std::array<double, Dim>& faceNormal(std::size_t f) const { return faceNormal_[f]; }
    const std::array<double, Dim>& faceCenter(std::size_t f) const { return faceCenter_[f]; }
    double faceDist(std::size_t f) const { return faceDist_[f]; }
    std::size_t nFacesOnBoundary(std::size_t d, int sign) const;
    const std::vector<std::size_t>& boundaryFaces(std::size_t d, int sign) const;

    const std::vector<std::array<double, Dim>>& vertices() const;
    MeshRows cells() const;

    // Free the construction-only per-cell face loops once the canonical
    // face table exists (large polyhedral meshes otherwise keep a duplicate
    // copy of all face connectivity alive).
    void releaseFaceLoopStorage();

    void setBoundaryGroups(std::map<std::string, std::vector<std::size_t>> groups);
    const std::map<std::string, std::vector<std::size_t>>& boundaryGroups() const;
    const std::vector<std::size_t>* boundaryGroupFaces(const std::string& name) const;
    std::vector<std::string> boundaryGroupNames() const;

    MeshRow cellVertices(std::size_t idx) const;
    MeshRow faceVertices(std::size_t f) const;
    std::span<const std::uint32_t> cellNeighbors(std::size_t idx) const;
    std::span<const std::uint32_t> cellFaces(std::size_t idx) const;

    // Shared CSR topology block (cell/face/adjacency connectivity). Always
    // non-null; the connectivity arrays stay empty for structured meshes.
    // Exposed as const: the block is immutable once a mesh is published
    // (RenderMesh co-owns it, and caches key on its identity). The only
    // post-construction mutation is the load-time MeshBuildPolicy enrichment
    // (friend access to topo_, pre-publication).
    std::shared_ptr<const UnstructuredTopology> topology() const { return topo_; }
    // Materialized oriented loops of cell idx. Returned BY VALUE from the
    // flat occurrence store; meshgen calls this offline (range-for temporaries
    // are safe). App load paths free the occurrence store via
    // releaseFaceLoopStorage() and do not call this afterwards.
    std::vector<std::vector<std::size_t>> cellFaceLoops(std::size_t idx) const;
    const std::size_t* ownerPtr() const noexcept { return owner_.data(); }
    const char* isBoundaryPtr() const noexcept { return isBoundary_.data(); }
    const std::size_t* neighborPtr() const noexcept { return neighbor_.data(); }
    const double* faceAreaPtr() const noexcept { return faceArea_.data(); }
    const double* faceDistPtr() const noexcept { return faceDist_.data(); }
    const double* faceWeightPtr() const noexcept { return faceWeights_.data(); }
    const double* cellVolumePtr() const noexcept { return cellVolumes_.data(); }
    const double* cellCenterPtr(std::size_t idx) const noexcept { return cellCenters_[idx].data(); }
    const double* faceNormalPtr(std::size_t f) const noexcept { return faceNormal_[f].data(); }
    const double* faceCenterPtr(std::size_t f) const noexcept { return faceCenter_[f].data(); }

    std::array<std::size_t, Dim> dims_;
    std::array<double, Dim> lengths_{};
    std::array<double, Dim> spacings_{};
    std::array<std::size_t, Dim> strides_{};
    std::size_t nCells_ = 0;
    bool uniform_ = true;
    std::array<std::vector<double>, Dim> faceCoords_;

    std::size_t nFaces_ = 0;
    std::size_t nonManifoldFaces_ = 0; // faces shared by >2 cells (counted, first pair kept)
    std::vector<std::size_t> owner_;
    std::vector<std::size_t> neighbor_;
    std::vector<double> faceArea_;
    std::vector<std::array<double, Dim>> faceNormal_;
    std::vector<std::array<double, Dim>> faceCenter_;
    std::vector<double> faceDist_;
    std::vector<double> faceWeights_;

    std::vector<std::array<double, Dim>> vertices_;
    // Explicit per-cell oriented face loops in flat occurrence-CSR form.
    // Construction input only; released by releaseFaceLoopStorage() once the
    // canonical face table is built. Empty => topology is inferred from the
    // cell vertex list.
    FlatCellFaces flatFaces_;
    std::vector<std::array<double, Dim>> cellCenters_;
    std::vector<double> cellVolumes_;
    std::vector<char> isBoundary_;
    bool unstructured_ = false;
    std::map<std::string, std::vector<std::size_t>> boundaryGroups_;
    // Boundary-direction caches (face ids); the cell->face/neighbor CSR
    // adjacency lives in topo_.
    std::vector<std::vector<std::size_t>> boundaryFacesCache_;
    std::vector<std::size_t> nFacesOnBoundaryCache_;

private:
    // Flat CSR topology shared with the render-side RenderMesh. Mutable only
    // here (construction) and in the load-time MeshBuildPolicy enrichment
    // (friend, pre-publication); Mesh copies share the block, safe precisely
    // because topology() publishes it as const.
    template<std::size_t> friend struct cfd::mesh_build::MeshBuildPolicy;
    std::shared_ptr<UnstructuredTopology> topo_ =
        std::make_shared<UnstructuredTopology>();

    std::size_t cellIndex_(const std::array<std::size_t, Dim>& c) const;
    void precomputeCellData_();
    void initUniform_(std::array<std::size_t, Dim> n, std::array<double, Dim> l);
    static std::vector<double> geometricStretching_(std::size_t n, double L, double r);
    std::array<double, Dim> computeCellCenter_(MeshRow cell) const;
    // Ordered vertex loops of the faces of cell `ci` (explicit topology when
    // supplied, otherwise inferred from the cell's vertex list).
    std::vector<std::vector<std::size_t>> cellFaceLoops_(std::size_t ci) const;
    // Area, unit normal and centroid of a 3D polygon given as an ordered
    // vertex loop. The normal follows the loop orientation; the area is the
    // vector-area magnitude (0.5*|Newell|) so area*normal == integral of n
    // over the face, as flux/divergence callers require.
    void polygonGeometry3D_(const std::vector<std::size_t>& loop,
                            double& area,
                            std::array<double, 3>& normal,
                            std::array<double, 3>& centroid) const;
    // Volume and centroid of every unstructured cell.
    void computeUnstructuredCellData_();
    void computeUnstructuredFaceData_();
    void computeFaceData_();
    void buildAdjacencyAndBoundaryCache_();
    struct FaceKeyHash {
        std::size_t operator()(const std::vector<std::size_t>& k) const noexcept {
            std::size_t h = k.size();
            for (auto v : k) h ^= std::hash<std::size_t>{}(v + 0x9e3779b97f4a7c15ULL + (h<<6) + (h>>2));
            return h;
        }
    };
};

extern template class Mesh<2>;
extern template class Mesh<3>;

} // namespace fvm
