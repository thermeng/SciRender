#include "mesh/Mesh.h"

#include <algorithm>
#include <cstdint>
#include <unordered_map>
#include <utility>

namespace fvm {

template<std::size_t Dim>
Mesh<Dim>::Mesh(std::array<std::size_t, Dim> n, std::array<double, Dim> l) {
    initUniform_(n, l);
}

template<std::size_t Dim>
Mesh<Dim> Mesh<Dim>::makeStretching(std::array<std::size_t, Dim> n,
                                    std::array<double, Dim> l,
                                    std::array<double, Dim> ratio) {
    Mesh m;
    for (std::size_t d = 0; d < Dim; ++d) {
        if (n[d] == 0) throw std::invalid_argument("Mesh dimensions must be > 0");
        if (l[d] <= 0.0) throw std::invalid_argument("Domain lengths must be > 0");
        if (ratio[d] <= 0.0)
            throw std::invalid_argument("Stretching ratio must be > 0");
    }
    m.dims_ = n;
    m.lengths_ = l;
    m.strides_[0] = 1;
    for (std::size_t d = 1; d < Dim; ++d) {
        m.strides_[d] = m.strides_[d - 1] * m.dims_[d - 1];
    }
    m.nCells_ = m.dims_[Dim - 1] * m.strides_[Dim - 1];

    for (std::size_t d = 0; d < Dim; ++d) {
        m.faceCoords_[d] = geometricStretching_(n[d], l[d], ratio[d]);
        m.spacings_[d] = l[d] / static_cast<double>(n[d]);
    }
    m.uniform_ = false;
    m.precomputeCellData_();
    m.computeFaceData_();
    return m;
}

namespace {

// Flatten nested cell node lists into the topology CSR. Offsets and
// connectivity are produced separately so the nested Mesh constructor can
// delegate straight to Mesh::fromFlat(); each walk is O(total cell nodes).
std::vector<std::uint32_t> flattenCellOffsets(
    const std::vector<std::vector<std::size_t>>& cells) {
    std::vector<std::uint32_t> off(cells.size() + 1, 0);
    std::uint32_t cur = 0;
    for (std::size_t c = 0; c < cells.size(); ++c) {
        off[c] = cur;
        cur += static_cast<std::uint32_t>(cells[c].size());
    }
    off[cells.size()] = cur;
    return off;
}

std::vector<std::uint32_t> flattenCellConnectivity(
    const std::vector<std::vector<std::size_t>>& cells) {
    std::size_t totalVerts = 0;
    for (const auto& cell : cells) totalVerts += cell.size();
    if (totalVerts > 0xFFFFFFFFu)
        throw std::runtime_error("Mesh: cell connectivity exceeds 32-bit index range");
    std::vector<std::uint32_t> conn;
    conn.reserve(totalVerts);
    for (const auto& cell : cells)
        for (std::size_t v : cell)
            conn.push_back(static_cast<std::uint32_t>(v));
    return conn;
}

} // namespace

template<std::size_t Dim>
Mesh<Dim>::Mesh(std::vector<std::array<double, Dim>> vertices,
                std::vector<std::vector<std::size_t>> cells,
                std::vector<std::vector<std::vector<std::size_t>>> cellFaces)
    : Mesh(Mesh<Dim>::fromFlat(
          std::move(vertices),
          flattenCellOffsets(cells),
          flattenCellConnectivity(cells),
          FlatCellFaces::fromNested(cellFaces))) {}

template<std::size_t Dim>
Mesh<Dim> Mesh<Dim>::fromFlat(std::vector<std::array<double, Dim>> vertices,
                              std::vector<std::uint32_t> cellNodeOff,
                              std::vector<std::uint32_t> cellNodeVerts,
                              FlatCellFaces cellFaces) {
    Mesh<Dim> m;
    m.vertices_ = std::move(vertices);
    m.unstructured_ = true;

    // The cell-node CSR is the topology's cell connectivity; reject a
    // malformed producer buffer rather than indexing out of range later.
    if (cellNodeOff.empty() || cellNodeOff.front() != 0 ||
        cellNodeOff.back() != static_cast<std::uint32_t>(cellNodeVerts.size())) {
        throw std::runtime_error("Mesh::fromFlat: malformed cell-node CSR offsets");
    }
    if (cellNodeVerts.size() > 0xFFFFFFFFu)
        throw std::runtime_error("Mesh: cell connectivity exceeds 32-bit index range");

    // Validate the occurrence CSR's INTERNAL consistency. This deliberately
    // does not require cellOcc to cover every cell: a partial explicit list
    // (and the empty default) must keep the per-cell tet/hex inference
    // fallback in cellFaceLoops_. But fronts, terminal counts and monotonic
    // offsets are invariants every producer (builder, fromNested, hand-filled
    // buffers) maintains; a slip there otherwise becomes silent wrong
    // topology instead of a clear error.
    if (!cellFaces.cellOcc.empty() || !cellFaces.loopOff.empty() ||
        !cellFaces.verts.empty()) {
        auto malformed = []() {
            throw std::runtime_error("Mesh::fromFlat: malformed FlatCellFaces CSR");
        };
        if (cellFaces.cellOcc.empty() || cellFaces.loopOff.empty()) malformed();
        if (cellFaces.cellOcc.front() != 0 || cellFaces.loopOff.front() != 0)
            malformed();
        if (cellFaces.cellOcc.back() != cellFaces.loopOff.size() - 1) malformed();
        if (cellFaces.verts.size() > 0xFFFFFFFFu) malformed();
        if (cellFaces.loopOff.back() !=
            static_cast<std::uint32_t>(cellFaces.verts.size()))
            malformed();
        for (std::size_t i = 1; i < cellFaces.cellOcc.size(); ++i)
            if (cellFaces.cellOcc[i] < cellFaces.cellOcc[i - 1]) malformed();
        for (std::size_t i = 1; i < cellFaces.loopOff.size(); ++i)
            if (cellFaces.loopOff[i] < cellFaces.loopOff[i - 1]) malformed();
    }

    m.nCells_ = cellNodeOff.size() - 1;
    m.flatFaces_ = std::move(cellFaces);
    m.topo_->cellOffsets = std::move(cellNodeOff);
    m.topo_->cellConnectivity = std::move(cellNodeVerts);

    m.cellCenters_.resize(m.nCells_);
    m.cellVolumes_.resize(m.nCells_);
    m.isBoundary_.resize(m.nCells_, false);

    // Cell geometry first: the face normals are oriented with respect to the
    // cell centres, so the centres must be known before the face table is built.
    m.computeUnstructuredCellData_();

    m.computeUnstructuredFaceData_();
    return m;
}

template<std::size_t Dim>
const std::array<std::size_t, Dim>& Mesh<Dim>::dims() const { return dims_; }

template<std::size_t Dim>
const std::array<double, Dim>& Mesh<Dim>::lengths() const { return lengths_; }

template<std::size_t Dim>
const std::array<double, Dim>& Mesh<Dim>::spacings() const { return spacings_; }

template<std::size_t Dim>
const std::array<std::size_t, Dim>& Mesh<Dim>::strides() const { return strides_; }

template<std::size_t Dim>
bool Mesh<Dim>::isUniform() const { return uniform_; }

template<std::size_t Dim>
bool Mesh<Dim>::isUnstructured() const { return unstructured_; }

template<std::size_t Dim>
std::size_t Mesh<Dim>::n(std::size_t d) const {
    if (unstructured_) throw std::logic_error("Mesh::n(d) not valid for unstructured mesh");
    return dims_[d];
}

template<std::size_t Dim>
double Mesh<Dim>::dx(std::size_t d) const {
    if (unstructured_) throw std::logic_error("Mesh::dx(d) not valid for unstructured mesh");
    return spacings_[d];
}

template<std::size_t Dim>
double Mesh<Dim>::lx(std::size_t d) const {
    if (unstructured_) throw std::logic_error("Mesh::lx(d) not valid for unstructured mesh");
    return lengths_[d];
}

template<std::size_t Dim>
double Mesh<Dim>::dx(std::size_t d, std::size_t cellIdx) const {
    if (unstructured_) throw std::logic_error("Mesh::dx(d,cellIdx) not valid for unstructured mesh");
    if (uniform_) return spacings_[d];
    auto c = cellCoords(cellIdx);
    return faceCoords_[d][c[d] + 1] - faceCoords_[d][c[d]];
}

template<std::size_t Dim>
double Mesh<Dim>::faceCoord(std::size_t d, std::size_t faceIdx) const {
    if (unstructured_) throw std::logic_error("Mesh::faceCoord not valid for unstructured mesh");
    if (uniform_) return static_cast<double>(faceIdx) * spacings_[d];
    return faceCoords_[d][faceIdx];
}

template<std::size_t Dim>
double Mesh<Dim>::faceArea(std::size_t d, std::size_t idx) const {
    if (unstructured_) throw std::logic_error("Mesh::faceArea(d,idx) not valid for unstructured mesh");
    double area = 1.0;
    auto c = cellCoords(idx);
    for (std::size_t dd = 0; dd < Dim; ++dd) {
        if (dd != d) {
            if (uniform_) {
                area *= spacings_[dd];
            } else {
                area *= (faceCoords_[dd][c[dd] + 1] - faceCoords_[dd][c[dd]]);
            }
        }
    }
    return area;
}

template<std::size_t Dim>
std::size_t Mesh<Dim>::cellIndex(const std::array<std::size_t, Dim>& c) const {
    if (unstructured_) throw std::logic_error("Mesh::cellIndex not valid for unstructured mesh");
    return cellIndex_(c);
}

template<std::size_t Dim>
std::array<std::size_t, Dim> Mesh<Dim>::cellCoords(std::size_t idx) const {
    if (unstructured_) throw std::logic_error("Mesh::cellCoords not valid for unstructured mesh");
    std::array<std::size_t, Dim> c{};
    for (std::size_t d = 0; d < Dim; ++d) {
        c[d] = (idx / strides_[d]) % dims_[d];
    }
    return c;
}

template<std::size_t Dim>
std::pair<std::size_t, int> Mesh<Dim>::neighborOffset(std::size_t idx, std::size_t d, int sign) const {
    if (unstructured_) throw std::logic_error("Mesh::neighborOffset not valid for unstructured mesh");
    std::array<std::size_t, Dim> c = cellCoords(idx);
    if (sign > 0 && c[d] == dims_[d] - 1) return {0, -1};
    if (sign < 0 && c[d] == 0) return {0, -1};
    c[d] += sign;
    return {cellIndex_(c), 0};
}

template<std::size_t Dim>
std::size_t Mesh<Dim>::nFacesOnBoundary(std::size_t d, int sign) const {
    std::size_t idx = d * 2 + (sign < 0 ? 0 : 1);
    if (idx < nFacesOnBoundaryCache_.size() && boundaryFacesCache_.size() == 2 * Dim) {
        return nFacesOnBoundaryCache_[idx];
    }
    if (unstructured_) {
        std::size_t count = 0;
        for (std::size_t f = 0; f < nFaces_; ++f) {
            if (neighbor_[f] != std::size_t(-1)) continue;
            const auto& normal = faceNormal_[f];
            double maxComp = 0.0;
            for (std::size_t dd = 0; dd < Dim; ++dd)
                maxComp = std::max(maxComp, std::abs(normal[dd]));
            if (std::abs(normal[d]) >= 0.9 * maxComp
                && ((sign < 0 && normal[d] < -0.5) || (sign > 0 && normal[d] > 0.5))) {
                ++count;
            }
        }
        return count;
    }
    return (nFaces_ / dims_[d]);
}

template<std::size_t Dim>
const std::vector<std::size_t>& Mesh<Dim>::boundaryFaces(std::size_t d, int sign) const {
    std::size_t idx = d * 2 + (sign < 0 ? 0 : 1);
    if (idx < boundaryFacesCache_.size()) return boundaryFacesCache_[idx];
    static const std::vector<std::size_t> empty;
    return empty;
}

template<std::size_t Dim>
const std::vector<std::array<double, Dim>>& Mesh<Dim>::vertices() const {
    return vertices_;
}

template<std::size_t Dim>
MeshRows Mesh<Dim>::cells() const {
    return {&topo_->cellOffsets, &topo_->cellConnectivity};
}

template<std::size_t Dim>
void Mesh<Dim>::setBoundaryGroups(std::map<std::string, std::vector<std::size_t>> groups) {
    boundaryGroups_ = std::move(groups);
}

template<std::size_t Dim>
const std::map<std::string, std::vector<std::size_t>>& Mesh<Dim>::boundaryGroups() const {
    return boundaryGroups_;
}

template<std::size_t Dim>
const std::vector<std::size_t>* Mesh<Dim>::boundaryGroupFaces(const std::string& name) const {
    auto it = boundaryGroups_.find(name);
    return (it != boundaryGroups_.end()) ? &it->second : nullptr;
}

template<std::size_t Dim>
std::vector<std::string> Mesh<Dim>::boundaryGroupNames() const {
    std::vector<std::string> names;
    for (const auto& [name, _] : boundaryGroups_) {
        names.push_back(name);
    }
    return names;
}

template<std::size_t Dim>
MeshRow Mesh<Dim>::cellVertices(std::size_t idx) const {
    return MeshRows{&topo_->cellOffsets, &topo_->cellConnectivity}[idx];
}

template<std::size_t Dim>
MeshRow Mesh<Dim>::faceVertices(std::size_t f) const {
    return MeshRows{&topo_->faceOffsets, &topo_->faceConnectivity}[f];
}

template<std::size_t Dim>
std::span<const std::uint32_t> Mesh<Dim>::cellNeighbors(std::size_t idx) const {
    const auto& off = topo_->cellNeighborOffsets;
    if (idx + 1 >= off.size()) return {};
    const std::uint32_t b = off[idx];
    const std::uint32_t e = off[idx + 1];
    return {topo_->cellNeighborIds.data() + b, static_cast<std::size_t>(e - b)};
}

template<std::size_t Dim>
std::span<const std::uint32_t> Mesh<Dim>::cellFaces(std::size_t idx) const {
    const auto& off = topo_->cellFaceOffsets;
    if (idx + 1 >= off.size()) return {};
    const std::uint32_t b = off[idx];
    const std::uint32_t e = off[idx + 1];
    return {topo_->cellFaceIds.data() + b, static_cast<std::size_t>(e - b)};
}

// --- Private method implementations ---

template<std::size_t Dim>
std::size_t Mesh<Dim>::cellIndex_(const std::array<std::size_t, Dim>& c) const {
    std::size_t idx = 0;
    for (std::size_t d = 0; d < Dim; ++d) {
        idx += c[d] * strides_[d];
    }
    return idx;
}

template<std::size_t Dim>
void Mesh<Dim>::precomputeCellData_() {
    cellVolumes_.resize(nCells_);
    cellCenters_.resize(nCells_);
    isBoundary_.resize(nCells_, false);

    for (std::size_t idx = 0; idx < nCells_; ++idx) {
        if (uniform_) {
            double vol = 1.0;
            for (std::size_t d = 0; d < Dim; ++d) vol *= spacings_[d];
            cellVolumes_[idx] = vol;
        } else {
            auto c = cellCoords(idx);
            double vol = 1.0;
            for (std::size_t d = 0; d < Dim; ++d) {
                vol *= faceCoords_[d][c[d] + 1] - faceCoords_[d][c[d]];
            }
            cellVolumes_[idx] = vol;
        }

        // Precompute cell center for O(1) lookup
        if (uniform_) {
            std::array<double, Dim> coords{};
            for (std::size_t d = 0; d < Dim; ++d) {
                std::size_t i = (idx / strides_[d]) % dims_[d];
                coords[d] = (static_cast<double>(i) + 0.5) * spacings_[d];
            }
            cellCenters_[idx] = coords;
        } else {
            auto c = cellCoords(idx);
            std::array<double, Dim> coords{};
            for (std::size_t d = 0; d < Dim; ++d) {
                coords[d] = 0.5 * (faceCoords_[d][c[d]] + faceCoords_[d][c[d] + 1]);
            }
            cellCenters_[idx] = coords;
        }

        auto c = cellCoords(idx);
        for (std::size_t d = 0; d < Dim; ++d) {
            if (c[d] == 0 || c[d] == dims_[d] - 1) {
                isBoundary_[idx] = true;
                break;
            }
        }
    }
}

template<std::size_t Dim>
void Mesh<Dim>::initUniform_(std::array<std::size_t, Dim> n, std::array<double, Dim> l) {
    for (std::size_t d = 0; d < Dim; ++d) {
        if (n[d] == 0) throw std::invalid_argument("Mesh dimensions must be > 0");
        if (l[d] <= 0.0) throw std::invalid_argument("Domain lengths must be > 0");
    }
    dims_ = n;
    lengths_ = l;
    uniform_ = true;

    strides_[0] = 1;
    for (std::size_t d = 1; d < Dim; ++d) {
        strides_[d] = strides_[d - 1] * dims_[d - 1];
    }
    nCells_ = dims_[Dim - 1] * strides_[Dim - 1];
    for (std::size_t d = 0; d < Dim; ++d) {
        spacings_[d] = lengths_[d] / static_cast<double>(dims_[d]);
    }
    precomputeCellData_();
    computeFaceData_();
}

template<std::size_t Dim>
std::vector<double> Mesh<Dim>::geometricStretching_(std::size_t n, double L, double r) {
    std::vector<double> faces(n + 1);
    if (r == 1.0) {
        double dx = L / static_cast<double>(n);
        for (std::size_t i = 0; i <= n; ++i) {
            faces[i] = static_cast<double>(i) * dx;
        }
    } else {
        double dx0 = L * (r - 1.0) / (std::pow(r, static_cast<double>(n)) - 1.0);
        faces[0] = 0.0;
        double x = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            x += dx0 * std::pow(r, static_cast<double>(i));
            faces[i + 1] = x;
        }
        faces[n] = L;
    }
    return faces;
}

