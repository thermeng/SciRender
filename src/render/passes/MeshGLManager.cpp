#include "render/passes/MeshGLManager.h"
#include "render/foundation/render_config.h"
#include "io/mesh_loader.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include <algorithm>
#include <string>
namespace {
GLuint compileCompute(const char* src, const char* label, std::string& errOut);
GLuint linkCompute(GLuint s, const char* label, std::string& errOut);
// Frustum-cull helper: returns true if the AABB is (at least partially) inside.
bool aabbInFrustum(const glm::mat4& vp, const BoundingVolume& b) {
    // Degenerate bounds (point/empty mesh): never cull, stay safe.
    if ((b.maxX - b.minX) < 1e-9 && (b.maxY - b.minY) < 1e-9 && (b.maxZ - b.minZ) < 1e-9)
        return true;
    auto row = [&](int r) { return glm::vec4(vp[0][r], vp[1][r], vp[2][r], vp[3][r]); };
    glm::vec4 planes[6];
    planes[0] = row(3) + row(0); // left
    planes[1] = row(3) - row(0); // right
    planes[2] = row(3) + row(1); // bottom
    planes[3] = row(3) - row(1); // top
    planes[4] = row(3) + row(2); // near
    planes[5] = row(3) - row(2); // far
    for (int i = 0; i < 6; ++i) {
        glm::vec3 n(planes[i]);
        float px = n.x >= 0.f ? (float)b.maxX : (float)b.minX;
        float py = n.y >= 0.f ? (float)b.maxY : (float)b.minY;
        float pz = n.z >= 0.f ? (float)b.maxZ : (float)b.minZ;
        if (glm::dot(n, glm::vec3(px, py, pz)) + planes[i].w < 0.f)
            return false;
    }
    return true;
}
} // namespace



namespace {
// Format gate for LOD (decimation). We now allow the regular volumetric grid
// // dataset types AND surface datasets. Surface meshes (STL) and triangulated
    // surface datasets (UNSTRUCTURED_GRID, POLYDATA) are eligible for LOD, but they
// are additionally screened by surfaceDecimationSafe() before a decimated mesh
// is actually built, so disconnected/overlapping shells are never clustered.
bool datasetSupportsDecimation(const RenderMesh& in) {
    const std::string& t = in.datasetType;
    return t == "STRUCTURED_GRID" ||
           t == "STRUCTURED_POINTS" ||
           t == "RECTILINEAR_GRID" ||
           t == "STL" ||
           t == "UNSTRUCTURED_GRID" ||
           t == "POLYDATA";
}

// Env-gated scalar-pipeline diagnostics (SCIRENDER_DEBUG_SCALARS=1): traces
// buffer sizes at build/upload so index-space mismatches between a scalar
// payload and the geometry it is bound to become visible in stderr.
bool dbgScalars() {
    static const bool on = std::getenv("SCIRENDER_DEBUG_SCALARS") != nullptr;
    return on;
}

// ── Shared vertex-clustering grid ────────────────────────────────────────────
// ONE grid definition for all three clustering sites: CPU decimate(), CPU
// decimateScalars(), and the GPU lod.comp dispatch. Cells divide EACH AXIS's
// extent evenly. (The old CPU grid divided by the 3D diagonal instead, which
// produced anisotropic clusters that neither matched the GPU pass nor each
// other's intent.) The GPU shader implements the same math in float32; the
// provenance guard in updateScalars() keeps geometry and scalars paired even
// where float32 vs float64 rounding disagrees at cell boundaries.
constexpr int kLodMaxCellsPerAxis = 128;

int lodCellsPerAxisFor(size_t nv) {
    int c = static_cast<int>(std::round(
        std::pow(static_cast<double>(nv), 1.0 / 3.0) * RenderConfig::defaults().lodDecimateRatio));
    return std::max(2, std::min(c, kLodMaxCellsPerAxis));
}

inline int lodCellIndex(double v, double vMin, double extent, int n) {
    if (!(extent > 1e-12)) return 0;                // flat axis
    const double t = (v - vMin) / extent * static_cast<double>(n);
    int i = static_cast<int>(std::floor(t));
    if (i < 0) i = 0; else if (i >= n) i = n - 1;   // boundary vertices join the edge cell
    return i;
}



// Vertex-clustering decimation averages every vertex inside a coarse spatial
// cell into a single point. For a mesh with multiple disconnected shells that
// fall into the same cell, this transiently merges unrelated parts into
// "spurious new surfaces" while the camera moves. This cheap one-time
// topological test decides whether clustering is safe for a given surface mesh:
//  - a single connected component is always safe;
//  - multiple components are safe only if none are within one cell of each other
//    (so clustering cannot merge them);
//  - meshes with more than kMaxComponents components are treated as unsafe to
//    bound the O(components^2) overlap test (these are exactly the risky ones).
bool surfaceDecimationSafe(const RenderMesh& in) {
    const size_t nv = in.vertices.size() / 3;
    const size_t nt = in.indices.size() / 3;
    if (nv < 3 || nt < 1) return false;

    // Union-find over vertex indices, with per-component tight bounding boxes.
    struct UF {
        std::vector<int> parent;
        int find(int x) {
            while (parent[x] != x) { parent[x] = parent[parent[x]]; x = parent[x]; }
            return x;
        }
        void unite(int a, int b) {
            int ra = find(a), rb = find(b);
            if (ra != rb) parent[ra] = rb;
        }
    };
    UF uf;
    uf.parent.resize(nv);
    for (size_t i = 0; i < nv; ++i) uf.parent[i] = static_cast<int>(i);

    // vertex -> triangle CSR so we can flood triangles that share a vertex.
    std::vector<int> triHead(nv, -1), triNext(nt * 3);
    for (size_t t = 0; t < nt; ++t) {
        for (int k = 0; k < 3; ++k) {
            unsigned int v = in.indices[t * 3 + k];
            if (v >= nv) return false; // malformed; be conservative
            triNext[t * 3 + k] = triHead[v];
            triHead[v] = static_cast<int>(t * 3 + k);
        }
    }

    // Flood-fill connected triangles (sharing a vertex) into components, and
    // accumulate a per-component bounding box over the triangle vertices.
    // Allow up to 512 components (O(n^2) overlap test) — large assemblies with
    // many disconnected parts still get LOD if components are well-separated.
    const int kMaxComponents = 512;
    struct Comp {
        float minX, minY, minZ, maxX, maxY, maxZ;
    };
    std::vector<Comp> comps;
    std::vector<int> triComp(nt, -1);
    std::vector<int> stack;

    for (size_t s = 0; s < nt; ++s) {
        if (triComp[s] != -1) continue;
        const int root = uf.find(in.indices[s * 3]);
        comps.push_back({1e30f, 1e30f, 1e30f, -1e30f, -1e30f, -1e30f});
        Comp& c = comps.back();
        stack.clear();
        stack.push_back(static_cast<int>(s));
        triComp[s] = static_cast<int>(comps.size() - 1);
        while (!stack.empty()) {
            const int t = stack.back(); stack.pop_back();
            for (int k = 0; k < 3; ++k) {
                unsigned int v = in.indices[t * 3 + k];
                const float x = in.vertices[3 * v + 0];
                const float y = in.vertices[3 * v + 1];
                const float z = in.vertices[3 * v + 2];
                if (x < c.minX) c.minX = x; if (x > c.maxX) c.maxX = x;
                if (y < c.minY) c.minY = y; if (y > c.maxY) c.maxY = y;
                if (z < c.minZ) c.minZ = z; if (z > c.maxZ) c.maxZ = z;
                // push unvisited triangles adjacent through this vertex
                for (int e = triHead[v]; e != -1; e = triNext[e]) {
                    const int nt2 = e / 3;
                    if (triComp[nt2] == -1) {
                        triComp[nt2] = static_cast<int>(comps.size() - 1);
                        stack.push_back(nt2);
                    }
                }
            }
        }
        // Ensure the whole vertex-connected set is one union-find group so the
        // component we just flooded is internally consistent.
        (void)root;
    }

    if (comps.size() <= 1) return true;
    if (static_cast<int>(comps.size()) > kMaxComponents) return false;

    // Compute the clustering cell size the same way decimate() will.
    const double dx = in.bounds.maxX - in.bounds.minX;
    const double dy = in.bounds.maxY - in.bounds.minY;
    const double dz = in.bounds.maxZ - in.bounds.minZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (diag < 1e-9) return false;
    int cellsPerAxis = static_cast<int>(std::round(std::pow((double)nv, 1.0 / 3.0) * RenderConfig::defaults().lodDecimateRatio));
    cellsPerAxis = std::max(2, std::min(cellsPerAxis, kLodMaxCellsPerAxis));
    const double cell = diag / cellsPerAxis;

    // Any pair of components whose boxes come within `cell` on all three axes
    // could share a cluster cell => clustering could merge unrelated shells.
    for (size_t a = 0; a + 1 < comps.size(); ++a) {
        for (size_t b = a + 1; b < comps.size(); ++b) {
            const Comp& ca = comps[a];
            const Comp& cb = comps[b];
            const bool closeX = (ca.maxX - cb.minX) < cell && (cb.maxX - ca.minX) < cell;
            const bool closeY = (ca.maxY - cb.minY) < cell && (cb.maxY - ca.minY) < cell;
            const bool closeZ = (ca.maxZ - cb.minZ) < cell && (cb.maxZ - ca.minZ) < cell;
            if (closeX && closeY && closeZ) return false;
        }
    }
    return true;
}
} // namespace

