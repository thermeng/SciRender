#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>
#include <glm/glm.hpp>

#include "render/foundation/renderer.h"
#include "render/settings/async_task.h"
#include "io/mesh_loader.h"
#include "core/plane_section.h"

// PlaneSectionController — owns the exact plane-section lifecycle for the GUI
// thread: debounced async cuts, stale-task guarding, and the zero-copy
// shared_ptr handoff to the render thread.
//
// `sync()` is the single entry point: the settings core calls it on every
// display change and on every mesh update, and it diffs the published slice
// parameters against the last cut. Turning every plane off, or losing
// volume-mesh eligibility, clears the renderer's section slot.
//
// Qt-free core: poll() drains completions and expires the 150 ms debounce.
class PlaneSectionController {
public:
    explicit PlaneSectionController(Renderer& renderer);

    // Rebuilds when the mesh, the computed snapshot or any per-axis
    // enabled/position/field actually changed. A mesh frame relaunches at once
    // (chained while a cut is in flight, so playback tracks at compute speed);
    // a slider/field change debounces 150 ms.
    void sync(const RenderRenderState& state, std::shared_ptr<const RenderMesh> mesh);
    void clear();
    void poll();

    // A section batch was handed to the renderer (or the slot was cleared).
    std::function<void()> onDisplayDirty;
    // Exact scalar range of one section, for its colourbar. Index is the
    // section's position in RenderRenderState::slicePlanes (index-only identity).
    std::function<void(int, float, float)> onRangeChanged;

private:
    struct Batch {
        std::vector<std::shared_ptr<const RenderMesh>> meshes;
        std::vector<float> lo;
        std::vector<float> hi;
    };
    struct Result {
        uint64_t token = 0;
        Batch batch;
    };
    void launchAsync();
    void handleResult(Result&& result);

    Renderer& m_renderer;
    std::shared_ptr<const RenderMesh> m_mesh;
    std::shared_ptr<const postfields::ComputedSnapshot> m_snapshot;

    std::vector<bool> m_enabled;
    std::vector<glm::vec3> m_origin;
    std::vector<glm::vec3> m_normal;
    std::vector<std::string> m_field;

    std::shared_ptr<async_core::CompletionQueue<Result>> m_queue =
        std::make_shared<async_core::CompletionQueue<Result>>();
    std::shared_ptr<std::atomic<bool>> m_running = std::make_shared<std::atomic<bool>>(false);
    async_core::Debounce m_debounce;

    uint64_t m_loadToken = 0;
    std::shared_ptr<std::atomic<uint64_t>> m_taskToken;
    bool m_livePending = false;
    bool m_active = false;
};