template<std::size_t Dim>
std::array<double, Dim> Mesh<Dim>::computeCellCenter_(
    MeshRow cell) const {
    std::array<double, Dim> center{};
    double nVerts = static_cast<double>(cell.size());
    for (std::size_t d = 0; d < Dim; ++d) {
        for (std::size_t v = 0; v < cell.size(); ++v) {
            center[d] += vertices_[cell[v]][d];
        }
        center[d] /= nVerts;
    }
    return center;
}

template<std::size_t Dim>
std::vector<std::vector<std::size_t>> Mesh<Dim>::cellFaceLoops_(std::size_t ci) const {
    if (ci < flatFaces_.cellCount()) {
        return flatFaces_.cellLoops(ci);
    }
    const MeshRow cell = cellVertices(ci);
    const std::size_t nv = cell.size();
    std::vector<std::vector<std::size_t>> loops;
    if constexpr (Dim == 2) {
        loops.reserve(nv);
        for (std::size_t i = 0; i < nv; ++i) {
            loops.push_back({cell[i], cell[(i + 1) % nv]});
        }
    } else if constexpr (Dim == 3) {
        if (nv == 4) {
            // Tetrahedron: the four triangular faces.
            loops = {{cell[0], cell[1], cell[2]},
                     {cell[0], cell[1], cell[3]},
                     {cell[0], cell[2], cell[3]},
                     {cell[1], cell[2], cell[3]}};
        } else if (nv == 8) {
            // Hexahedron in standard element order: 0-3 bottom, 4-7 top.
            loops = {{cell[0], cell[1], cell[2], cell[3]},
                     {cell[4], cell[5], cell[6], cell[7]},
                     {cell[0], cell[1], cell[5], cell[4]},
                     {cell[2], cell[3], cell[7], cell[6]},
                     {cell[0], cell[3], cell[7], cell[4]},
                     {cell[1], cell[2], cell[6], cell[5]}};
        } else {
            // No topology is implied by this vertex count: a pyramid has 5
            // vertices, a prism 6, a general polyhedron any number, and their
            // faces are not a triangle fan from vertex 0. Inferring one does
            // not merely lose accuracy - the faces do not match the
            // neighbour's, so the mesh grows phantom boundary faces and wrong
            // volumes. Refuse instead of silently building a corrupt mesh.
            throw std::runtime_error(
                "Mesh: cell " + std::to_string(ci) + " has " +
                std::to_string(nv) +
                " vertices and no explicit face list; only tetrahedra (4) and "
                "hexahedra (8) can be inferred in 3D");
        }
    }
    return loops;
}