void MeshGLManager::buildMeshGL(const RenderMesh& renderMesh, std::vector<Mesh>& out) {
    Mesh mesh;
    mesh.indexCount = static_cast<int>(renderMesh.indices.size());
    mesh.vertexCount = static_cast<int>(renderMesh.vertices.size() / 3);
    mesh.bounds = renderMesh.bounds;

    glCreateVertexArrays(1, mesh.vao.ptr());
    glCreateBuffers(1, mesh.vbo.ptr());
    glCreateBuffers(1, mesh.nbo.ptr());
    glCreateBuffers(1, mesh.ebo.ptr());

    glEnableVertexArrayAttrib(mesh.vao, 0);
    glVertexArrayAttribFormat(mesh.vao, 0, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(mesh.vao, 0, 0);
    glNamedBufferData(mesh.vbo, renderMesh.vertices.size() * sizeof(float), renderMesh.vertices.data(), GL_STATIC_DRAW);
    glVertexArrayVertexBuffer(mesh.vao, 0, mesh.vbo, 0, 3 * sizeof(float));

    glEnableVertexArrayAttrib(mesh.vao, 1);
    glVertexArrayAttribFormat(mesh.vao, 1, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(mesh.vao, 1, 1);

    const size_t vertCount = renderMesh.vertices.size() / 3;
    if (renderMesh.normals.size() == renderMesh.vertices.size() && !renderMesh.normals.empty()) {
        glNamedBufferData(mesh.nbo, renderMesh.normals.size() * sizeof(float), renderMesh.normals.data(), GL_STATIC_DRAW);
    } else {
        std::vector<float> fallback(vertCount * 3, 0.0f);
        for (size_t i = 0; i < vertCount; ++i) fallback[i * 3 + 2] = 1.0f;
        glNamedBufferData(mesh.nbo, fallback.size() * sizeof(float), fallback.data(), GL_STATIC_DRAW);
    }
    glVertexArrayVertexBuffer(mesh.vao, 1, mesh.nbo, 0, 3 * sizeof(float));

    if (!renderMesh.scalars.empty()) {
        glCreateBuffers(1, mesh.sbo.ptr());
        glEnableVertexArrayAttrib(mesh.vao, 2);
        glVertexArrayAttribFormat(mesh.vao, 2, 1, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(mesh.vao, 2, 2);
        glVertexArrayVertexBuffer(mesh.vao, 2, mesh.sbo, 0, sizeof(float));
        glNamedBufferData(mesh.sbo, renderMesh.scalars.size() * sizeof(float), renderMesh.scalars.data(), GL_STATIC_DRAW);
    } else {
        mesh.sbo.reset();
    }

    glNamedBufferData(mesh.ebo, renderMesh.indices.size() * sizeof(unsigned int), renderMesh.indices.data(), GL_STATIC_DRAW);
    glVertexArrayElementBuffer(mesh.vao, mesh.ebo);

    if (dbgScalars()) {
        fprintf(stderr, "[scalar-debug] buildMeshGL: verts=%zu scalars=%zu indices=%zu lut=%zu\n",
                vertCount, renderMesh.scalars.size(), renderMesh.indices.size(),
                renderMesh.vertexSourceIndex.size());
    }

    // Cell-edge VAO: shares the same VBO/NBO/SBO vertex bindings as the main
    // VAO but uses a separate EBO with deduplicated cell-boundary edges for
    // GL_LINES rendering (wireframe). Indices remain valid
    // after computeNormals() because it only appends duplicate vertices.
    if (!renderMesh.cellEdgeIndices.empty()) {
        mesh.edgeCount = static_cast<int>(renderMesh.cellEdgeIndices.size());
        glCreateVertexArrays(1, mesh.edgeVao.ptr());
        glCreateBuffers(1, mesh.edgeEbo.ptr());

        // Replicate the vertex attribute layout (pos at binding 0, normal at 1).
        glEnableVertexArrayAttrib(mesh.edgeVao, 0);
        glVertexArrayAttribFormat(mesh.edgeVao, 0, 3, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(mesh.edgeVao, 0, 0);
        glVertexArrayVertexBuffer(mesh.edgeVao, 0, mesh.vbo, 0, 3 * sizeof(float));

        glEnableVertexArrayAttrib(mesh.edgeVao, 1);
        glVertexArrayAttribFormat(mesh.edgeVao, 1, 3, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(mesh.edgeVao, 1, 1);
        glVertexArrayVertexBuffer(mesh.edgeVao, 1, mesh.nbo, 0, 3 * sizeof(float));

        // Optional scalar attribute (binding 2) if present.
        if (mesh.sbo.has()) {
            glEnableVertexArrayAttrib(mesh.edgeVao, 2);
            glVertexArrayAttribFormat(mesh.edgeVao, 2, 1, GL_FLOAT, GL_FALSE, 0);
            glVertexArrayAttribBinding(mesh.edgeVao, 2, 2);
            glVertexArrayVertexBuffer(mesh.edgeVao, 2, mesh.sbo, 0, sizeof(float));
        }

        glNamedBufferData(mesh.edgeEbo, mesh.edgeCount * sizeof(unsigned int),
                          renderMesh.cellEdgeIndices.data(), GL_STATIC_DRAW);
        glVertexArrayElementBuffer(mesh.edgeVao, mesh.edgeEbo);
    }

    out.push_back(std::move(mesh));
}

void MeshGLManager::buildVolumeMeshGL(const RenderMesh::VolumeFaces& vf, Mesh& out) {
    out.indexCount = static_cast<int>(vf.indices.size());
    out.vertexCount = static_cast<int>(vf.vertices.size() / 3);
    glCreateVertexArrays(1, out.vao.ptr());
    glCreateBuffers(1, out.vbo.ptr());
    glCreateBuffers(1, out.nbo.ptr());
    glCreateBuffers(1, out.ebo.ptr());

    glEnableVertexArrayAttrib(out.vao, 0);
    glVertexArrayAttribFormat(out.vao, 0, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(out.vao, 0, 0);
    glNamedBufferData(out.vbo, static_cast<GLsizeiptr>(vf.vertices.size() * sizeof(float)),
                      vf.vertices.data(), GL_STATIC_DRAW);
    glVertexArrayVertexBuffer(out.vao, 0, out.vbo, 0, 3 * sizeof(float));

    glEnableVertexArrayAttrib(out.vao, 1);
    glVertexArrayAttribFormat(out.vao, 1, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(out.vao, 1, 1);
    glNamedBufferData(out.nbo, static_cast<GLsizeiptr>(vf.normals.size() * sizeof(float)),
                      vf.normals.data(), GL_STATIC_DRAW);
    glVertexArrayVertexBuffer(out.vao, 1, out.nbo, 0, 3 * sizeof(float));

    glNamedBufferData(out.ebo, static_cast<GLsizeiptr>(vf.indices.size() * sizeof(uint32_t)),
                      vf.indices.data(), GL_STATIC_DRAW);
    glVertexArrayElementBuffer(out.vao, out.ebo);

    if (!vf.edgeIndices.empty()) {
        out.edgeCount = static_cast<int>(vf.edgeIndices.size());
        glCreateVertexArrays(1, out.edgeVao.ptr());
        glCreateBuffers(1, out.edgeEbo.ptr());
        glEnableVertexArrayAttrib(out.edgeVao, 0);
        glVertexArrayAttribFormat(out.edgeVao, 0, 3, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(out.edgeVao, 0, 0);
        glVertexArrayVertexBuffer(out.edgeVao, 0, out.vbo, 0, 3 * sizeof(float));
        glEnableVertexArrayAttrib(out.edgeVao, 1);
        glVertexArrayAttribFormat(out.edgeVao, 1, 3, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(out.edgeVao, 1, 1);
        glVertexArrayVertexBuffer(out.edgeVao, 1, out.nbo, 0, 3 * sizeof(float));
        glNamedBufferData(out.edgeEbo, static_cast<GLsizeiptr>(vf.edgeIndices.size() * sizeof(uint32_t)),
                          vf.edgeIndices.data(), GL_STATIC_DRAW);
        glVertexArrayElementBuffer(out.edgeVao, out.edgeEbo);
    }
}

RenderMesh MeshGLManager::decimate(const RenderMesh& in) {
    RenderMesh out;
    const size_t nv = in.vertices.size() / 3;
    // Small meshes gain nothing from LOD and risk degeneracy — skip them.
    if (nv < RenderConfig::defaults().lodMinVertices || in.indices.size() < 3) return out;

    const double minX = in.bounds.minX, minY = in.bounds.minY, minZ = in.bounds.minZ;
    const double dx = in.bounds.maxX - minX, dy = in.bounds.maxY - minY, dz = in.bounds.maxZ - minZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (diag < 1e-9) return out;

    // Cells per axis chosen so the cluster count is a coarse fraction of the
    // vertices (~half the "one cell per vertex" resolution => ~1/8th vertices).
    const int cellsPerAxis = lodCellsPerAxisFor(nv);

    auto keyFor = [&](size_t i) -> uint64_t {
        const int ci = lodCellIndex(in.vertices[3 * i + 0], minX, dx, cellsPerAxis);
        const int cj = lodCellIndex(in.vertices[3 * i + 1], minY, dy, cellsPerAxis);
        const int ck = lodCellIndex(in.vertices[3 * i + 2], minZ, dz, cellsPerAxis);
        return static_cast<uint64_t>(ci)
             | (static_cast<uint64_t>(cj) << 20)
             | (static_cast<uint64_t>(ck) << 40);
    };

    std::unordered_map<uint64_t, int> cellToNew;
    cellToNew.reserve(static_cast<size_t>(nv) + 1); // one cluster per vertex worst-case; avoid rehashing
    std::vector<int> remap(nv, -1);
    std::vector<double> sx, sy, sz, nx, ny, nz, sc, cnt;
    const bool hasS = !in.scalars.empty();
    const bool hasN = !in.normals.empty();

    for (size_t i = 0; i < nv; ++i) {
        const uint64_t k = keyFor(i);
        auto it = cellToNew.find(k);
        int newIdx;
        if (it == cellToNew.end()) {
            newIdx = static_cast<int>(cellToNew.size());
            cellToNew[k] = newIdx;
            sx.push_back(0.0); sy.push_back(0.0); sz.push_back(0.0);
            nx.push_back(0.0); ny.push_back(0.0); nz.push_back(0.0);
            sc.push_back(0.0); cnt.push_back(0.0);
        } else {
            newIdx = it->second;
        }
        remap[i] = newIdx;
        sx[newIdx] += in.vertices[3 * i + 0];
        sy[newIdx] += in.vertices[3 * i + 1];
        sz[newIdx] += in.vertices[3 * i + 2];
        if (hasN) {
            nx[newIdx] += in.normals[3 * i + 0];
            ny[newIdx] += in.normals[3 * i + 1];
            nz[newIdx] += in.normals[3 * i + 2];
        }
        if (hasS) sc[newIdx] += in.scalars[i];
        cnt[newIdx] += 1.0;
    }

    const int newCount = static_cast<int>(cellToNew.size());
    out.vertices.resize(static_cast<size_t>(newCount) * 3);
    out.normals.resize(static_cast<size_t>(newCount) * 3);
    if (hasS) out.scalars.resize(newCount);

    for (int i = 0; i < newCount; ++i) {
        const double inv = 1.0 / cnt[i];
        out.vertices[3 * i + 0] = static_cast<float>(sx[i] * inv);
        out.vertices[3 * i + 1] = static_cast<float>(sy[i] * inv);
        out.vertices[3 * i + 2] = static_cast<float>(sz[i] * inv);
        double nl = std::sqrt(nx[i] * nx[i] + ny[i] * ny[i] + nz[i] * nz[i]);
        if (nl > 1e-12) { nl = 1.0 / nl; } else { nl = 0.0; }
        out.normals[3 * i + 0] = static_cast<float>(nx[i] * nl);
        out.normals[3 * i + 1] = static_cast<float>(ny[i] * nl);
        out.normals[3 * i + 2] = static_cast<float>(nz[i] * nl);
        if (hasS) out.scalars[i] = static_cast<float>(sc[i] * inv);
    }

    // Remap triangles, dropping any that collapsed into a single cell.
    out.indices.reserve(in.indices.size());
    for (size_t t = 0; t + 2 < in.indices.size(); t += 3) {
        const int a = remap[in.indices[t]];
        const int b = remap[in.indices[t + 1]];
        const int c = remap[in.indices[t + 2]];
        if (a == b || b == c || a == c) continue;
        out.indices.push_back(a);
        out.indices.push_back(b);
        out.indices.push_back(c);
    }

    out.bounds = in.bounds; // vertices stay within the same box
    return out;
}

void MeshGLManager::upload(std::shared_ptr<const RenderMesh> renderMesh) {
    std::vector<Mesh> newFull, newDec;
    if (!renderMesh) return;

    // Cache the full-resolution source so a later scalar-only field switch can
    // re-derive the decimated LOD scalars without re-uploading geometry.
    // Stored as the shared_ptr (NO copy) — the single heavy CPU payload.
    fullSource_ = std::move(renderMesh);
    hasFullSource_ = true;

    // Full-resolution mesh.
    buildMeshGL(*fullSource_, newFull);

    // LOD: a coarsely decimated mesh, used only while the camera is moving.
    // Eligible surface/STL meshes are additionally screened by
    // surfaceDecimationSafe() so disconnected/overlapping shells are never
    // clustered into spurious surfaces during camera motion.
    if (datasetSupportsDecimation(*fullSource_) && surfaceDecimationSafe(*fullSource_)) {
        RenderMesh decimated = decimate(*fullSource_);
        bool lodWorthwhile = !decimated.indices.empty() &&
                             decimated.indices.size() < fullSource_->indices.size() / 2;
        if (lodWorthwhile) buildMeshGL(decimated, newDec);
    }

    // WIPE OUT OLD OPENGL HANDS BEFORE GENERATING NEW ONES
    // Guarded by the mutex so it cannot race with clear() on the UI thread.
    {
        std::lock_guard<std::mutex> lock(mutex_);
        meshes_.clear();
        decimatedMeshes_.clear();

        meshes_ = std::move(newFull);
        decimatedMeshes_ = std::move(newDec);
        hasDecimated_ = !decimatedMeshes_.empty();
        decimatedFromGpu_ = false;   // CPU-built by decimate() above
        volumeMesh_ = Mesh{};
        volumeGeometryAttempted_ = false;
        volumeCellABo_.reset();
        volumeCellBBo_.reset();
        volumeBoundsSsbo_.reset();
        clipIndexBuffer_.reset();
        clipIndirectBuffer_.reset();
        clipCullValid = false;
    }

    meshChanged = true;
}

void MeshGLManager::ensureVolumeGeometry() {
    if (!fullSource_ || volumeGeometryAttempted_) return;
    volumeGeometryAttempted_ = true;

    auto vfPtr = fullSource_->getOrBuildVolumeFaces();
    if (!vfPtr) return;
    const auto& vf = *vfPtr;

    Mesh newVolume;
    GlBuffer newCellA, newCellB, newBounds;
    buildVolumeMeshGL(vf, newVolume);
    glCreateBuffers(1, newCellA.ptr());
    glNamedBufferData(newCellA, static_cast<GLsizeiptr>(vf.cellA.size() * sizeof(uint32_t)),
                      vf.cellA.data(), GL_STATIC_DRAW);
    glEnableVertexArrayAttrib(newVolume.vao, 3);
    glVertexArrayAttribIFormat(newVolume.vao, 3, 1, GL_UNSIGNED_INT, 0);
    glVertexArrayAttribBinding(newVolume.vao, 3, 3);
    glVertexArrayVertexBuffer(newVolume.vao, 3, newCellA, 0, sizeof(uint32_t));

    glCreateBuffers(1, newCellB.ptr());
    glNamedBufferData(newCellB, static_cast<GLsizeiptr>(vf.cellB.size() * sizeof(uint32_t)),
                      vf.cellB.data(), GL_STATIC_DRAW);
    glEnableVertexArrayAttrib(newVolume.vao, 4);
    glVertexArrayAttribIFormat(newVolume.vao, 4, 1, GL_UNSIGNED_INT, 0);
    glVertexArrayAttribBinding(newVolume.vao, 4, 4);
    glVertexArrayVertexBuffer(newVolume.vao, 4, newCellB, 0, sizeof(uint32_t));

    if (newVolume.edgeVao.has() && newVolume.edgeCount > 0) {
        glEnableVertexArrayAttrib(newVolume.edgeVao, 3);
        glVertexArrayAttribIFormat(newVolume.edgeVao, 3, 1, GL_UNSIGNED_INT, 0);
        glVertexArrayAttribBinding(newVolume.edgeVao, 3, 3);
        glVertexArrayVertexBuffer(newVolume.edgeVao, 3, newCellA, 0, sizeof(uint32_t));

        glEnableVertexArrayAttrib(newVolume.edgeVao, 4);
        glVertexArrayAttribIFormat(newVolume.edgeVao, 4, 1, GL_UNSIGNED_INT, 0);
        glVertexArrayAttribBinding(newVolume.edgeVao, 4, 4);
        glVertexArrayVertexBuffer(newVolume.edgeVao, 4, newCellB, 0, sizeof(uint32_t));
    }

    glCreateBuffers(1, newBounds.ptr());
    glNamedBufferData(newBounds, static_cast<GLsizeiptr>(vf.cellBounds.size() * sizeof(float)),
                      vf.cellBounds.data(), GL_STATIC_DRAW);

    GlBuffer newClipIndices, newClipIndirect;
    glCreateBuffers(1, newClipIndices.ptr());
    glNamedBufferData(newClipIndices,
                      static_cast<GLsizeiptr>(std::max<std::size_t>(3, vf.indices.size()) * sizeof(uint32_t)),
                      nullptr, GL_DYNAMIC_DRAW);
    glCreateBuffers(1, newClipIndirect.ptr());
    glNamedBufferData(newClipIndirect, 5 * sizeof(uint32_t), nullptr, GL_DYNAMIC_DRAW);

    std::lock_guard<std::mutex> lock(mutex_);
    volumeMesh_ = std::move(newVolume);
    volumeCellABo_ = std::move(newCellA);
    volumeCellBBo_ = std::move(newCellB);
    volumeBoundsSsbo_ = std::move(newBounds);
    clipIndexBuffer_ = std::move(newClipIndices);
    clipIndirectBuffer_ = std::move(newClipIndirect);
    // The GPU buffers now own the display geometry; don't keep the expanded
    // CPU VolumeFaces around after clip/volume geometry is built.
    fullSource_->volumeFaces.reset();
    fullSource_->volumeFacesBuilder = nullptr;
}

void MeshGLManager::setClipCullShaderSource(const std::string& src) {
    clipCullSource_ = src;
    clipCullCompileTried = false;
}

bool MeshGLManager::drawCrinkleVolume(const glm::vec4& clipY, const glm::vec4& clipEn,
                                       const glm::vec4& invert) const {
    if (!volumeMesh_.vao.has() || !volumeMesh_.ebo.has() || !volumeMesh_.indexCount) return false;
    if (!clipCullProgram.has() && !clipCullCompileTried) {
        clipCullCompileTried = true;
        if (clipCullSource_.empty()) return false;
        std::string err;
        const GLuint s = compileCompute(clipCullSource_.c_str(), "clip_cull", err);
        clipCullProgram.reset(s ? linkCompute(s, "clip_cull", err) : 0);
        if (!clipCullProgram.has()) return false;
        clipCullClipYLoc = glGetUniformLocation(clipCullProgram, "uClipY");
        clipCullClipEnLoc = glGetUniformLocation(clipCullProgram, "uClipEn");
        clipCullInvertLoc = glGetUniformLocation(clipCullProgram, "uInvert");
        clipCullTriCountLoc = glGetUniformLocation(clipCullProgram, "uTriCount");
    }
    if (!clipCullProgram.has()) return false;
    if (!clipIndexBuffer_.has() || !clipIndirectBuffer_.has()) return false;

    const bool sameClip = clipCullValid
        && clipCullLastY == clipY && clipCullLastEn == clipEn && clipCullLastInvert == invert;
    if (!sameClip) {
        const uint32_t triCount32 = static_cast<uint32_t>(volumeMesh_.indexCount / 3);
        const uint32_t cmd[5] = {0u, 1u, 0u, 0u, 0u};
        glNamedBufferSubData(clipIndirectBuffer_, 0, sizeof(cmd), cmd);

        GLint prevProgram = 0;
        glGetIntegerv(GL_CURRENT_PROGRAM, &prevProgram);
        glUseProgram(clipCullProgram);
        if (clipCullClipYLoc != -1) glUniform4fv(clipCullClipYLoc, 1, &clipY[0]);
        if (clipCullClipEnLoc != -1) glUniform4fv(clipCullClipEnLoc, 1, &clipEn[0]);
        if (clipCullInvertLoc != -1) glUniform4fv(clipCullInvertLoc, 1, &invert[0]);
        if (clipCullTriCountLoc != -1) glUniform1ui(clipCullTriCountLoc, triCount32);

        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, volumeBoundsSsbo_.get());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, volumeMesh_.ebo.get());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, volumeCellABo_.get());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, volumeCellBBo_.get());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, clipIndexBuffer_.get());
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, clipIndirectBuffer_.get());
        glDispatchCompute((triCount32 + 63u) / 64u, 1u, 1u);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_COMMAND_BARRIER_BIT |
                        GL_ELEMENT_ARRAY_BARRIER_BIT);

        glUseProgram(static_cast<GLuint>(prevProgram));
        clipCullLastY = clipY;
        clipCullLastEn = clipEn;
        clipCullLastInvert = invert;
        clipCullValid = true;
    }
    glBindVertexArray(volumeMesh_.vao.get());
    glVertexArrayElementBuffer(volumeMesh_.vao.get(), clipIndexBuffer_.get());
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, clipIndirectBuffer_.get());
    glDrawElementsIndirect(GL_TRIANGLES, GL_UNSIGNED_INT, nullptr);
    glVertexArrayElementBuffer(volumeMesh_.vao.get(), volumeMesh_.ebo.get());
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, 0);
    glBindVertexArray(0);
    return true;
}

