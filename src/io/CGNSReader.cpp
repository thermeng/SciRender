#include "io/CGNSReader.h"

#include "core/cell_topology.h"

#include <cgnslib.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

namespace fvm {
namespace {

void check(int rc, const char* ctx) {
    if (rc != CG_OK) {
        throw std::runtime_error(std::string("CGNSReader: ") + ctx + ": " + cg_get_error());
    }
}

struct File {
    int fn = -1;
    explicit File(const std::string& path) {
        if (cg_open(path.c_str(), CG_MODE_READ, &fn) != CG_OK) {
            throw std::runtime_error("CGNSReader: cannot open '" + path + "': " + cg_get_error());
        }
    }
    ~File() { if (fn >= 0) cg_close(fn); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
};

// First unstructured zone across all bases. Structured zones are rejected:
// the CFD mesh model is cell/face based and has no IJK mapping for them yet.
void firstUnstructuredZone(int fn, int& B, int& Z, cgsize_t* size) {
    int nbases = 0;
    check(cg_nbases(fn, &nbases), "cg_nbases");
    if (nbases < 1) throw std::runtime_error("CGNSReader: file has no CGNSBase_t");
    for (int b = 1; b <= nbases; ++b) {
        int nzones = 0;
        check(cg_nzones(fn, b, &nzones), "cg_nzones");
        for (int z = 1; z <= nzones; ++z) {
            ZoneType_t zt = static_cast<ZoneType_t>(0);
            check(cg_zone_type(fn, b, z, &zt), "cg_zone_type");
            if (zt != CGNS_ENUMV(Unstructured)) continue;
            char name[33];
            check(cg_zone_read(fn, b, z, name, size), "cg_zone_read");
            B = b; Z = z;
            return;
        }
    }
    throw std::runtime_error("CGNSReader: no unstructured zone found "
                             "(structured CGNS zones are not supported)");
}

enum class ElemRole { Volume, BoundaryFace, Ignore, Unsupported };

struct ElemInfo {
    ElemRole role = ElemRole::Ignore;
    int npe = 0;                 // nodes per element
    std::uint8_t vtkType = 0;    // cell_topology type for 3D volume cells
};

// CGNS linear element types in VTK node order. `dim` decides whether TRI/QUAD
// sections are volume cells (2D) or boundary faces (3D).
ElemInfo classify(ElementType_t t, int dim) {
    switch (t) {
        case CGNS_ENUMV(TETRA_4):   return {ElemRole::Volume, 4, cell_topology::kTetra};
        case CGNS_ENUMV(PYRA_5): return {ElemRole::Volume, 5, cell_topology::kPyramid};
        case CGNS_ENUMV(PENTA_6):   return {ElemRole::Volume, 6, cell_topology::kWedge};
        case CGNS_ENUMV(HEXA_8):    return {ElemRole::Volume, 8, cell_topology::kHexahedron};
        case CGNS_ENUMV(TRI_3):
            return dim == 3 ? ElemInfo{ElemRole::BoundaryFace, 3, 0}
                            : ElemInfo{ElemRole::Volume, 3, 0};
        case CGNS_ENUMV(QUAD_4):
            return dim == 3 ? ElemInfo{ElemRole::BoundaryFace, 4, 0}
                            : ElemInfo{ElemRole::Volume, 4, 0};
        case CGNS_ENUMV(BAR_2):
            // 2D boundary "faces" are edges; in 3D they carry no face info.
            return dim == 2 ? ElemInfo{ElemRole::BoundaryFace, 2, 0}
                            : ElemInfo{ElemRole::Ignore, 2, 0};
        case CGNS_ENUMV(NODE):
            return {ElemRole::Ignore, 0, 0};
        case CGNS_ENUMV(NGON_n):
        case CGNS_ENUMV(NFACE_n):
            throw std::runtime_error("CGNSReader: polyhedral elements inside "
                                     "MIXED sections are not supported");
        default:
            // Higher-order variants (TETRA_10, HEXA_20/27, TRI_6, ...) and
            // anything exotic: reject rather than silently drop cells.
            throw std::runtime_error("CGNSReader: unsupported element type " +
                                     std::to_string(static_cast<int>(t)) +
                                     " (only linear TETRA_4/PYRA_5/PENTA_6/HEXA_8"
                                     " and TRI_3/QUAD_4 are supported)");
    }
}

bool isVolumeSection(ElementType_t t) {
    switch (t) {
        case CGNS_ENUMV(TETRA_4):
        case CGNS_ENUMV(PYRA_5):
        case CGNS_ENUMV(PENTA_6):
        case CGNS_ENUMV(HEXA_8):
        case CGNS_ENUMV(NGON_n):
        case CGNS_ENUMV(NFACE_n):
            return true;
        default:
            return false;
    }
}

struct Section {
    ElementType_t type = CGNS_ENUMV(ElementTypeNull);
    cgsize_t start = 0, end = 0;
    std::vector<cgsize_t> conn;   // flat, 1-based, npe per element (fixed types)
    // Polyhedral sections, flat CSR: polyConn holds every element's ids
    // concatenated (NGON: 1-based node ids, NFACE: signed NGON face ids),
    // polyOff[i] starts element i in polyConn (polyOff has count+1 entries).
    // Flat storage matters at scale: a per-element vector-of-vectors for a
    // 358k-face NGON section costs ~5x the flat data in allocation overhead.
    std::vector<cgsize_t> polyConn;
    std::vector<cgsize_t> polyOff;
};

// Read one NGON/NFACE section into flat CSR (conn + offsets, 0-based
// offsets normalized). Standard files carry ElementStartOffset, which
// cg_poly_elements_read returns; some producers omit it and prefix each
// element's list with its length instead - detected via untouched
// sentinel offsets and compacted in place into CSR form.
void readPolySection(int fn, int B, int Z, int S, cgsize_t start, cgsize_t end,
                     std::vector<cgsize_t>& conn, std::vector<cgsize_t>& off) {
    const cgsize_t count = end - start + 1;
    if (count <= 0) throw std::runtime_error("CGNSReader: empty polyhedral section");
    cgsize_t dsz = 0;
    check(cg_ElementDataSize(fn, B, Z, S, &dsz), "cg_ElementDataSize (poly)");
    if (dsz <= 0) throw std::runtime_error("CGNSReader: empty polyhedral connectivity");
    conn.assign(static_cast<std::size_t>(dsz), 0);
    std::vector<cgsize_t> rawOff(static_cast<std::size_t>(count) + 2, -1);
    check(cg_poly_elements_read(fn, B, Z, S, conn.data(), rawOff.data(), nullptr),
          "cg_poly_elements_read");
    bool hasOffsets = false;
    for (cgsize_t i = 0; i <= count; ++i)
        if (rawOff[static_cast<std::size_t>(i)] != -1) hasOffsets = true;

    off.clear();
    off.reserve(static_cast<std::size_t>(count) + 1);
    if (hasOffsets) {
        const cgsize_t base = rawOff[0] == 1 ? 1 : 0;
        if (base != 0 && base != 1)
            throw std::runtime_error("CGNSReader: corrupt polyhedral ElementStartOffset");
        cgsize_t prev = -1;
        for (cgsize_t i = 0; i <= count; ++i) {
            const cgsize_t o = rawOff[static_cast<std::size_t>(i)] - base;
            if (o < prev || o > dsz)
                throw std::runtime_error("CGNSReader: corrupt polyhedral ElementStartOffset");
            prev = o;
            off.push_back(o);
        }
        if (rawOff[static_cast<std::size_t>(count)] - base != dsz)
            throw std::runtime_error("CGNSReader: polyhedral offsets do not cover connectivity");
    } else {
        // Count-prefixed: compact prefixes out in place (write cursor
        // never passes read cursor) and record element starts.
        off.push_back(0);
        std::size_t readPos = 0, writePos = 0;
        for (cgsize_t i = 0; i < count; ++i) {
            const cgsize_t n = conn[readPos++];
            if (n <= 0 || readPos + static_cast<std::size_t>(n) > conn.size())
                throw std::runtime_error("CGNSReader: polyhedral connectivity is not "
                                         "count-prefixed and has no ElementStartOffset");
            for (cgsize_t k = 0; k < n; ++k) conn[writePos++] = conn[readPos++];
            off.push_back(static_cast<cgsize_t>(writePos));
        }
        if (readPos != conn.size())
            throw std::runtime_error("CGNSReader: polyhedral connectivity size mismatch");
        conn.resize(writePos);
    }
}

std::vector<Section> readSections(int fn, int B, int Z, bool connectivity) {
    int nsections = 0;
    check(cg_nsections(fn, B, Z, &nsections), "cg_nsections");
    std::vector<Section> out;
    out.reserve(static_cast<std::size_t>(nsections));
    for (int s = 1; s <= nsections; ++s) {
        Section sec;
        char name[33];
        int nbndry = 0, pflag = 0;
        check(cg_section_read(fn, B, Z, s, name, &sec.type, &sec.start, &sec.end,
                              &nbndry, &pflag), "cg_section_read");
        if (connectivity && (sec.type == CGNS_ENUMV(NGON_n) ||
                             sec.type == CGNS_ENUMV(NFACE_n))) {
            readPolySection(fn, B, Z, s, sec.start, sec.end, sec.polyConn, sec.polyOff);
        } else if (connectivity) {
            // Polyhedral sections cannot be read with cg_elements_read;
            // classify() rejects them below, so leave the connectivity empty
            // rather than failing inside the CGNS call. MIXED is a flat
            // [type, nodes...] stream: cg_poly_elements_read returns it raw.
            cgsize_t dsz = 0;
            check(cg_ElementDataSize(fn, B, Z, s, &dsz), "cg_ElementDataSize");
            sec.conn.resize(static_cast<std::size_t>(dsz));
            if (sec.type == CGNS_ENUMV(MIXED)) {
                check(cg_poly_elements_read(fn, B, Z, s, sec.conn.data(),
                                            nullptr, nullptr),
                      "cg_poly_elements_read (MIXED)");
            } else {
                check(cg_elements_read(fn, B, Z, s, sec.conn.data(), nullptr),
                      "cg_elements_read");
            }
        }
        out.push_back(std::move(sec));
    }
    return out;
}

struct VecHash {
    std::size_t operator()(const std::vector<std::size_t>& v) const noexcept {
        std::size_t h = 1469598103934665603ull;
        for (std::size_t x : v) {
            h ^= x + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        }
        return h;
    }
};

std::vector<std::size_t> sortedKey(const cgsize_t* p, std::size_t n) {
    std::vector<std::size_t> key(n);
    for (std::size_t i = 0; i < n; ++i) key[i] = static_cast<std::size_t>(p[i] - 1);
    std::sort(key.begin(), key.end());
    return key;
}

} // namespace

template<std::size_t Dim>
int CGNSReader<Dim>::detectDimension(const std::string& filename) {
    File f(filename);
    int B = 0, Z = 0;
    cgsize_t size[3] = {0, 0, 0};
    firstUnstructuredZone(f.fn, B, Z, size);
    const auto sections = readSections(f.fn, B, Z, /*connectivity=*/false);
    if (sections.empty()) {
        throw std::runtime_error("CGNSReader: zone has no element sections");
    }
    {
        int cellDim = 0, physDim = 0;
        char baseName[33];
        if (cg_base_read(f.fn, B, baseName, &cellDim, &physDim) == CG_OK) {
            for (const auto& s : sections) {
                if (s.type == CGNS_ENUMV(NGON_n) || s.type == CGNS_ENUMV(NFACE_n))
                    return cellDim == 2 ? 2 : 3;
                if (isVolumeSection(s.type)) return 3;
            }
        }
    }
    for (const auto& s : sections) {
        if (isVolumeSection(s.type)) return 3;
    }
    // MIXED sections carry the dimension in their per-element type tags.
    bool hasMixed = false;
    for (const auto& s : sections) hasMixed |= s.type == CGNS_ENUMV(MIXED);
    if (hasMixed) {
        const auto full = readSections(f.fn, B, Z, /*connectivity=*/true);
        for (const auto& s : full) {
            if (s.type != CGNS_ENUMV(MIXED)) continue;
            std::size_t pos = 0;
            while (pos < s.conn.size()) {
                const auto et = static_cast<ElementType_t>(s.conn[pos++]);
                if (isVolumeSection(et)) return 3;
                int npe = 0;
                check(cg_npe(et, &npe), "cg_npe (MIXED)");
                if (npe <= 0 || pos + static_cast<std::size_t>(npe) > s.conn.size()) {
                    throw std::runtime_error("CGNSReader: malformed MIXED element stream");
                }
                pos += static_cast<std::size_t>(npe);
            }
        }
    }
    return 2;
}

template<std::size_t Dim>
typename CGNSReader<Dim>::Result CGNSReader<Dim>::read(const std::string& filename) {
    File f(filename);
    int B = 0, Z = 0;
    cgsize_t size[3] = {0, 0, 0};
    firstUnstructuredZone(f.fn, B, Z, size);
    const cgsize_t nvert = size[0];
    if (nvert <= 0) throw std::runtime_error("CGNSReader: zone has no vertices");

    // --- coordinates (first Dim arrays: X, Y [, Z]) ---
    int ncoords = 0;
    check(cg_ncoords(f.fn, B, Z, &ncoords), "cg_ncoords");
    if (ncoords < static_cast<int>(Dim)) {
        throw std::runtime_error("CGNSReader: zone has " + std::to_string(ncoords) +
                                 " coordinate arrays, need " + std::to_string(Dim));
    }
    std::vector<std::array<double, Dim>> vertices(static_cast<std::size_t>(nvert));
    if constexpr (Dim == 2) {
        // 2D cells with a third coordinate are a surface mesh in 3D space
        // (e.g. a a third-party mesher boundary export), not a CFD volume mesh. Reading
        // it as Mesh<2> would silently drop Z, so reject unless truly planar.
        if (ncoords >= 3) {
            DataType_t dt = CGNS_ENUMV(DataTypeNull);
            char cname[33];
            check(cg_coord_info(f.fn, B, Z, 3, &dt, cname), "cg_coord_info");
            const cgsize_t rmin[3] = {1, 1, 1};
            const cgsize_t rmax[3] = {nvert, 1, 1};
            std::vector<double> zbuf(static_cast<std::size_t>(nvert));
            check(cg_coord_read(f.fn, B, Z, cname, CGNS_ENUMV(RealDouble), rmin, rmax,
                                zbuf.data()), "cg_coord_read");
            double zmax = 0.0;
            for (double zv : zbuf) zmax = std::max(zmax, std::fabs(zv));
            if (zmax > 1e-9) {
                throw std::runtime_error(
                    "CGNSReader: this file is a surface mesh (2D cells in 3D "
                    "space with non-zero Z). CFD needs a volume mesh - export "
                    "the volume region, not the boundary surface.");
            }
        }
    }
    for (int c = 1; c <= static_cast<int>(Dim); ++c) {
        DataType_t dt = CGNS_ENUMV(DataTypeNull);
        char cname[33];
        check(cg_coord_info(f.fn, B, Z, c, &dt, cname), "cg_coord_info");
        const cgsize_t rmin[3] = {1, 1, 1};
        const cgsize_t rmax[3] = {nvert, 1, 1};
        std::vector<double> buf(static_cast<std::size_t>(nvert));
        check(cg_coord_read(f.fn, B, Z, cname, CGNS_ENUMV(RealDouble), rmin, rmax,
                            buf.data()), "cg_coord_read");
        for (cgsize_t i = 0; i < nvert; ++i) {
            vertices[static_cast<std::size_t>(i)][static_cast<std::size_t>(c - 1)] =
                buf[static_cast<std::size_t>(i)];
        }
    }

    // --- elements ---
    auto sections = readSections(f.fn, B, Z, /*connectivity=*/true);
    // Flat cell-node CSR (cellNodeOff[c]..cellNodeOff[c+1]) and the oriented
    // face-occurrence CSR the Mesh consumes directly via Mesh::fromFlat. The
    // old nested cells/cellFaces vectors made hundreds of thousands of small
    // heap allocations on polyhedral NFACE/NGON files.
    std::vector<std::uint32_t> cellNodeOff{0};
    std::vector<std::uint32_t> cellNodeVerts;
    FlatCellFaces cellFacesFlat;
    // Reused scratch for the fixed-element face loops (slot-mapped into the
    // cell node list); one buffer for the whole read instead of per-face
    // temporaries.
    std::vector<std::size_t> scratchLoop;
    // Boundary elements by global (1-based) element number, for ElementList BCs.
    std::unordered_map<cgsize_t, std::vector<std::size_t>> boundaryElems;
    // Boundary sections by their full vertex set, for Vertex PointList BCs.
    std::unordered_map<std::vector<std::size_t>, std::vector<cgsize_t>, VecHash>
        boundarySectionElems;
    auto recordBoundarySection = [&](std::vector<cgsize_t>& elems,
                                     std::vector<std::size_t>& verts) {
        if (elems.empty()) return;
        std::sort(verts.begin(), verts.end());
        verts.erase(std::unique(verts.begin(), verts.end()), verts.end());
        auto& dst = boundarySectionElems[std::move(verts)];
        dst.insert(dst.end(), elems.begin(), elems.end());
    };
    const bool hasPoly = std::any_of(sections.begin(), sections.end(), [](const Section& sec) {
        return sec.type == CGNS_ENUMV(NGON_n) || sec.type == CGNS_ENUMV(NFACE_n);
    });
    // The old nested cellFaces vector was populated for every 3D volume cell
    // and for 2D cells only inside a polyhedral file; plain 2D tri/quad meshes
    // let the Mesh infer cyclic edge loops. Mirror that: a default (un-started)
    // FlatCellFaces means "infer topology".
    const bool emitFaceLoops = (Dim == 3) || hasPoly;
    if (emitFaceLoops) cellFacesFlat.start();
    auto addCell = [&](const cgsize_t* p, const ElemInfo& info) {
        // Append this cell's nodes straight to the cell CSR; nodeBase maps the
        // cell-local topology slots to global vertex ids below.
        const auto nodeBase = cellNodeVerts.size();
        for (int k = 0; k < info.npe; ++k) {
            const cgsize_t v = p[k];
            if (v < 1 || v > nvert) {
                throw std::runtime_error("CGNSReader: element vertex out of range");
            }
            cellNodeVerts.push_back(static_cast<std::uint32_t>(v - 1));
        }
        cellNodeOff.push_back(static_cast<std::uint32_t>(cellNodeVerts.size()));
        if constexpr (Dim == 3) {
            // Explicit canonical face loops: Mesh infers only tet/hex, and
            // wedge/pyramid need their topology spelled out. Topology slots
            // index this cell's just-appended node range.
            const auto& localFaces = cell_topology::faces(info.vtkType);
            for (const auto& lf : localFaces) {
                scratchLoop.clear();
                for (int slot : lf)
                    scratchLoop.push_back(static_cast<std::size_t>(
                        cellNodeVerts[nodeBase + static_cast<std::size_t>(slot)]));
                cellFacesFlat.appendLoop(scratchLoop);
            }
            cellFacesFlat.finishCell();
        } else if (hasPoly) {
            // 2D mixed fixed+polyhedral: explicit cyclic edge loops over the
            // cell's just-appended node range.
            const auto npe = static_cast<std::size_t>(info.npe);
            for (std::size_t i = 0; i < npe; ++i) {
                scratchLoop.clear();
                scratchLoop.push_back(static_cast<std::size_t>(
                    cellNodeVerts[nodeBase + i]));
                scratchLoop.push_back(static_cast<std::size_t>(
                    cellNodeVerts[nodeBase + (i + 1) % npe]));
                cellFacesFlat.appendLoop(scratchLoop);
            }
            cellFacesFlat.finishCell();
        }
    };
    // Polyhedral pre-pass: concatenate all NGON sections into one flat
    // CSR (ngonConn/ngonOff, 0-based vertex ids) indexed by global
    // element id via ngonIdToIdx. Element-based BCs resolve through
    // this CSR at BC time; no per-face sorted-key map is kept (that
    // alone cost ~60 MB on a 358k-face export).
    std::vector<cgsize_t> ngonConn;
    std::vector<cgsize_t> ngonOff{0};
    // Global element ids are contiguous in CGNS sections; use a direct lookup
    // array when the id span is reasonable, else fall back to a hash.
    std::vector<std::size_t> ngonIdDirect;
    std::unordered_map<cgsize_t, std::size_t> ngonIdHash;
    bool ngonDirect = false;
    if (hasPoly) {
        cgsize_t maxGid = 0;
        for (const auto& sec : sections)
            if (sec.type == CGNS_ENUMV(NGON_n) && sec.end > maxGid) maxGid = sec.end;
        ngonDirect = maxGid > 0 && maxGid < 20000000;
        if (ngonDirect) ngonIdDirect.assign(static_cast<std::size_t>(maxGid) + 1, std::size_t(-1));
        for (const auto& sec : sections) {
            if (sec.type != CGNS_ENUMV(NGON_n)) continue;
            const std::size_t count = sec.polyOff.size() - 1;
            for (std::size_t ei = 0; ei < count; ++ei) {
                const cgsize_t b0 = sec.polyOff[ei], e0 = sec.polyOff[ei + 1];
                if (e0 - b0 < (Dim == 3 ? 3 : 2))
                    throw std::runtime_error("CGNSReader: degenerate polyhedral face");
                for (cgsize_t k = b0; k < e0; ++k) {
                    const cgsize_t v = sec.polyConn[static_cast<std::size_t>(k)];
                    if (v < 1 || v > nvert)
                        throw std::runtime_error("CGNSReader: polyhedral face vertex out of range");
                    ngonConn.push_back(v - 1);
                }
                const cgsize_t gid = sec.start + static_cast<cgsize_t>(ei);
                const std::size_t idx = ngonOff.size() - 1;
                if (ngonDirect && gid >= 0 && static_cast<std::size_t>(gid) < ngonIdDirect.size())
                    ngonIdDirect[static_cast<std::size_t>(gid)] = idx;
                else
                    ngonIdHash.emplace(gid, idx);
                ngonOff.push_back(static_cast<cgsize_t>(ngonConn.size()));
            }
        }
    }

    // NGON connectivity is now owned by ngonConn/ngonOff; the raw NGON
    // sections are no longer needed (2D NGON cells are the exception).
    if constexpr (Dim == 3) {
        for (auto& sec : sections) {
            if (sec.type != CGNS_ENUMV(NGON_n)) continue;
            std::vector<cgsize_t>().swap(sec.polyConn);
            std::vector<cgsize_t>().swap(sec.polyOff);
        }
    }

    for (const auto& sec : sections) {
        if (sec.type == CGNS_ENUMV(NGON_n)) {
            if constexpr (Dim == 2) {
                // Each NGON element is a polygonal cell; faces are its
                // cyclic consecutive node pairs.
                const std::size_t elemCount = sec.polyOff.size() - 1;
                for (std::size_t ei = 0; ei < elemCount; ++ei) {
                    const cgsize_t eb = sec.polyOff[ei], ee = sec.polyOff[ei + 1];
                    if (ee - eb < 3)
                        throw std::runtime_error("CGNSReader: degenerate 2D polyhedral cell");
                    const auto nodeBase = cellNodeVerts.size();
                    const auto ncorn = static_cast<std::size_t>(ee - eb);
                    for (cgsize_t k = eb; k < ee; ++k) {
                        const cgsize_t v = sec.polyConn[static_cast<std::size_t>(k)];
                        if (v < 1 || v > nvert)
                            throw std::runtime_error("CGNSReader: polyhedral vertex out of range");
                        cellNodeVerts.push_back(static_cast<std::uint32_t>(v - 1));
                    }
                    cellNodeOff.push_back(static_cast<std::uint32_t>(cellNodeVerts.size()));
                    // Faces are the cyclic consecutive node pairs of the polygon.
                    for (std::size_t i = 0; i < ncorn; ++i) {
                        scratchLoop.clear();
                        scratchLoop.push_back(static_cast<std::size_t>(
                            cellNodeVerts[nodeBase + i]));
                        scratchLoop.push_back(static_cast<std::size_t>(
                            cellNodeVerts[nodeBase + (i + 1) % ncorn]));
                        cellFacesFlat.appendLoop(scratchLoop);
                    }
                    cellFacesFlat.finishCell();
                }
            }
            // Dim==3: NGON sections define faces only (pre-pass above).
            continue;
        }
        if (sec.type == CGNS_ENUMV(NFACE_n)) {
            if constexpr (Dim != 3) {
                throw std::runtime_error("CGNSReader: NFACE_n polyhedral cells "
                                         "require a 3D zone");
            } else {
                const std::size_t cellCount = sec.polyOff.size() - 1;
                // Stamped membership set so per-cell vertex union is O(V)
                // rather than an O(k^2) std::find over the growing list.
                std::vector<std::uint32_t> vertSeen(
                    static_cast<std::size_t>(nvert), 0);
                std::uint32_t vertStamp = 0;
                for (std::size_t ci = 0; ci < cellCount; ++ci) {
                    const cgsize_t cb = sec.polyOff[ci], ce = sec.polyOff[ci + 1];
                    if (ce - cb < 4)
                        throw std::runtime_error("CGNSReader: degenerate polyhedral cell (<4 faces)");
                    ++vertStamp;
                    for (cgsize_t k = cb; k < ce; ++k) {
                        const cgsize_t ref = sec.polyConn[static_cast<std::size_t>(k)];
                        if (ref == 0)
                            throw std::runtime_error("CGNSReader: zero face reference in NFACE_n");
                        const cgsize_t gid = ref < 0 ? -ref : ref;
                        std::size_t fi2 = std::size_t(-1);
                        if (ngonDirect && gid >= 0
                            && static_cast<std::size_t>(gid) < ngonIdDirect.size())
                            fi2 = ngonIdDirect[static_cast<std::size_t>(gid)];
                        else {
                            const auto it = ngonIdHash.find(gid);
                            if (it != ngonIdHash.end()) fi2 = it->second;
                        }
                        if (fi2 == std::size_t(-1))
                            throw std::runtime_error("CGNSReader: NFACE_n references unknown NGON face");
                        const auto lb = ngonConn.begin()
                            + static_cast<std::ptrdiff_t>(ngonOff[fi2]);
                        const auto le = ngonConn.begin()
                            + static_cast<std::ptrdiff_t>(ngonOff[fi2 + 1]);
                        // Walk the NGON face in the orientation the cell
                        // reference implies (a negative ref reverses it) and
                        // append straight to the occurrence CSR. The same
                        // oriented walk feeds the stamped cell-node union,
                        // preserving the old reversed-loop encounter order.
                        if (ref < 0) {
                            for (auto it = le; it != lb;) {
                                --it;
                                const std::size_t v = static_cast<std::size_t>(*it);
                                cellFacesFlat.verts.push_back(
                                    static_cast<std::uint32_t>(v));
                                if (v < vertSeen.size() && vertSeen[v] != vertStamp) {
                                    vertSeen[v] = vertStamp;
                                    cellNodeVerts.push_back(
                                        static_cast<std::uint32_t>(v));
                                }
                            }
                        } else {
                            for (auto it = lb; it != le; ++it) {
                                const std::size_t v = static_cast<std::size_t>(*it);
                                cellFacesFlat.verts.push_back(
                                    static_cast<std::uint32_t>(v));
                                if (v < vertSeen.size() && vertSeen[v] != vertStamp) {
                                    vertSeen[v] = vertStamp;
                                    cellNodeVerts.push_back(
                                        static_cast<std::uint32_t>(v));
                                }
                            }
                        }
                        cellFacesFlat.loopOff.push_back(
                            static_cast<std::uint32_t>(cellFacesFlat.verts.size()));
                    }
                    cellNodeOff.push_back(
                        static_cast<std::uint32_t>(cellNodeVerts.size()));
                    cellFacesFlat.finishCell();
                }
            }
            continue;
        }
        if (sec.type == CGNS_ENUMV(MIXED)) {
            // Flat stream: [ElementType, node ids...] per element. Element
            // numbers continue the section's start..end range in order.
            std::size_t pos = 0;
            cgsize_t elemNo = sec.start;
            std::vector<cgsize_t> sectionElems;
            std::vector<std::size_t> sectionVerts;
            while (pos < sec.conn.size()) {
                const auto et = static_cast<ElementType_t>(sec.conn[pos++]);
                int npe = 0;
                check(cg_npe(et, &npe), "cg_npe (MIXED)");
                if (npe <= 0 || pos + static_cast<std::size_t>(npe) > sec.conn.size()) {
                    throw std::runtime_error("CGNSReader: malformed MIXED element stream");
                }
                const cgsize_t* p = sec.conn.data() + pos;
                pos += static_cast<std::size_t>(npe);
                const ElemInfo info = classify(et, static_cast<int>(Dim));
                if (info.role == ElemRole::BoundaryFace) {
                    auto key = sortedKey(p, info.npe);
                    boundaryElems.emplace(elemNo, key);
                    sectionElems.push_back(elemNo);
                    sectionVerts.insert(sectionVerts.end(), key.begin(), key.end());
                } else if (info.role == ElemRole::Volume) {
                    addCell(p, info);
                }
                ++elemNo;
            }
            recordBoundarySection(sectionElems, sectionVerts);
            continue;
        }
        const ElemInfo info = classify(sec.type, static_cast<int>(Dim));
        if (info.role == ElemRole::Ignore) continue;
        const cgsize_t count = sec.end - sec.start + 1;
        if (count <= 0) continue;
        if (sec.conn.size() != static_cast<std::size_t>(count) * info.npe) {
            throw std::runtime_error("CGNSReader: element section size mismatch");
        }
        std::vector<cgsize_t> sectionElems;
        std::vector<std::size_t> sectionVerts;
        for (cgsize_t e = 0; e < count; ++e) {
            const cgsize_t* p = sec.conn.data() + static_cast<std::size_t>(e) * info.npe;
            if (info.role == ElemRole::BoundaryFace) {
                auto key = sortedKey(p, info.npe);
                boundaryElems.emplace(sec.start + e, key);
                sectionElems.push_back(sec.start + e);
                sectionVerts.insert(sectionVerts.end(), key.begin(), key.end());
                continue;
            }
            addCell(p, info);
        }
        recordBoundarySection(sectionElems, sectionVerts);
    }
    // Section connectivity is dead weight from here on (the flat cell/face
    // CSRs own the topology; BC resolution uses the NGON CSR + boundaryElems):
    // release it before Mesh construction peaks.
    sections.clear();
    sections.shrink_to_fit();
    if (cellNodeOff.size() <= 1) {
        throw std::runtime_error("CGNSReader: no volume elements found in '" + filename + "'");
    }

    Mesh<Dim> mesh = Mesh<Dim>::fromFlat(
        std::move(vertices), std::move(cellNodeOff),
        std::move(cellNodeVerts), std::move(cellFacesFlat));
    // Imported meshes use the canonical face table; the per-cell loop copy
    // would double the face connectivity for the lifetime of the mesh.
    mesh.releaseFaceLoopStorage();

    // --- boundary conditions: match BC point sets to boundary faces ---
    std::unordered_map<std::vector<std::size_t>, std::size_t, VecHash> faceByKey;
    for (std::size_t fc = 0; fc < mesh.nFaces(); ++fc) {
        if (mesh.neighbor(fc) != std::size_t(-1)) continue;
        const auto& fv = mesh.faceVertices(fc);
        std::vector<std::size_t> key(fv.begin(), fv.end());
        std::sort(key.begin(), key.end());
        faceByKey.emplace(std::move(key), fc);
    }

    std::map<std::string, std::vector<std::size_t>> groups;
    int nbocos = 0;
    check(cg_nbocos(f.fn, B, Z, &nbocos), "cg_nbocos");
    for (int bc = 1; bc <= nbocos; ++bc) {
        char bname[33];
        BCType_t btype = CGNS_ENUMV(BCTypeNull);
        PointSetType_t pst = CGNS_ENUMV(PointSetTypeNull);
        cgsize_t npnts = 0, nlsz = 0;
        int nidx = 0, ndset = 0;
        DataType_t ndt = CGNS_ENUMV(DataTypeNull);
        check(cg_boco_info(f.fn, B, Z, bc, bname, &btype, &pst, &npnts,
                           &nidx, &nlsz, &ndt, &ndset), "cg_boco_info");
        if (npnts <= 0) continue;
        std::vector<cgsize_t> pnts(static_cast<std::size_t>(npnts));
        check(cg_boco_read(f.fn, B, Z, bc, pnts.data(), nullptr), "cg_boco_read");
        const std::string group = bname[0] ? std::string(bname)
                                           : "BC_" + std::to_string(bc);
        auto& faces = groups[group];

        // Resolve an element id to its sorted vertex key: NGON elements
        // via the flat CSR (no per-face map kept), fixed/MIXED boundary
        // sections via boundaryElems.
        auto elemKey = [&](cgsize_t idx, std::vector<std::size_t>& key) -> bool {
            std::size_t fi2 = std::size_t(-1);
            if (ngonDirect && idx >= 0
                && static_cast<std::size_t>(idx) < ngonIdDirect.size())
                fi2 = ngonIdDirect[static_cast<std::size_t>(idx)];
            else {
                const auto git = ngonIdHash.find(idx);
                if (git != ngonIdHash.end()) fi2 = git->second;
            }
            if (fi2 != std::size_t(-1)) {
                key.assign(ngonConn.begin() + static_cast<std::ptrdiff_t>(ngonOff[fi2]),
                           ngonConn.begin() + static_cast<std::ptrdiff_t>(ngonOff[fi2 + 1]));
                std::sort(key.begin(), key.end());
                key.erase(std::unique(key.begin(), key.end()), key.end());
                return true;
            }
            const auto it = boundaryElems.find(idx);
            if (it == boundaryElems.end()) return false;
            key = it->second;
            return true;
        };
        auto matchKey = [&](const std::vector<std::size_t>& key) {
            auto it = faceByKey.find(key);
            if (it == faceByKey.end()) {
                throw std::runtime_error("CGNSReader: BC '" + group +
                                         "' references a vertex set that is not a "
                                         "boundary face of the mesh");
            }
            faces.push_back(it->second);
        };

        // CGNS 4.x stores element-based BCs as PointList + GridLocation
        // FaceCenter/EdgeCenter (only legacy ADF2 keeps ElementList), so the
        // grid location decides whether the list holds vertices or elements.
        GridLocation_t loc = CGNS_ENUMV(Vertex);
        if (cg_boco_gridlocation_read(f.fn, B, Z, bc, &loc) != CG_OK) {
            loc = CGNS_ENUMV(Vertex); // absent node: vertex semantics
        }
        const bool elementBased =
            pst == CGNS_ENUMV(ElementList) ||
            ((pst == CGNS_ENUMV(PointList) || pst == CGNS_ENUMV(PointRange)) &&
             (loc == CGNS_ENUMV(FaceCenter) || loc == CGNS_ENUMV(EdgeCenter)));

        if (pst == CGNS_ENUMV(PointRange)) {
            // A contiguous index range [start, end] — valid on unstructured
            // zones too; a third-party mesher exports boundary-element ranges this way.
            if (npnts != 2 || pnts[0] < 1 || pnts[1] < pnts[0]) {
                throw std::runtime_error("CGNSReader: BC '" + group +
                                         "' has a malformed PointRange");
            }
            const cgsize_t rstart = pnts[0], rend = pnts[1];
            if (elementBased) {
                for (cgsize_t idx = rstart; idx <= rend; ++idx) {
                    std::vector<std::size_t> ekey;
                    if (!elemKey(idx, ekey)) {
                        throw std::runtime_error("CGNSReader: BC '" + group +
                                                 "' references unknown boundary element " +
                                                 std::to_string(idx));
                    }
                    matchKey(ekey);
                }
            } else {
                // Vertex range: every boundary face whose vertices all lie
                // in the range. Keys are sorted, so front/back bound the set.
                for (const auto& [key, fc] : faceByKey) {
                    if (key.front() + 1 >= rstart && key.back() + 1 <= rend) {
                        faces.push_back(fc);
                    }
                }
            }
        } else if (elementBased) {
            for (cgsize_t idx : pnts) {
                std::vector<std::size_t> ekey;
                if (!elemKey(idx, ekey)) {
                    throw std::runtime_error("CGNSReader: BC '" + group +
                                             "' references unknown boundary element " +
                                             std::to_string(idx));
                }
                matchKey(ekey);
            }
        } else if (pst == CGNS_ENUMV(PointList)) {
            bool handled = false;
            if (loc == CGNS_ENUMV(Vertex)) {
                std::vector<std::size_t> bcVerts;
                bcVerts.reserve(static_cast<std::size_t>(npnts));
                for (cgsize_t id : pnts) {
                    if (id < 1 || id > nvert) {
                        throw std::runtime_error("CGNSReader: BC '" + group +
                                                 "' references vertex out of range");
                    }
                    bcVerts.push_back(static_cast<std::size_t>(id - 1));
                }
                std::sort(bcVerts.begin(), bcVerts.end());
                bcVerts.erase(std::unique(bcVerts.begin(), bcVerts.end()), bcVerts.end());
                auto sit = boundarySectionElems.find(bcVerts);
                if (sit != boundarySectionElems.end()) {
                    // shortcut: a vertex list matching a whole boundary section selects
                    // that section; partial sections need element-based BCs.
                    for (cgsize_t idx : sit->second) {
                        std::vector<std::size_t> ekey;
                        if (!elemKey(idx, ekey)) {
                            throw std::runtime_error("CGNSReader: BC '" + group +
                                                     "' references unknown boundary element " +
                                                     std::to_string(idx));
                        }
                        matchKey(ekey);
                    }
                    handled = true;
                }
            }
            if (!handled) {
                // One or more faces concatenated: try tri then quad chunks in 3D,
                // edges in 2D. CGNS does not record the face size in the BC node.
                std::array<int, 2> sizes = Dim == 3 ? std::array<int, 2>{3, 4}
                                                    : std::array<int, 2>{2, 0};
                cgsize_t pos = 0;
                while (pos < npnts) {
                    bool matched = false;
                    for (int k : sizes) {
                        if (k == 0 || pos + k > npnts) continue;
                        auto key = sortedKey(pnts.data() + pos, static_cast<std::size_t>(k));
                        if (faceByKey.count(key)) {
                            matchKey(key);
                            pos += k;
                            matched = true;
                            break;
                        }
                    }
                    if (!matched) {
                        throw std::runtime_error("CGNSReader: BC '" + group +
                                                 "' point list does not match any "
                                                 "boundary face at offset " +
                                                 std::to_string(pos));
                    }
                }
            }
        } else {
            throw std::runtime_error("CGNSReader: BC '" + group +
                                     "' uses an unsupported point set type");
        }
        std::sort(faces.begin(), faces.end());
        faces.erase(std::unique(faces.begin(), faces.end()), faces.end());
    }
    mesh.setBoundaryGroups(groups);
    return {std::move(mesh), std::move(groups)};
}

template class CGNSReader<2>;
template class CGNSReader<3>;

} // namespace fvm