template<std::size_t Dim>
std::vector<std::vector<std::size_t>> Mesh<Dim>::cellFaceLoops(std::size_t idx) const {
    // Public/offline (meshgen) access: materialize the flat occurrence loops.
    // Unlike the private helper this never infers tet/hex topology.
    if (idx < flatFaces_.cellCount()) return flatFaces_.cellLoops(idx);
    return {};
}

template<std::size_t Dim>
void Mesh<Dim>::polygonGeometry3D_(const std::vector<std::size_t>& loop,
                                    double& area,
                                    std::array<double, 3>& normal,
                                    std::array<double, 3>& centroid) const {
    area = 0.0;
    normal = {0.0, 0.0, 0.0};
    centroid = {0.0, 0.0, 0.0};
    if constexpr (Dim != 3) {
        return;  // only meaningful in 3D
    }
    const std::size_t n = loop.size();
    if (n == 0) return;
    if (n < 3) {
        // Degenerate "face" (a point or an edge): no area, no normal.
        for (std::size_t d = 0; d < 3; ++d) {
            double s = 0.0;
            for (std::size_t v = 0; v < n; ++v) s += vertices_[loop[v]][d];
            centroid[d] = s / static_cast<double>(n);
        }
        return;
    }

    // Newell normal: the sum of the fan triangles' area vectors, so it is the
    // area-weighted average normal of a warped polygon and the exact normal of
    // a planar one.
    double nw[3] = {0.0, 0.0, 0.0};
    for (std::size_t i = 0; i < n; ++i) {
        const auto& p = vertices_[loop[i]];
        const auto& q = vertices_[loop[(i + 1) % n]];
        nw[0] += p[1] * q[2] - p[2] * q[1];
        nw[1] += p[2] * q[0] - p[0] * q[2];
        nw[2] += p[0] * q[1] - p[1] * q[0];
    }
    const double mag = std::sqrt(nw[0] * nw[0] + nw[1] * nw[1] + nw[2] * nw[2]);

    // Fan triangulation centroid, weighted by each triangle's *signed* area
    // along the Newell normal. Unsigned weights are only correct for convex
    // faces: on a non-convex cap (a cell plane minus a sphere bite) the fan
    // triangles overlap, their unsigned areas double-count the overlap and
    // the centroid drifts outside the face. The signed sum is the exact
    // projected area and centroid of any simple polygon.
    double signedArea = 0.0;
    double fanArea = 0.0;
    double c[3] = {0.0, 0.0, 0.0};
    const bool haveNormal = mag > 0.0;
    const double nx = haveNormal ? nw[0] / mag : 0.0;
    const double ny = haveNormal ? nw[1] / mag : 0.0;
    const double nz = haveNormal ? nw[2] / mag : 0.0;
    for (std::size_t i = 1; i + 1 < n; ++i) {
        const auto& p0 = vertices_[loop[0]];
        const auto& p1 = vertices_[loop[i]];
        const auto& p2 = vertices_[loop[i + 1]];
        const double e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
        const double e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
        const double cr[3] = {e1[1] * e2[2] - e1[2] * e2[1],
                              e1[2] * e2[0] - e1[0] * e2[2],
                              e1[0] * e2[1] - e1[1] * e2[0]};
        fanArea += 0.5 * std::sqrt(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
        const double s = 0.5 * (cr[0] * nx + cr[1] * ny + cr[2] * nz);
        if (s == 0.0) continue;
        signedArea += s;
        for (std::size_t d = 0; d < 3; ++d) {
            c[d] += s * (p0[d] + p1[d] + p2[d]) / 3.0;
        }
    }
    if (std::abs(signedArea) > 0.0) {
        for (std::size_t d = 0; d < 3; ++d) centroid[d] = c[d] / signedArea;
    } else if (fanArea > 0.0) {
        for (std::size_t d = 0; d < 3; ++d) {
            centroid[d] = 0.0;
            for (std::size_t v = 0; v < n; ++v) centroid[d] += vertices_[loop[v]][d];
            centroid[d] /= static_cast<double>(n);
        }
    } else {
        for (std::size_t d = 0; d < 3; ++d) {
            centroid[d] = 0.0;
            for (std::size_t v = 0; v < n; ++v) centroid[d] += vertices_[loop[v]][d];
            centroid[d] /= static_cast<double>(n);
        }
    }
    if (haveNormal) {
        normal[0] = nx;
        normal[1] = ny;
        normal[2] = nz;
    }
    // Area is |vector area| (0.5*|Newell|), not the fan surface area: every
    // caller multiplies area by the unit normal (face fluxes, divergence
    // volume), which needs area*normal == integral of n over the face. For a
    // warped face the fan area exceeds |S| by a per-face factor, breaking
    // sum(S) = 0 over a closed cell and corrupting cell volumes/centroids
    // (measured 1000x off on trimmed polyhedra with warped faces).
    area = haveNormal ? 0.5 * mag : fanArea;
}

template<std::size_t Dim>
void Mesh<Dim>::computeUnstructuredCellData_() {
    cellVolumes_.assign(nCells_, 0.0);
    cellCenters_.assign(nCells_, std::array<double, Dim>{});

    for (std::size_t ci = 0; ci < nCells_; ++ci) {
        if constexpr (Dim == 2) {
            // Shoelace area and the matching polygon centroid. The centroid is
            // the true area centroid, not the average of the vertices: the
            // latter is only equal to it for triangles and it feeds the face
            // distances, the interpolation weights and every gradient
            // reconstruction, so the error would propagate through the whole
            // discretisation.
            const MeshRow cell = cellVertices(ci);
            const std::size_t nv = cell.size();
            double a2 = 0.0;      // twice the signed area
            double cx = 0.0, cy = 0.0;
            for (std::size_t i = 0; i < nv; ++i) {
                const std::size_t j = (i + 1) % nv;
                const auto& pi = vertices_[cell[i]];
                const auto& pj = vertices_[cell[j]];
                const double cr = pi[0] * pj[1] - pj[0] * pi[1];
                a2 += cr;
                cx += (pi[0] + pj[0]) * cr;
                cy += (pi[1] + pj[1]) * cr;
            }
            const double area = std::abs(a2) / 2.0;
            cellVolumes_[ci] = area;
            if (area > 1e-30) {
                cellCenters_[ci][0] = cx / (3.0 * a2);
                cellCenters_[ci][1] = cy / (3.0 * a2);
            } else {
                cellCenters_[ci] = computeCellCenter_(cell);
            }
        } else {
            // Divergence theorem over the cell's own faces, summed over each
            // face's fan triangles with the triangle's own vector area:
            //   V      = (1/3) sum_t S_t . x_t
            //   V * c  = (1/4) sum_t (S_t . x_t) x_t
            // Per-triangle accumulation is exact for a warped face; a single
            // (area, normal, centroid) triple per face is not. Needs no
            // assumption about the element type, so a hexahedron read in a
            // non-VTK vertex order, a prism or a general polyhedron all get
            // the right volume and centroid.
            const auto loops = cellFaceLoops_(ci);
            const std::array<double, Dim> guess = computeCellCenter_(cellVertices(ci));

            // Sum the divergence theorem over one oriented face loop.
            auto accumulate = [&](const std::vector<std::size_t>& loop, double& vol,
                                  double mom[3]) {
                if (loop.size() < 3) return;
                for (std::size_t i = 1; i + 1 < loop.size(); ++i) {
                    const auto& p0 = vertices_[loop[0]];
                    const auto& p1 = vertices_[loop[i]];
                    const auto& p2 = vertices_[loop[i + 1]];
                    const double e1[3] = {p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2]};
                    const double e2[3] = {p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2]};
                    const double S[3] = {e1[1] * e2[2] - e1[2] * e2[1],
                                         e1[2] * e2[0] - e1[0] * e2[2],
                                         e1[0] * e2[1] - e1[1] * e2[0]};
                    const double sd = S[0] * p0[0] + S[1] * p0[1] + S[2] * p0[2];
                    vol += sd / 6.0;
                    for (std::size_t d = 0; d < 3; ++d)
                        mom[d] += sd * (p0[d] + p1[d] + p2[d]) / 24.0;
                }
            };

            // Orient the cell's face loops into one consistent winding before
            // applying the divergence theorem. Different producers (octree
            // caps, clipped STL facets, CGNS readers) hand us loops with
            // independent winding, and a per-face "point away from the vertex
            // average" test is not enough: on a non-convex cell the average can
            // lie outside the cell and reverse a correctly wound face, which
            // cancels most of the signed volume and throws the centroid outside
            // the cell (measured 0.25 outside on trimmed octree cells).
            // Propagating the orientation through shared edges uses topology
            // only, so it is exact for any closed, orientable polyhedron.
            std::unordered_map<std::uint64_t, std::vector<std::pair<int, int>>> edge;
            auto edgeKey = [](std::size_t a, std::size_t b) {
                return (static_cast<std::uint64_t>(std::min(a, b)) << 32)
                       | static_cast<std::uint64_t>(std::max(a, b));
            };
            for (std::size_t fi = 0; fi < loops.size(); ++fi) {
                const auto& loop = loops[fi];
                if (loop.size() < 3) continue;
                for (std::size_t i = 0; i < loop.size(); ++i) {
                    const std::size_t a = loop[i];
                    const std::size_t b = loop[(i + 1) % loop.size()];
                    if (a == b) continue;
                    edge[edgeKey(a, b)].push_back({static_cast<int>(fi), a < b ? 1 : -1});
                }
            }
            bool consistent = loops.size() >= 4;
            for (const auto& [key, inc] : edge) {
                (void)key;
                if (inc.size() != 2) consistent = false;
            }
            std::vector<int> flip(loops.size(), -1);
            for (std::size_t seed = 0; seed < loops.size() && consistent; ++seed) {
                if (flip[seed] != -1) continue;
                flip[seed] = 0;
                std::vector<int> stack{static_cast<int>(seed)};
                while (!stack.empty() && consistent) {
                    const int fi = stack.back();
                    stack.pop_back();
                    const auto& loop = loops[static_cast<std::size_t>(fi)];
                    for (std::size_t i = 0; i < loop.size(); ++i) {
                        const std::size_t a = loop[i];
                        const std::size_t b = loop[(i + 1) % loop.size()];
                        if (a == b) continue;
                        const int dir = a < b ? 1 : -1;
                        for (const auto& [fi2, dir2] : edge[edgeKey(a, b)]) {
                            if (fi2 == fi) continue;
                            const int s1 = flip[static_cast<std::size_t>(fi)] ? -1 : 1;
                            const int want = (-s1 * dir * dir2 < 0) ? 1 : 0;
                            int& f2 = flip[static_cast<std::size_t>(fi2)];
                            if (f2 == -1) {
                                f2 = want;
                                stack.push_back(fi2);
                            } else if (f2 != want) {
                                consistent = false;
                            }
                        }
                    }
                }
            }
            for (int f : flip)
                if (f == -1) consistent = false;

            if (consistent) {
                std::vector<std::vector<std::size_t>> oriented(loops.size());
                for (std::size_t fi = 0; fi < loops.size(); ++fi) {
                    oriented[fi] = loops[fi];
                    if (flip[fi]) std::reverse(oriented[fi].begin(), oriented[fi].end());
                }
                double vol = 0.0;
                double mom[3] = {0.0, 0.0, 0.0};
                for (const auto& loop : oriented) accumulate(loop, vol, mom);
                if (vol < 0.0) {
                    // Consistently inward: flip every loop so the stored
                    // topology is outward, as the CGNS writer's SIDS face
                    // sign and the face normal convention both assume.
                    vol = -vol;
                    for (std::size_t d = 0; d < 3; ++d) mom[d] = -mom[d];
                    for (auto& loop : oriented) std::reverse(loop.begin(), loop.end());
                }
                cellVolumes_[ci] = vol;
                if (vol > 1e-30) {
                    for (std::size_t d = 0; d < 3; ++d) cellCenters_[ci][d] = mom[d] / vol;
                    // Persist the normalized winding so the face-dedup pass
                    // below consumes the same outward loops the volume used.
                    if (ci < flatFaces_.cellCount())
                        flatFaces_.writeCellLoops(ci, oriented);
                } else {
                    cellCenters_[ci] = guess;
                }
            } else {
                // Open/non-manifold cell (a producer bug): no well-defined
                // polyhedron. Fall back to the old per-face guess heuristic;
                // the caller can still detect the bad cell by its volume.
                double vol = 0.0;
                double mom[3] = {0.0, 0.0, 0.0};
                for (const auto& loop : loops) {
                    double area = 0.0;
                    std::array<double, 3> nrm{};
                    std::array<double, 3> fc{};
                    polygonGeometry3D_(loop, area, nrm, fc);
                    if (area <= 0.0) continue;
                    double s = 0.0;
                    for (std::size_t d = 0; d < 3; ++d) s += (fc[d] - guess[d]) * nrm[d];
                    std::vector<std::size_t> oriented = loop;
                    if (s < 0.0) std::reverse(oriented.begin(), oriented.end());
                    accumulate(oriented, vol, mom);
                }
                cellVolumes_[ci] = std::abs(vol);
                if (std::abs(vol) > 1e-30) {
                    for (std::size_t d = 0; d < 3; ++d) cellCenters_[ci][d] = mom[d] / vol;
                } else {
                    cellCenters_[ci] = guess;
                }
            }
        }
    }
}