void MeshGLManager::uploadIsosurface(std::shared_ptr<const RenderMesh> isoMesh) {
    if (!isoMesh) {
        std::lock_guard<std::mutex> lock(mutex_);
        isosurfaceMeshes_.clear();
        isosurfaceDecimatedMeshes_.clear();
        hasIsoDecimated_ = false;
        return;
    }
    std::vector<Mesh> newFull, newDec;

    // The isosurface is an ordinary triangle mesh (vertices/indices/normals/
    // per-vertex isovalue scalars), so buildMeshGL() sets up VAO/VBO/NBO/EBO/SBO
    // exactly like a surface mesh -- no vector/streamline/volume rebuild needed.
    buildMeshGL(*isoMesh, newFull);

    // LOD on the isosurface: eligible surface meshes, screened for safe
    // decimation, are cluster-decimated while the camera moves (reuses decimate()).
    if (datasetSupportsDecimation(*isoMesh) && surfaceDecimationSafe(*isoMesh)) {
        RenderMesh decimated = decimate(*isoMesh);
        bool lodWorthwhile = !decimated.indices.empty() &&
                             decimated.indices.size() < isoMesh->indices.size() / 2;
        if (lodWorthwhile) buildMeshGL(decimated, newDec);
    }

    {
        std::lock_guard<std::mutex> lock(mutex_);
        isosurfaceMeshes_.clear();
        isosurfaceDecimatedMeshes_.clear();

        isosurfaceMeshes_ = std::move(newFull);
        isosurfaceDecimatedMeshes_ = std::move(newDec);
        hasIsoDecimated_ = !isosurfaceDecimatedMeshes_.empty();
    }
}

