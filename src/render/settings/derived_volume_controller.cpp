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
    h = mesh_utils::hashBytes(mesh.cellConnectivity.data(),
                              mesh.cellConnectivity.size() * sizeof(std::uint32_t), h);
    h = mesh_utils::hashBytes(mesh.cellTypes.data(),
                              mesh.cellTypes.size() * sizeof(std::uint8_t), h);
    if (!mesh.cellOffsets.empty()) {
        h = mesh_utils::hashBytes(mesh.cellOffsets.data(),
                                  mesh.cellOffsets.size() * sizeof(std::uint32_t), h);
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

    const std::uint64_t sig = topologySignature(*mesh);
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
    launch();
}

void DerivedVolumeController::launch() {
    const uint64_t token = ++m_token;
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
    m_grid = result.grid;
    m_renderer.setPendingDerivedVolume(std::move(result.grid));
    if (onBuilt) onBuilt();
}

void DerivedVolumeController::clear() {
    ++m_token;
    m_queue->drain();
    m_mesh.reset();
    m_grid.reset();
    m_signature = 0;
    m_renderer.setPendingDerivedVolume(nullptr);
}