template<std::size_t Dim>
void Mesh<Dim>::computeUnstructuredFaceData_() {
    using FaceKey = std::vector<std::size_t>;

    // A face is identified by the SET of its vertices (sorted), so the two
    // cells sharing it agree on the key whatever the orientation of their
    // vertex loops. The loop of the owner cell is kept as well: the face
    // geometry (area, normal, centroid) is computed from the ordered loop, not
    // from the sorted key, because a sorted key destroys the polygon order and
    // with it the area of a warped quadrilateral.
    // Flat occurrence collection: every cell-face loop is appended once
    // to loopFlat (owner order preserved) and once sorted to keyFlat.
    // Occurrences are then sorted by (key, cell) and grouped - the same
    // grouping and deterministic key-sorted face numbering as the old
    // hash-map version, but with two flat buffers instead of three
    // per-face heap allocations (measured ~120 MB transient saved on a
    // 358k-face polyhedral mesh).
    struct Occ {
        std::uint32_t cell = 0;
        std::uint32_t loopStart = 0;
        std::uint32_t loopLen = 0;
        std::uint32_t keyStart = 0;
        std::uint32_t keyLen = 0;
    };
    struct FaceInfo {
        std::size_t owner = 0;
        std::size_t neighbor = std::size_t(-1);
        std::size_t uses = 1;
        std::uint32_t loopStart = 0;
        std::uint32_t loopLen = 0;
    };
    std::vector<std::size_t> loopFlat;
    std::vector<std::size_t> keyFlat;
    std::vector<Occ> occ;
    loopFlat.reserve(nCells_ * 18);
    keyFlat.reserve(nCells_ * 18);
    occ.reserve(nCells_ * 6);
    const std::size_t minLoop = (Dim == 2 ? 2u : 3u);
    for (std::size_t ci = 0; ci < nCells_; ++ci) {
        for (const auto& loop : cellFaceLoops_(ci)) {
            if (loop.size() < minLoop) continue;
            const std::uint32_t loopStart = static_cast<std::uint32_t>(loopFlat.size());
            loopFlat.insert(loopFlat.end(), loop.begin(), loop.end());
            const std::uint32_t keyStart = static_cast<std::uint32_t>(keyFlat.size());
            keyFlat.insert(keyFlat.end(), loop.begin(), loop.end());
            std::sort(keyFlat.begin() + keyStart, keyFlat.end());
            const auto uniqEnd =
                std::unique(keyFlat.begin() + keyStart, keyFlat.end());
            const std::uint32_t keyLen =
                static_cast<std::uint32_t>(uniqEnd - (keyFlat.begin() + keyStart));
            keyFlat.resize(static_cast<std::size_t>(keyStart) + keyLen);
            if (keyLen < minLoop) {
                loopFlat.resize(loopStart);
                continue;
            }
            occ.push_back(Occ{static_cast<std::uint32_t>(ci), loopStart,
                              static_cast<std::uint32_t>(loop.size()), keyStart, keyLen});
        }
    }
    // Deterministic grouping: sort by key, then cell index, so each
    // group's first occurrence is the smallest-cell (owner) occurrence -
    // the same owner/neighbor/numbering the hash-map + sort produced.
    std::sort(occ.begin(), occ.end(), [&](const Occ& A, const Occ& B) {
        const std::size_t a0 = A.keyStart, b0 = B.keyStart;
        const std::size_t n = std::min<std::size_t>(A.keyLen, B.keyLen);
        for (std::size_t i = 0; i < n; ++i) {
            if (keyFlat[a0 + i] != keyFlat[b0 + i])
                return keyFlat[a0 + i] < keyFlat[b0 + i];
        }
        if (A.keyLen != B.keyLen) return A.keyLen < B.keyLen;
        return A.cell < B.cell;
    });
    std::vector<FaceInfo> faces;
    faces.reserve(occ.size() / 2 + 1);
    nonManifoldFaces_ = 0;
    for (std::size_t i = 0; i < occ.size();) {
        std::size_t j = i + 1;
        while (j < occ.size() && occ[j].keyLen == occ[i].keyLen &&
               std::equal(keyFlat.begin() + occ[j].keyStart,
                          keyFlat.begin() + occ[j].keyStart + occ[j].keyLen,
                          keyFlat.begin() + occ[i].keyStart))
            ++j;
        FaceInfo fi;
        fi.owner = occ[i].cell;
        fi.neighbor = (j - i >= 2) ? occ[i + 1].cell : std::size_t(-1);
        fi.uses = j - i;
        fi.loopStart = occ[i].loopStart;
        fi.loopLen = occ[i].loopLen;
        if (fi.uses > 2) ++nonManifoldFaces_;
        faces.push_back(fi);
        i = j;
    }
    occ.clear();
    occ.shrink_to_fit();
    keyFlat.clear();
    keyFlat.shrink_to_fit();

    nFaces_ = faces.size();
    owner_.resize(nFaces_);
    neighbor_.resize(nFaces_);
    faceArea_.resize(nFaces_);
    faceNormal_.resize(nFaces_);
    faceCenter_.resize(nFaces_);
    faceDist_.resize(nFaces_, 0.0);
    faceWeights_.resize(nFaces_, 0.0);
    topo_->faceOffsets.assign(nFaces_ + 1, 0);
    for (std::size_t f = 0; f < nFaces_; ++f)
        topo_->faceOffsets[f + 1] =
            topo_->faceOffsets[f] + faces[f].loopLen;
    topo_->faceConnectivity.resize(topo_->faceOffsets[nFaces_]);
    isBoundary_.assign(nCells_, false);

    for (std::size_t f = 0; f < nFaces_; ++f) {
        const FaceInfo& rec = faces[f];
        owner_[f] = rec.owner;
        neighbor_[f] = rec.neighbor;
        const std::vector<std::size_t> loop(
            loopFlat.begin() + static_cast<std::ptrdiff_t>(rec.loopStart),
            loopFlat.begin() + static_cast<std::ptrdiff_t>(rec.loopStart + rec.loopLen));
        // Keep the ordered loop from the owner cell, not the sorted key: the
        // key is only for identity. Callers that triangulate a face, extract
        // its boundary edges or walk it as a polygon need the cyclic order,
        // and a sorted vertex-id list is not a polygon (it produces a fan of
        // chords instead of the face). Orientation is irrelevant here because
        // faceNormal_ is oriented separately below.
        std::copy(loop.begin(), loop.end(),
                  topo_->faceConnectivity.begin() +
                      static_cast<std::ptrdiff_t>(topo_->faceOffsets[f]));

        if constexpr (Dim == 3) {
            double area = 0.0;
            std::array<double, 3> n{};
            std::array<double, 3> fc{};
            polygonGeometry3D_(loop, area, n, fc);
            faceArea_[f] = area;
            for (std::size_t d = 0; d < 3; ++d) {
                faceCenter_[f][d] = fc[d];
                faceNormal_[f][d] = n[d];
            }
        } else {
            const auto& p0 = vertices_[loop[0]];
            const auto& p1 = vertices_[loop[1]];
            const double dx = p1[0] - p0[0];
            const double dy = p1[1] - p0[1];
            const double mag = std::sqrt(dx * dx + dy * dy);
            faceArea_[f] = mag;
            for (std::size_t d = 0; d < 2; ++d) {
                faceCenter_[f][d] = 0.5 * (p0[d] + p1[d]);
            }
            // Right-hand normal of the loop direction; the orientation is fixed
            // below (owner -> neighbour, or outward for a boundary face).
            faceNormal_[f][0] = mag > 0.0 ? dy / mag : 0.0;
            faceNormal_[f][1] = mag > 0.0 ? -dx / mag : 0.0;
        }

        // Orient the face normal: owner -> neighbour for an internal face,
        // outward from the owner for a boundary face.
        {
            const auto& oc = cellCenters_[owner_[f]];
            double delta[Dim];
            if (neighbor_[f] != std::size_t(-1)) {
                const auto& nc = cellCenters_[neighbor_[f]];
                for (std::size_t dd = 0; dd < Dim; ++dd) delta[dd] = nc[dd] - oc[dd];
            } else {
                for (std::size_t dd = 0; dd < Dim; ++dd) delta[dd] = faceCenter_[f][dd] - oc[dd];
            }
            double dot = 0.0;
            for (std::size_t dd = 0; dd < Dim; ++dd) dot += faceNormal_[f][dd] * delta[dd];
            if (dot < 0.0) {
                for (std::size_t dd = 0; dd < Dim; ++dd) faceNormal_[f][dd] = -faceNormal_[f][dd];
            }
        }

        if (neighbor_[f] != std::size_t(-1)) {
            const auto& oc = cellCenters_[owner_[f]];
            const auto& nc = cellCenters_[neighbor_[f]];
            double dist2 = 0.0;
            for (std::size_t d = 0; d < Dim; ++d) {
                double diff = nc[d] - oc[d];
                dist2 += diff * diff;
            }
            faceDist_[f] = std::sqrt(dist2);
            // Interpolation weight: the parameter of the orthogonal projection
            // of the face centre onto the owner->neighbour segment. This is the
            // exact linear-interpolation coefficient between the two cell
            // centres; the distance ratio |xF-xP|/|xN-xP| overestimates it on
            // a skewed mesh (the face centre is then off the centre-to-centre
            // line) and can even exceed 1, which turns the interpolation into
            // an extrapolation.
            double num = 0.0;
            double den = 0.0;
            for (std::size_t d = 0; d < Dim; ++d) {
                const double pf = faceCenter_[f][d] - oc[d];
                const double pn = nc[d] - oc[d];
                num += pf * pn;
                den += pn * pn;
            }
            double w = (den > 1e-24) ? num / den : 0.5;
            faceWeights_[f] = std::min(1.0, std::max(0.0, w));
        } else {
            const auto& oc = cellCenters_[owner_[f]];
            double dist2 = 0.0;
            for (std::size_t d = 0; d < Dim; ++d) {
                double diff = faceCenter_[f][d] - oc[d];
                dist2 += diff * diff;
            }
            faceDist_[f] = std::sqrt(dist2);
            faceWeights_[f] = 0.0;
            isBoundary_[owner_[f]] = true;
        }
    }
    buildAdjacencyAndBoundaryCache_();
}

