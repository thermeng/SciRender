#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>

#include "render/foundation/renderer.h"
#include "render/settings/async_task.h"
#include "io/mesh_loader.h"
#include "core/unstructured_volume.h"

// DerivedVolumeController — builds the voxel grid that volume rendering and
// axis-aligned slice planes need for an unstructured 3D mesh.
//
// The grid is geometry-only: it changes only with the topology, so transient
// playback (scalars advance per frame) keeps the built grid and the renderer
// only re-scatters the field into it. The build runs on a worker thread and
// hands the finished shared_ptr to the renderer through the same zero-copy
// pending slot the mesh/isosurface paths use; poll() applies results.
class DerivedVolumeController {
public:
    explicit DerivedVolumeController(Renderer& renderer);

    // Rebuilds when the topology changed; a repeated call with the same mesh
    // (e.g. a scalar-only frame) is a no-op.
    void setCurrentMesh(std::shared_ptr<const RenderMesh> mesh);
    // Demand gate: build the grid only once volume/slice display actually needs it.
    void setActive(bool active);
    void clear();
    void poll();

    std::function<void()> onBuilt;

private:
    struct BuildResult {
        std::shared_ptr<const volume::DerivedGrid> grid;
        uint64_t token = 0;
    };

    void launch();
    void handleResult(BuildResult&& result);
    static std::uint64_t topologySignature(const RenderMesh& mesh);

    Renderer& m_renderer;
    std::shared_ptr<const RenderMesh> m_mesh;
    std::shared_ptr<async_core::CompletionQueue<BuildResult>> m_queue =
        std::make_shared<async_core::CompletionQueue<BuildResult>>();
    // Last grid handed to the renderer. Kept so a same-topology re-upload
    // (Renderer::uploadMesh drops the grid on every mesh upload) can restore it
    // without rebuilding.
    std::shared_ptr<const volume::DerivedGrid> m_grid;
    uint64_t m_token = 0;       // bumped for every launch / clear
    uint64_t m_signature = 0;   // topology of m_mesh, 0 = not eligible
    bool m_active = false;      // volume/slices currently need the grid
    bool m_inFlight = false;
};