void MeshGLManager::clear() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        meshes_.clear();
        meshes_.shrink_to_fit();
        decimatedMeshes_.clear();
        decimatedMeshes_.shrink_to_fit();
        hasDecimated_ = false;
        hasFullSource_ = false;
        fullSource_.reset();

        isosurfaceMeshes_.clear();
        isosurfaceMeshes_.shrink_to_fit();
        isosurfaceDecimatedMeshes_.clear();
        isosurfaceDecimatedMeshes_.shrink_to_fit();
        hasIsoDecimated_ = false;

        volumeMesh_ = Mesh{};
        volumeCellABo_.reset();
        volumeCellBBo_.reset();
        volumeBoundsSsbo_.reset();

        for (auto& m : sectionMeshes_) m = Mesh{};
    }
}

void MeshGLManager::snapshotVolumeDrawList(std::vector<std::pair<GLuint, int>>& out,
                                           std::vector<std::pair<GLuint, int>>& edgeOut,
                                           GLuint& boundsBuffer) const {
    std::lock_guard<std::mutex> lock(mutex_);
    boundsBuffer = volumeBoundsSsbo_.get();
    if (volumeMesh_.indexCount > 0) out.push_back({volumeMesh_.vao.get(), volumeMesh_.indexCount});
    if (volumeMesh_.edgeCount > 0)
        edgeOut.push_back({volumeMesh_.edgeVao.get(), volumeMesh_.edgeCount});
}