template<std::size_t Dim>
void Mesh<Dim>::computeFaceData_() {
    nFaces_ = 0;
    for (std::size_t d = 0; d < Dim; ++d) {
        std::size_t nFacesD = dims_[d] + 1;
        for (std::size_t dd = 0; dd < Dim; ++dd) {
            if (dd != d) nFacesD *= dims_[dd];
        }
        nFaces_ += nFacesD;
    }

    owner_.resize(nFaces_);
    neighbor_.resize(nFaces_, std::size_t(-1));
    faceArea_.resize(nFaces_);
    faceNormal_.resize(nFaces_);
    faceCenter_.resize(nFaces_);
    faceDist_.resize(nFaces_, 0.0);
    faceWeights_.resize(nFaces_, 0.0);

    std::size_t faceOffset = 0;

    for (std::size_t d = 0; d < Dim; ++d) {
        std::size_t crossCells = nCells_ / dims_[d];

        std::array<std::size_t, Dim> crossStrides{};
        {
            std::size_t cs = 1;
            for (std::size_t dd = 0; dd < Dim; ++dd) {
                if (dd != d) {
                    crossStrides[dd] = cs;
                    cs *= dims_[dd];
                }
            }
        }

        for (std::size_t fi = 0; fi <= dims_[d]; ++fi) {
            for (std::size_t ci = 0; ci < crossCells; ++ci) {
                std::size_t f = faceOffset + fi * crossCells + ci;

                std::array<std::size_t, Dim> baseCoords{};
                for (std::size_t dd = 0; dd < Dim; ++dd) {
                    if (dd != d) {
                        baseCoords[dd] = (ci / crossStrides[dd]) % dims_[dd];
                    }
                }

                if (fi == 0) {
                    std::array<std::size_t, Dim> oc = baseCoords;
                    oc[d] = 0;
                    owner_[f] = cellIndex_(oc);
                    neighbor_[f] = std::size_t(-1);
                } else {
                    std::array<std::size_t, Dim> oc = baseCoords;
                    oc[d] = fi - 1;
                    owner_[f] = cellIndex_(oc);
                    if (fi == dims_[d]) {
                        neighbor_[f] = std::size_t(-1);
                    } else {
                        std::array<std::size_t, Dim> nc = baseCoords;
                        nc[d] = fi;
                        neighbor_[f] = cellIndex_(nc);
                    }
                }

                double area = 1.0;
                for (std::size_t dd = 0; dd < Dim; ++dd) {
                    if (dd != d) {
                        if (uniform_) {
                            area *= spacings_[dd];
                        } else {
                            area *= (faceCoords_[dd][baseCoords[dd] + 1] - faceCoords_[dd][baseCoords[dd]]);
                        }
                    }
                }
                faceArea_[f] = area;

                std::array<double, Dim> normal{};
                normal[d] = (fi == 0) ? -1.0 : 1.0;
                faceNormal_[f] = normal;

                std::array<double, Dim> center{};
                for (std::size_t dd = 0; dd < Dim; ++dd) {
                    if (dd == d) {
                        if (uniform_) {
                            center[dd] = static_cast<double>(fi) * spacings_[dd];
                        } else {
                            center[dd] = faceCoords_[dd][fi];
                        }
                    } else {
                        if (uniform_) {
                            center[dd] = (static_cast<double>(baseCoords[dd]) + 0.5) * spacings_[dd];
                        } else {
                            center[dd] = 0.5 * (faceCoords_[dd][baseCoords[dd]]
                                              + faceCoords_[dd][baseCoords[dd] + 1]);
                        }
                    }
                }
                faceCenter_[f] = center;

                if (neighbor_[f] != std::size_t(-1)) {
                    auto oc = cellCenter(owner_[f]);
                    auto nc = cellCenter(neighbor_[f]);
                    double dist2 = 0.0;
                    for (std::size_t dd = 0; dd < Dim; ++dd) {
                        double diff = nc[dd] - oc[dd];
                        dist2 += diff * diff;
                    }
                    faceDist_[f] = std::sqrt(dist2);
                    // w = the parameter of the orthogonal projection of the face
                    // centre onto the owner->neighbour segment (the exact
                    // linear-interpolation coefficient between the two cell
                    // centres). On a uniform grid it is exactly 0.5.
                    double num = 0.0;
                    double den = 0.0;
                    for (std::size_t dd = 0; dd < Dim; ++dd) {
                        const double pf = faceCenter_[f][dd] - oc[dd];
                        const double pn = nc[dd] - oc[dd];
                        num += pf * pn;
                        den += pn * pn;
                    }
                    double w = (den > 1e-24) ? num / den : 0.5;
                    faceWeights_[f] = std::min(1.0, std::max(0.0, w));
                } else {
                    auto oc = cellCenter(owner_[f]);
                    double dist2 = 0.0;
                    for (std::size_t dd = 0; dd < Dim; ++dd) {
                        double diff = faceCenter_[f][dd] - oc[dd];
                        dist2 += diff * diff;
                    }
                    faceDist_[f] = std::sqrt(dist2);
                    faceWeights_[f] = 0.0;
                }
            }
        }
        faceOffset += (dims_[d] + 1) * crossCells;
    }
    buildAdjacencyAndBoundaryCache_();
}

