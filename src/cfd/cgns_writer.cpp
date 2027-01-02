#include "cfd/cgns_writer.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <random>
#include <utility>
#include <vector>

#ifdef SCIRENDER_HAVE_CGNS

#include "cgnslib.h"

namespace cfd {
namespace {

struct CgnsFile {
    int fn = 0;
    ~CgnsFile() {
        if (fn != 0) cg_close(fn);
    }
};

bool check(int rc, const char* what, std::string& error) {
    if (rc == CG_OK) return true;
    error = std::string("CGNS write failed at ") + what;
    return false;
}

} // namespace

bool writeCgnsMeshFile(const std::string& path, const fvm::Mesh<3>& mesh,
                       std::string& error) {
    error.clear();
    try {
    CgnsFile file;
    int B = 0, Z = 0, C = 0, S = 0, BC = 0;
    if (!check(cg_open(path.c_str(), CG_MODE_WRITE, &file.fn), "cg_open", error))
        return false;
    if (!check(cg_base_write(file.fn, "GeneratedMesh", 3, 3, &B), "cg_base_write", error))
        return false;
    const cgsize_t zoneSize[3] = {static_cast<cgsize_t>(mesh.vertices().size()),
                                  static_cast<cgsize_t>(mesh.nCells()), 0};
    if (!check(cg_zone_write(file.fn, B, "Generated", zoneSize,
                             CGNS_ENUMV(Unstructured), &Z),
              "cg_zone_write", error))
        return false;

    std::vector<double> xs(mesh.vertices().size()), ys(xs.size()), zs(xs.size());
    for (std::size_t i = 0; i < mesh.vertices().size(); ++i) {
        xs[i] = mesh.vertices()[i][0];
        ys[i] = mesh.vertices()[i][1];
        zs[i] = mesh.vertices()[i][2];
    }
    if (!check(cg_coord_write(file.fn, B, Z, CGNS_ENUMV(RealDouble), "CoordinateX",
                              xs.data(), &C),
              "cg_coord_write X", error))
        return false;
    if (!check(cg_coord_write(file.fn, B, Z, CGNS_ENUMV(RealDouble), "CoordinateY",
                              ys.data(), &C),
              "cg_coord_write Y", error))
        return false;
    if (!check(cg_coord_write(file.fn, B, Z, CGNS_ENUMV(RealDouble), "CoordinateZ",
                              zs.data(), &C),
              "cg_coord_write Z", error))
        return false;

    // NGON section: every mesh face once, in face-index order.
    // The stored loop is the owner cell's loop, oriented outward by the
    // Mesh builder (topological orientation propagation + volume sign);
    // the SIDS signs below rely on exactly that. Re-deriving orientation
    // here from faceNormal_ reintroduces coin flips on warped faces
    // (faceNormal_'s own centre-delta test is near-degenerate there),
    // which produced directed-edge violations - and downstream readers'
    // "non-manifold triangulation" warning - on polyhedral exports.
    std::vector<cgsize_t> ngon;
    std::vector<cgsize_t> ngonOff;
    ngonOff.reserve(mesh.nFaces() + 1);
    ngonOff.push_back(0);
    for (std::size_t f = 0; f < mesh.nFaces(); ++f) {
        const auto& loop = mesh.faceVertices(f);
        for (std::size_t v : loop) ngon.push_back(static_cast<cgsize_t>(v + 1));
        ngonOff.push_back(static_cast<cgsize_t>(ngon.size()));
    }
    if (!check(cg_poly_section_write(file.fn, B, Z, "Faces", CGNS_ENUMV(NGON_n), 1,
                                     static_cast<cgsize_t>(mesh.nFaces()), 0, ngon.data(),
                                     ngonOff.data(), &S),
              "cg_poly_section_write NGON", error))
        return false;

    // NFACE section: per cell, signed face ids (SIDS: positive when the
    // stored loop is outward for the referencing cell). Element ids continue
    // the zone's global numbering after the NGON faces.
    std::vector<cgsize_t> nface;
    std::vector<cgsize_t> nfaceOff;
    nfaceOff.reserve(mesh.nCells() + 1);
    nfaceOff.push_back(0);
    for (std::size_t cell = 0; cell < mesh.nCells(); ++cell) {
        for (std::size_t f : mesh.cellFaces(cell)) {
            // Stored loop is outward for the owner cell (see above):
            // positive id for the owner, negative (reversed) otherwise.
            const bool outward = (mesh.owner(f) == cell);
            const auto id = static_cast<cgsize_t>(f + 1);
            nface.push_back(outward ? id : -id);
        }
        nfaceOff.push_back(static_cast<cgsize_t>(nface.size()));
    }
    if (!check(cg_poly_section_write(file.fn, B, Z, "Cells", CGNS_ENUMV(NFACE_n),
                                     static_cast<cgsize_t>(mesh.nFaces()) + 1,
                                     static_cast<cgsize_t>(mesh.nFaces() + mesh.nCells()), 0,
                                     nface.data(), nfaceOff.data(), &S),
              "cg_poly_section_write NFACE", error))
        return false;

    // One BC per boundary group, element-based over NGON face ids.
    for (const auto& [name, faces] : mesh.boundaryGroups()) {
        if (faces.empty()) continue;
        std::vector<cgsize_t> ids;
        ids.reserve(faces.size());
        for (std::size_t f : faces) ids.push_back(static_cast<cgsize_t>(f + 1));
        if (!check(cg_boco_write(file.fn, B, Z, name.c_str(),
                                 CGNS_ENUMV(BCTypeUserDefined), CGNS_ENUMV(PointList),
                                 static_cast<cgsize_t>(ids.size()), ids.data(), &BC),
                  "cg_boco_write", error))
            return false;
        if (!check(cg_boco_gridlocation_write(file.fn, B, Z, BC,
                                              CGNS_ENUMV(FaceCenter)),
                  "cg_boco_gridlocation_write", error))
            return false;
    }

    const int closeRc = cg_close(file.fn);
    file.fn = 0; // never close twice, even when cg_close itself failed
    if (!check(closeRc, "cg_close", error)) return false;
    return true;
    } catch (const std::exception& ex) {
        error = std::string("CGNS write failed: ") + ex.what();
        return false;
    } catch (...) {
        error = "CGNS write failed: unknown error";
        return false;
    }
}

std::string serializeGeneratedMesh3(const fvm::Mesh<3>& mesh, std::string& error) {
    error.clear();
    try {
        // Per-process-unique temp name (random seed + counter): two app
        // instances must never share a predictable path.
        static std::atomic<unsigned long long> counter{0};
        static const unsigned long long seed = [] {
            std::random_device rd;
            return (static_cast<unsigned long long>(rd()) << 32)
                   | static_cast<unsigned long long>(rd());
        }();
        const auto n = counter.fetch_add(1);
        char name[96];
        std::snprintf(name, sizeof(name), "scirender_generated_%llx_%llu.cgns",
                      seed + n * 0x9e3779b97f4a7c15ULL, n);
        const auto path = std::filesystem::temp_directory_path() / name;
        if (!writeCgnsMeshFile(path.string(), mesh, error)) return {};

        std::string bytes;
        {
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in) {
                error = "CGNS write failed: cannot read back temporary file";
            } else {
                const auto size = in.tellg();
                if (size < 0) {
                    error = "CGNS write failed: cannot size temporary file";
                } else {
                    in.seekg(0);
                    bytes.resize(static_cast<std::size_t>(size));
                    if (size > 0) in.read(bytes.data(), size);
                    if (!in) {
                        error = "CGNS write failed: short read on temporary file";
                        bytes.clear();
                    }
                }
            }
        } // stream closed before removal (required on Windows)
        std::error_code ec;
        std::filesystem::remove(path, ec);
        return bytes;
    } catch (const std::exception& ex) {
        error = std::string("CGNS write failed: ") + ex.what();
        return {};
    } catch (...) {
        error = "CGNS write failed: unknown error";
        return {};
    }
}

} // namespace cfd

#else // SCIRENDER_HAVE_CGNS

namespace cfd {
namespace {

const char* kNoCgnsError =
    "CGNS support is not built in. Build the vendored stack "
    "(python tools/build_cgns_deps.py) and reconfigure with a "
    "vendored preset (or -DCMAKE_PREFIX_PATH pointing at its "
    "install prefix).";

} // namespace

bool writeCgnsMeshFile(const std::string&, const fvm::Mesh<3>&, std::string& error) {
    error = kNoCgnsError;
    return false;
}

std::string serializeGeneratedMesh3(const fvm::Mesh<3>&, std::string& error) {
    error = kNoCgnsError;
    return {};
}

} // namespace cfd

#endif // SCIRENDER_HAVE_CGNS