void MeshGLManager::uploadSections(
    const std::vector<std::shared_ptr<const RenderMesh>>& meshes) {
    std::vector<Mesh> built(meshes.size());   // one slot per section, index-aligned
    for (std::size_t axis = 0; axis < meshes.size(); ++axis) {
        if (!meshes[axis]) continue;
        std::vector<Mesh> tmp;
        buildMeshGL(*meshes[axis], tmp);
        if (!tmp.empty()) built[axis] = std::move(tmp.front());
    }
    std::lock_guard<std::mutex> lock(mutex_);
    sectionMeshes_ = std::move(built);   // the old handles die with `built`
}

void MeshGLManager::snapshotSectionDrawList(std::vector<std::pair<GLuint, int>>& out,
                                            std::vector<int>& outVerts,
                                            const glm::mat4* viewProj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    out.resize(sectionMeshes_.size());
    outVerts.resize(sectionMeshes_.size());
    for (std::size_t axis = 0; axis < sectionMeshes_.size(); ++axis) {
        const Mesh& m = sectionMeshes_[axis];
        bool culled = (viewProj && m.vao.has() && !aabbInFrustum(*viewProj, m.bounds));
        out[axis] = (m.vao.has() && !culled) ? std::pair<GLuint, int>{m.vao.get(), m.indexCount}
                                : std::pair<GLuint, int>{0, 0};
        outVerts[axis] = (m.vao.has() && !culled) ? m.vertexCount : 0;
    }
}

bool MeshGLManager::hasSectionMeshes() const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& m : sectionMeshes_)
        if (m.vao.has()) return true;
    return false;
}

std::vector<float> MeshGLManager::decimateScalars(
    const std::vector<float>& fullScalars) const {
    if (!hasFullSource_ || !hasDecimated_ || decimatedMeshes_.empty())
        return {};
    const RenderMesh& in = *fullSource_;
    const size_t nv = in.vertices.size() / 3;
    // The LOD mesh exists only when the geometry was decimated; the decimated
    // vertex count is carried by the (single) decimated Mesh's index setup.
    // Reuse the exact clustering from decimate() to average the full scalars
    // into the same coarse vertices.
    const double minX = in.bounds.minX, minY = in.bounds.minY, minZ = in.bounds.minZ;
    const double dx = in.bounds.maxX - minX, dy = in.bounds.maxY - minY, dz = in.bounds.maxZ - minZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (diag < 1e-9) return {};
    const int cellsPerAxis = lodCellsPerAxisFor(nv);

    auto keyFor = [&](size_t i) -> uint64_t {
        const int ci = lodCellIndex(in.vertices[3 * i + 0], minX, dx, cellsPerAxis);
        const int cj = lodCellIndex(in.vertices[3 * i + 1], minY, dy, cellsPerAxis);
        const int ck = lodCellIndex(in.vertices[3 * i + 2], minZ, dz, cellsPerAxis);
        return static_cast<uint64_t>(ci)
             | (static_cast<uint64_t>(cj) << 20)
             | (static_cast<uint64_t>(ck) << 40);
    };

    std::unordered_map<uint64_t, int> cellToNew;
    cellToNew.reserve(nv + 1);
    std::vector<int> remap(nv, -1);
    std::vector<double> sc, cnt;

    for (size_t i = 0; i < nv; ++i) {
        const uint64_t k = keyFor(i);
        auto it = cellToNew.find(k);
        int newIdx;
        if (it == cellToNew.end()) {
            newIdx = static_cast<int>(cellToNew.size());
            cellToNew[k] = newIdx;
            sc.push_back(0.0); cnt.push_back(0.0);
        } else {
            newIdx = it->second;
        }
        remap[i] = newIdx;
        if (i < fullScalars.size() && std::isfinite(fullScalars[i])) {
            sc[newIdx] += static_cast<double>(fullScalars[i]);
        }
        cnt[newIdx] += 1.0;
    }

    const int newCount = static_cast<int>(cellToNew.size());
    std::vector<float> out(static_cast<size_t>(newCount));
    for (int i = 0; i < newCount; ++i) {
        const double inv = cnt[i] > 0.0 ? 1.0 / cnt[i] : 0.0;
        out[i] = static_cast<float>(sc[i] * inv);
    }
    return out;
}

