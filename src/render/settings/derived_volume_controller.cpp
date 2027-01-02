#include "render/settings/derived_volume_controller.h"

#include <thread>
#include <utility>

DerivedVolumeController::DerivedVolumeController(Renderer& renderer)
    : m_renderer(renderer) {}

std::uint64_t DerivedVolumeController::topologySignature(const RenderMesh& mesh) {
    // Everything the grid depends on: geometry, cell connectivity/types and the
    // AABB. Scalar contents are deliberately excluded.
    std::uint64_t h = 1469598103934665603ull;
    h = mesh_utils::hashBytes(mesh.vertices.data(), mesh.vertices.size() * sizeof(float), h);
    if (mesh.topology) {
        const auto& t = *mesh.topology;
        h = mesh_utils::hashBytes(t.cellConnectivity.data(),
                                  t.cellConnectivity.size() * sizeof(std::uint32_t), h);
        h = mesh_utils::hashBytes(t.cellTypes.data(),
                                  t.cellTypes.size() * sizeof(std::uint8_t), h);
        h = mesh_utils::hashBytes(t.cellOffsets.data(),
                                  t.cellOffsets.size() * sizeof(std::uint32_t), h);
    }
    h = mesh_utils::hashBytes(&mesh.bounds, sizeof(mesh.bounds), h);
    return h ? h : 1;
}

void DerivedVolumeController::setCurrentMesh(std::shared_ptr<const RenderMesh> mesh) {
    if (!mesh || !volume::eligible(*mesh)) {
        // A 2D/surface mesh has nothing to voxelize; drop any previous grid.
        m_mesh = std::move(mesh);
        m_signature = 0;
        m_grid.reset();
        ++m_token;
        m_renderer.setPendingDerivedVolume(nullptr);
        return;
    }

    // O(1) identity fast path: per-frame result RenderMeshes are copies that
    // share the same immutable topology block (and geometry). Reuse the
    // cached signature instead of re-hashing all vertices/connectivity. A
    // genuinely new/changed mesh carries a different block and is hashed.
    const UnstructuredTopology* prevTopo =
        (m_mesh && m_mesh->topology) ? m_mesh->topology.get() : nullptr;
    const UnstructuredTopology* thisTopo =
        mesh->topology ? mesh->topology.get() : nullptr;
    const std::uint64_t sig =
        (prevTopo != nullptr && prevTopo == thisTopo && m_signature != 0)
            ? m_signature
            : topologySignature(*mesh);
    m_mesh = std::move(mesh);
    // Same topology (a re-solved frame, or a scalar-only refresh): the built or
    // in-flight grid is still valid. Re-publish it: Renderer::uploadMesh drops
    // m_derivedVolume on every full mesh upload (e.g. the re-upload done when a
    // CFD run is paused or finishes), and without the grid an unstructured mesh
    // has no volume texture at all.
    if (sig == m_signature) {
        if (m_grid) m_renderer.setPendingDerivedVolume(m_grid);
        return;
    }

    m_signature = sig;
    m_grid.reset(); // a new topology invalidates the previous grid
    if (m_active) launch();
}

void DerivedVolumeController::setActive(bool active) {
    if (active == m_active) return;
    m_active = active;
    if (!m_active) return;
    if (m_grid) {
        m_renderer.setPendingDerivedVolume(m_grid);
    } else if (m_mesh && m_signature != 0 && !m_inFlight) {
        launch();
    }
}

void DerivedVolumeController::launch() {
    const uint64_t token = ++m_token;
    m_inFlight = true;
    const auto meshPtr = m_mesh;
    auto queue = m_queue;
    std::thread([meshPtr, token, queue]() mutable {
        BuildResult result;
        result.token = token;
        if (!meshPtr) { queue->post(std::move(result)); return; }
        auto grid = std::make_shared<volume::DerivedGrid>();
        volume::BuildOptions options;
        if (volume::build(*meshPtr, options, *grid) && !grid->empty()) {
            result.grid = std::move(grid);
        }
        queue->post(std::move(result));
    }).detach();
}

void DerivedVolumeController::poll() {
    for (auto& result : m_queue->drain())
        handleResult(std::move(result));
}

void DerivedVolumeController::handleResult(BuildResult&& result) {
    if (result.token != m_token) return; // superseded by a newer mesh / clear
    m_inFlight = false;
    m_grid = result.grid;
    if (m_active) m_renderer.setPendingDerivedVolume(std::move(result.grid));
    if (onBuilt) onBuilt();
}

void DerivedVolumeController::clear() {
    ++m_token;
    m_queue->drain();
    m_mesh.reset();
    m_grid.reset();
    m_signature = 0;
    m_active = false;
    m_inFlight = false;
    m_renderer.setPendingDerivedVolume(nullptr);
}