template<std::size_t Dim>
void Mesh<Dim>::releaseFaceLoopStorage() {
    flatFaces_.clear();
    flatFaces_.shrinkToFit();
}

template<std::size_t Dim>
void Mesh<Dim>::buildAdjacencyAndBoundaryCache_() {
    // Flat CSR adjacency: one allocation instead of two per-cell nested
    // vectors (large polyhedral meshes otherwise pay huge allocator overhead).
    std::vector<std::size_t> faceCount(nCells_, 0);
    std::vector<std::size_t> nbCount(nCells_, 0);
    for (std::size_t f = 0; f < nFaces_; ++f) {
        const std::size_t P = owner_[f];
        const std::size_t N = neighbor_[f];
        ++faceCount[P];
        if (N != std::size_t(-1)) {
            ++faceCount[N];
            ++nbCount[P];
            ++nbCount[N];
        }
    }
    auto& topo = *topo_;
    topo.cellFaceOffsets.assign(nCells_ + 1, 0);
    topo.cellNeighborOffsets.assign(nCells_ + 1, 0);
    for (std::size_t c = 0; c < nCells_; ++c) {
        topo.cellFaceOffsets[c + 1] =
            topo.cellFaceOffsets[c] + static_cast<std::uint32_t>(faceCount[c]);
        topo.cellNeighborOffsets[c + 1] =
            topo.cellNeighborOffsets[c] + static_cast<std::uint32_t>(nbCount[c]);
    }
    topo.cellFaceIds.assign(topo.cellFaceOffsets[nCells_], 0);
    topo.cellNeighborIds.assign(topo.cellNeighborOffsets[nCells_], 0);
    std::vector<std::uint32_t> facePos(topo.cellFaceOffsets.begin(),
                                       topo.cellFaceOffsets.end() - 1);
    std::vector<std::uint32_t> nbPos(topo.cellNeighborOffsets.begin(),
                                     topo.cellNeighborOffsets.end() - 1);
    for (std::size_t f = 0; f < nFaces_; ++f) {
        const auto P = static_cast<std::uint32_t>(owner_[f]);
        const std::size_t N = neighbor_[f];
        topo.cellFaceIds[facePos[P]++] = static_cast<std::uint32_t>(f);
        if (N != std::size_t(-1)) {
            const auto N32 = static_cast<std::uint32_t>(N);
            topo.cellFaceIds[facePos[N32]++] = static_cast<std::uint32_t>(f);
            topo.cellNeighborIds[nbPos[P]++] = N32;
            topo.cellNeighborIds[nbPos[N32]++] = P;
        }
    }
    // Boundary cache: 2*Dim directions
    boundaryFacesCache_.assign(2 * Dim, {});
    nFacesOnBoundaryCache_.assign(2 * Dim, 0);
    for (std::size_t f = 0; f < nFaces_; ++f) {
        if (neighbor_[f] != std::size_t(-1)) continue;
        const auto& n = faceNormal_[f];
        // Find dominant direction
        std::size_t maxD = 0;
        double maxA = 0.0;
        for (std::size_t d = 0; d < Dim; ++d) {
            double a = std::abs(n[d]);
            if (a > maxA) { maxA = a; maxD = d; }
        }
        int sign = (n[maxD] < 0) ? -1 : 1;
        std::size_t idx = maxD * 2 + (sign < 0 ? 0 : 1);
        if (idx < boundaryFacesCache_.size()) {
            boundaryFacesCache_[idx].push_back(f);
            nFacesOnBoundaryCache_[idx]++;
        }
    }
}

template class Mesh<2>;
template class Mesh<3>;

} // namespace fvm