void MeshGLManager::updateScalars(std::shared_ptr<const std::vector<float>> scalars) {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<float>* src = scalars.get();
    const bool hasData = src && !src->empty();

    // A payload may arrive in the PRE-split (per-node) index space — e.g. a
    // field read straight from attributes->pointScalars before any sharp-edge
    // duplication — while meshes_ carry the post-split vertices created by
    // computeNormals(). Gather it through vertexSourceIndex so the SBO always
    // matches the vertex count/order of the geometry it is bound to.
    std::vector<float> expanded;
    const std::vector<float>* full = src;
    if (hasData && fullSource_) {
        const size_t vertCount = fullSource_->vertices.size() / 3;
        const auto& lut = fullSource_->vertexSourceIndex;
        if (src->size() != vertCount && lut.size() == vertCount) {
            bool lutOk = true;
            for (size_t i = 0; i < vertCount; ++i) {
                if (lut[i] >= src->size()) { lutOk = false; break; }
            }
            if (lutOk) {
                expanded.resize(vertCount);
                for (size_t i = 0; i < vertCount; ++i) {
                    expanded[i] = (*src)[lut[i]];
                }
                full = &expanded;
            } else if (!warnedScalarSpaceMismatch_) {
                warnedScalarSpaceMismatch_ = true;
                fprintf(stderr, "MeshGLManager: scalar payload matches neither vertex count "
                                "nor source-node count; uploading as-is.\n");
            }
        }
    }

    if (dbgScalars()) {
        const size_t vertCount = fullSource_ ? fullSource_->vertices.size() / 3 : 0;
        fprintf(stderr, "[scalar-debug] updateScalars: payload=%zu verts=%zu lut=%zu uploaded=%zu\n",
                hasData ? src->size() : 0, vertCount,
                fullSource_ ? fullSource_->vertexSourceIndex.size() : 0,
                hasData ? full->size() : 0);
    }

    // If the LOD mesh in place was built by the GPU compute pass, its vertex
    // order/count cannot be reproduced by the CPU clusterer — uploading
    // CPU-clustered scalars onto it would pair geometry with the wrong scalar
    // per vertex (garbage colors while the LOD mesh is shown). Rebuild it on
    // the CPU once so both come from the same builder; the next camera-motion
    // burst re-dispatches the GPU path.
    if (hasData && decimatedFromGpu_ && hasFullSource_ && !decimatedMeshes_.empty()) {
        RenderMesh cpuDecimated = decimate(*fullSource_);
        if (!cpuDecimated.indices.empty()) {
            std::vector<Mesh> tmp;
            buildMeshGL(cpuDecimated, tmp);
            if (!tmp.empty()) {
                // mutex_ is already held here — use the unlocked variant
                // (replaceDecimatedMesh would self-deadlock).
                replaceDecimatedMeshLocked(0, std::move(tmp.front()));
                decimatedFromGpu_ = false;
                if (dbgScalars()) {
                    fprintf(stderr, "[scalar-debug] updateScalars: rebuilt GPU LOD mesh on CPU (verts=%zu)\n",
                            cpuDecimated.vertices.size() / 3);
                }
            }
        }
    }

    // Decimated LOD scalars are derived by clustering, not a 1:1 copy. This is
    // the only unavoidable intermediate allocation (pre-existing behavior);
    // the GUI/render thread no longer copies the full-resolution payload.
    if (dbgScalars()) fprintf(stderr, "[scalar-debug] updateScalars: clustering decScalars...\n");
    std::vector<float> decScalars = hasData ? decimateScalars(*full) : std::vector<float>{};


    auto reupload = [&](std::vector<Mesh>& meshes, const std::vector<float>& data) {
        for (auto& m : meshes) {
            if (!data.empty()) {
                if (!m.sbo.has()) {
                    glCreateBuffers(1, m.sbo.ptr());
                    glEnableVertexArrayAttrib(m.vao, 2);
                    glVertexArrayAttribFormat(m.vao, 2, 1, GL_FLOAT, GL_FALSE, 0);
                    glVertexArrayAttribBinding(m.vao, 2, 2);
                    glVertexArrayVertexBuffer(m.vao, 2, m.sbo, 0, sizeof(float));
                }
                const size_t bytes = data.size() * sizeof(float);
                // Direct upload: the PBO map->memcpy->unmap->copy path it
                // replaced was an allocation + GPU copy on top of the upload.
                glNamedBufferData(m.sbo, bytes, data.data(), GL_STREAM_DRAW);
            } else if (m.sbo.has()) {
                m.sbo.reset();
            }
        }
    };
    if (dbgScalars()) fprintf(stderr, "[scalar-debug] updateScalars: reuploading meshes_...\n");
    reupload(meshes_, hasData ? *full : std::vector<float>{});
    reupload(decimatedMeshes_, decScalars);
    if (dbgScalars()) fprintf(stderr, "[scalar-debug] updateScalars: done\n");
}

void MeshGLManager::snapshotIsosurfaceDrawList(std::vector<std::pair<GLuint, int>>& out,
                                               bool useLod, bool cameraMoving,
                                               std::vector<int>& outVerts,
                                               const glm::mat4* viewProj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<Mesh>& src =
        (useLod && cameraMoving && hasIsoDecimated_)
            ? isosurfaceDecimatedMeshes_ : isosurfaceMeshes_;
    out.reserve(src.size());
    outVerts.reserve(src.size());
    for (const auto& m : src) {
        if (viewProj && !aabbInFrustum(*viewProj, m.bounds)) continue;
        out.push_back({m.vao.get(), m.indexCount});
        outVerts.push_back(m.vertexCount);
    }
}

void MeshGLManager::snapshotDrawList(std::vector<std::pair<GLuint, int>>& out,
                                       bool useLod, bool cameraMoving,
                                       std::vector<int>& outVerts,
                                       std::vector<std::pair<GLuint, int>>* outEdges,
                                       const glm::mat4* viewProj) const {
    std::lock_guard<std::mutex> lock(mutex_);
    const std::vector<Mesh>& src =
        (useLod && cameraMoving && hasDecimated_) ? decimatedMeshes_ : meshes_;
    out.reserve(src.size());
    outVerts.reserve(src.size());
    if (outEdges) outEdges->reserve(meshes_.size());
    for (const auto& m : src) {
        if (viewProj && !aabbInFrustum(*viewProj, m.bounds)) continue;
        out.push_back({m.vao.get(), m.indexCount});
        outVerts.push_back(m.vertexCount);
// Edges are only on full-resolution meshes (decimated LOD meshes skip
           // edge rendering, since a coarse proxy's cell boundaries do not
           // correspond to the real ones). When
        // using LOD, outEdges stays empty so the renderer falls back to
        // triangle-edge wireframe for the LOD mesh.
        if (outEdges && m.edgeCount > 0) {
            outEdges->push_back({m.edgeVao.get(), m.edgeCount});
        }
    }
}

namespace {
GLuint compileCompute(const char* src, const char* label, std::string& errOut) {
    GLuint s = glCreateShader(GL_COMPUTE_SHADER);
    glShaderSource(s, 1, &src, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetShaderInfoLog(s, 512, nullptr, log);
        errOut += std::string("[LOD] ") + label + " compile error: " + log + "\n";
        glDeleteShader(s);
        return 0;
    }
    return s;
}

GLuint linkCompute(GLuint s, const char* label, std::string& errOut) {
    GLuint p = glCreateProgram();
    glAttachShader(p, s);
    glLinkProgram(p);
    GLint ok = 0;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char log[512];
        glGetProgramInfoLog(p, 512, nullptr, log);
        errOut += std::string("[LOD] ") + label + " link error: " + log + "\n";
        glDeleteProgram(p);
        return 0;
    }
    glDeleteShader(s);
    return p;
}
}

void MeshGLManager::initLodCompute(const std::string& accumSrc, const std::string& outputSrc, const std::string& trisSrc) {
    if (lodProgramAccum.has()) return;

    lastLodError_.clear();

    GLuint sAccum = compileCompute(accumSrc.c_str(), "accum", lastLodError_);
    GLuint sOutput = compileCompute(outputSrc.c_str(), "output", lastLodError_);
    GLuint sTris = compileCompute(trisSrc.c_str(), "tris", lastLodError_);

    lodProgramAccum.reset(sAccum ? linkCompute(sAccum, "accum", lastLodError_) : 0);
    lodProgramOutput.reset(sOutput ? linkCompute(sOutput, "output", lastLodError_) : 0);
    lodProgramTris.reset(sTris ? linkCompute(sTris, "tris", lastLodError_) : 0);

    if (!lodProgramAccum.has() || !lodProgramOutput.has() || !lodProgramTris.has()) {
        cleanupLodCompute();
        return;
    }

    glCreateBuffers(1, lodCellSsbo.ptr());
    glCreateBuffers(1, lodRemapSsbo.ptr());
    glCreateBuffers(1, lodCounterSsbo.ptr());
    glCreateBuffers(1, lodParamsUbo.ptr());
    lodGpuDecimationReady = true;
}

void MeshGLManager::cleanupLodCompute() {
    lodProgramAccum.reset();
    lodProgramOutput.reset();
    lodProgramTris.reset();
    lodCellSsbo.reset();
    lodRemapSsbo.reset();
    lodCounterSsbo.reset();
    lodParamsUbo.reset();
    lodGpuDecimationReady = false;
    lodCellsPerAxis = 0;
}

void MeshGLManager::setComputeShaderSources(const std::string& accumSrc, const std::string& outputSrc, const std::string& trisSrc) {
    lodAccumSrc_ = accumSrc;
    lodOutputSrc_ = outputSrc;
    lodTrisSrc_ = trisSrc;
    // Force re-initialization on next dispatch if sources changed
    cleanupLodCompute();
}

bool MeshGLManager::dispatchLodCompute(const RenderMesh& mesh, Mesh& outDecimated) {
    if (!lodGpuDecimationReady) initLodCompute(lodAccumSrc_, lodOutputSrc_, lodTrisSrc_);
    if (!lodProgramAccum.has() || !lodProgramOutput.has() || !lodProgramTris.has()) {
        if (lastLodError_.empty()) lastLodError_ = "[LOD] compute programs not ready";
        return false;
    }

    // The persistent LOD buffers stay bound to SSBO slots 8-11 from the
    // previous dispatch. Resizing them with glNamedBufferData while bound to an
    // indexed binding point generates GL_INVALID_OPERATION, so unbind first.
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, 0);

    const size_t nv = mesh.vertices.size() / 3;
    if (nv < 3 || mesh.indices.empty()) {
        lastLodError_ = "[LOD] source mesh too small or has no triangles (nv="
            + std::to_string(nv) + ", indices=" + std::to_string(mesh.indices.size()) + ")";
        return false;
    }

    const double dx = mesh.bounds.maxX - mesh.bounds.minX;
    const double dy = mesh.bounds.maxY - mesh.bounds.minY;
    const double dz = mesh.bounds.maxZ - mesh.bounds.minZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (diag < 1e-9) {
        lastLodError_ = "[LOD] degenerate bounds (diag=" + std::to_string(diag) + ")";
        return false;
    }

    // Same grid formula as the CPU decimator (see lodCellsPerAxisFor) so both
    // builders agree on cluster resolution.
    int cellsPerAxis = lodCellsPerAxisFor(nv);
    // Guard against excessively large cell grids that would allocate massive SSBOs.
    if (cellsPerAxis > kLodMaxCellsPerAxis) {
        cellsPerAxis = kLodMaxCellsPerAxis;
    }
    const int totalCells = cellsPerAxis * cellsPerAxis * cellsPerAxis;
    lodCellsPerAxis = cellsPerAxis;

    struct Params {
        glm::ivec4 cellsPerAxis;
        glm::vec4 boundsMin;
        glm::vec4 boundsMax;
        int vertexCount;
        int triangleCount;
        int hasNormals;
        int hasScalars;
    };
    Params params;
    params.cellsPerAxis = glm::ivec4(cellsPerAxis, cellsPerAxis, cellsPerAxis, 0);
    params.boundsMin = glm::vec4(static_cast<float>(mesh.bounds.minX), static_cast<float>(mesh.bounds.minY), static_cast<float>(mesh.bounds.minZ), 0.0f);
    params.boundsMax = glm::vec4(static_cast<float>(mesh.bounds.maxX), static_cast<float>(mesh.bounds.maxY), static_cast<float>(mesh.bounds.maxZ), 0.0f);
    params.vertexCount = static_cast<int>(nv);
    params.triangleCount = static_cast<int>(mesh.indices.size() / 3);
    params.hasNormals = mesh.normals.size() == mesh.vertices.size() && !mesh.normals.empty() ? 1 : 0;
    params.hasScalars = !mesh.scalars.empty() ? 1 : 0;

    glNamedBufferData(lodParamsUbo, sizeof(Params), &params, GL_STATIC_DRAW);
    glNamedBufferData(lodCellSsbo, totalCells * sizeof(unsigned int) * 10, nullptr, GL_DYNAMIC_DRAW);
    glNamedBufferData(lodRemapSsbo, nv * sizeof(unsigned int), nullptr, GL_DYNAMIC_DRAW);
    glNamedBufferData(lodCounterSsbo, 2 * sizeof(unsigned int), nullptr, GL_DYNAMIC_DRAW);
    {
        // Zero the cell data buffer so atomicAdd starts from 0.
        std::vector<GLuint> zeros(totalCells * 10, 0);
        glNamedBufferSubData(lodCellSsbo, 0, zeros.size() * sizeof(GLuint), zeros.data());
    }
    GLuint zero = 0;
    glNamedBufferSubData(lodCounterSsbo, 0, sizeof(unsigned int), &zero);
    glNamedBufferSubData(lodCounterSsbo, sizeof(unsigned int), sizeof(unsigned int), &zero);

    GlBuffer inPosSsbo, inNormSsbo, inScalSsbo, inIdxSsbo;
    glCreateBuffers(1, inPosSsbo.ptr());
    glCreateBuffers(1, inNormSsbo.ptr());
    glCreateBuffers(1, inScalSsbo.ptr());
    glCreateBuffers(1, inIdxSsbo.ptr());
    glNamedBufferData(inPosSsbo, mesh.vertices.size() * sizeof(float), mesh.vertices.data(), GL_STATIC_DRAW);
    glNamedBufferData(inNormSsbo, std::max<size_t>(1, mesh.normals.size()) * sizeof(float), mesh.normals.empty() ? nullptr : mesh.normals.data(), GL_STATIC_DRAW);
    glNamedBufferData(inScalSsbo, std::max<size_t>(1, mesh.scalars.size()) * sizeof(float), mesh.scalars.empty() ? nullptr : mesh.scalars.data(), GL_STATIC_DRAW);
    glNamedBufferData(inIdxSsbo, mesh.indices.size() * sizeof(unsigned int), mesh.indices.data(), GL_STATIC_DRAW);

    GlBuffer outPosSsbo, outNormSsbo, outScalSsbo, outIdxSsbo;
    glCreateBuffers(1, outPosSsbo.ptr());
    glCreateBuffers(1, outNormSsbo.ptr());
    glCreateBuffers(1, outScalSsbo.ptr());
    glCreateBuffers(1, outIdxSsbo.ptr());
    glNamedBufferData(outPosSsbo, mesh.vertices.size() * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glNamedBufferData(outNormSsbo, std::max<size_t>(1, mesh.normals.size()) * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glNamedBufferData(outScalSsbo, std::max<size_t>(1, mesh.scalars.size()) * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glNamedBufferData(outIdxSsbo, mesh.indices.size() * sizeof(unsigned int), nullptr, GL_DYNAMIC_DRAW);

    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, inPosSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, inNormSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, inScalSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 3, inIdxSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 4, outPosSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 5, outNormSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 6, outScalSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 7, outIdxSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 8, lodCellSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 9, lodParamsUbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 10, lodCounterSsbo);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 11, lodRemapSsbo);

    GLuint groups = (static_cast<GLuint>(nv) + 255u) / 256u;

    glUseProgram(lodProgramAccum);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glDispatchCompute(groups, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    GLenum errAccum = glGetError();

    glUseProgram(lodProgramOutput);
    glDispatchCompute(totalCells, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    GLenum errOutput = glGetError();

    glUseProgram(lodProgramTris);
    GLuint triGroups = (static_cast<GLuint>(mesh.indices.size() / 3) + 255u) / 256u;
    glDispatchCompute(triGroups, 1, 1);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    glMemoryBarrier(GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT);
    GLenum errTris = glGetError();

    // The compute writes must be visible to the host before the counter/data
    // readbacks below. GL_SHADER_STORAGE_BARRIER_BIT only orders shader-to-shader
    // accesses; host reads of buffer data additionally need
    // GL_BUFFER_UPDATE_BARRIER_BIT (plus glFinish for a hard sync point). Without
    // it, drivers may return stale zeros from the SSBOs.
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT);
    // Fence + wait: guarantees the compute writes are visible to the host
    // readbacks below (glFlush alone only flushes, it does not wait).
    GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    if (fence) {
        glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
        glDeleteSync(fence);
    }

    GLuint outVertCount = 0, outTriCount = 0;
    glGetNamedBufferSubData(lodCounterSsbo, 0, sizeof(unsigned int), &outVertCount);
    glGetNamedBufferSubData(lodCounterSsbo, sizeof(unsigned int), sizeof(unsigned int), &outTriCount);

    if (outVertCount == 0 || outTriCount == 0) {
        GLuint cellSample[8] = {0,0,0,0,0,0,0,0};
        glGetNamedBufferSubData(lodCellSsbo, 0, sizeof(cellSample), cellSample);
        lastLodError_ = "[LOD] compute produced empty result (verts="
            + std::to_string(outVertCount) + ", tris=" + std::to_string(outTriCount)
            + ", nv=" + std::to_string(nv) + ", cellsPerAxis=" + std::to_string(cellsPerAxis)
            + ", hasNormals=" + std::to_string(params.hasNormals)
            + ", hasScalars=" + std::to_string(params.hasScalars)
            + ", accumCells[0..7]="
            + std::to_string(cellSample[0]) + "," + std::to_string(cellSample[1]) + ","
            + std::to_string(cellSample[2]) + "," + std::to_string(cellSample[3]) + ","
            + std::to_string(cellSample[4]) + "," + std::to_string(cellSample[5]) + ","
            + std::to_string(cellSample[6]) + "," + std::to_string(cellSample[7])
            + ", glErr=0x" + [&]() { char buf[8]; std::snprintf(buf, sizeof(buf), "%X", errAccum | errOutput | errTris); return std::string(buf); }() + ")";
        return false;
    }

    std::vector<float> outVerts(outVertCount * 3);
    std::vector<float> outNorms(outVertCount * 3);
    std::vector<float> outScalars(outVertCount);
    std::vector<unsigned int> outIndices(outTriCount);

    glGetNamedBufferSubData(outPosSsbo, 0, outVerts.size() * sizeof(float), outVerts.data());
    glGetNamedBufferSubData(outNormSsbo, 0, outNorms.size() * sizeof(float), outNorms.data());
    glGetNamedBufferSubData(outScalSsbo, 0, outScalars.size() * sizeof(float), outScalars.data());
    glGetNamedBufferSubData(outIdxSsbo, 0, outIndices.size() * sizeof(unsigned int), outIndices.data());

    outDecimated = Mesh{};
    outDecimated.vertexCount = static_cast<int>(outVertCount);
    outDecimated.indexCount = static_cast<int>(outIndices.size());
    outDecimated.bounds = mesh.bounds;

    glCreateBuffers(1, outDecimated.vbo.ptr());
    glCreateBuffers(1, outDecimated.nbo.ptr());
    glCreateBuffers(1, outDecimated.ebo.ptr());
    if (!outScalars.empty()) glCreateBuffers(1, outDecimated.sbo.ptr());

    glNamedBufferData(outDecimated.vbo, outVerts.size() * sizeof(float), outVerts.data(), GL_STATIC_DRAW);
    glNamedBufferData(outDecimated.nbo, outNorms.size() * sizeof(float), outNorms.data(), GL_STATIC_DRAW);
    glNamedBufferData(outDecimated.ebo, outIndices.size() * sizeof(unsigned int), outIndices.data(), GL_STATIC_DRAW);
    if (!outScalars.empty()) {
        glNamedBufferData(outDecimated.sbo, outScalars.size() * sizeof(float), outScalars.data(), GL_STATIC_DRAW);
    }

    glCreateVertexArrays(1, outDecimated.vao.ptr());
    glEnableVertexArrayAttrib(outDecimated.vao, 0);
    glVertexArrayAttribFormat(outDecimated.vao, 0, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(outDecimated.vao, 0, 0);
    glVertexArrayVertexBuffer(outDecimated.vao, 0, outDecimated.vbo, 0, 3 * sizeof(float));

    glEnableVertexArrayAttrib(outDecimated.vao, 1);
    glVertexArrayAttribFormat(outDecimated.vao, 1, 3, GL_FLOAT, GL_FALSE, 0);
    glVertexArrayAttribBinding(outDecimated.vao, 1, 1);
    glVertexArrayVertexBuffer(outDecimated.vao, 1, outDecimated.nbo, 0, 3 * sizeof(float));

    if (!outScalars.empty()) {
        glEnableVertexArrayAttrib(outDecimated.vao, 2);
        glVertexArrayAttribFormat(outDecimated.vao, 2, 1, GL_FLOAT, GL_FALSE, 0);
        glVertexArrayAttribBinding(outDecimated.vao, 2, 2);
        glVertexArrayVertexBuffer(outDecimated.vao, 2, outDecimated.sbo, 0, sizeof(float));
    }

    glVertexArrayElementBuffer(outDecimated.vao, outDecimated.ebo);

    lastLodError_.clear();
    return true;
}


