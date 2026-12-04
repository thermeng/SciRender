#pragma once

#include <QObject>
#include <QFutureWatcher>
#include <QTimer>
#include <glm/glm.hpp>
#include <memory>
#include <string>
#include <vector>

#include "render/foundation/renderer.h"
#include "core/mesh_loader.h"
#include "core/plane_section.h"

// PlaneSectionController — owns the exact plane-section lifecycle for the GUI
// thread: debounced async cuts, stale-task guarding, and the zero-copy
// shared_ptr handoff to the render thread.
//
// `sync()` is the single entry point: RenderSettings calls it on every display
// change and on every mesh update, and it diffs the published slice parameters
// against the last cut. Turning every plane off, or losing volume-mesh
// eligibility, clears the renderer's section slot.
class PlaneSectionController : public QObject {
    Q_OBJECT
public:
    explicit PlaneSectionController(Renderer& renderer, QObject* parent = nullptr);

    // Rebuilds when the mesh, the computed snapshot or any per-axis
    // enabled/position/field actually changed. A mesh frame relaunches at once
    // (chained while a cut is in flight, so playback tracks at compute speed);
    // a slider/field change debounces 150 ms.
    void sync(const RenderRenderState& state, std::shared_ptr<const RenderMesh> mesh);
    void clear();

signals:
    // A section batch was handed to the renderer (or the slot was cleared).
    void displayDirty();
    // Exact scalar range of one section, for its colourbar. Index is the
    // section's position in RenderRenderState::slicePlanes (index-only identity).
    void rangeChanged(int index, float lo, float hi);

private slots:
    void onDebounceTimeout();
    void onComputed();

private:
    struct Batch {
        std::vector<std::shared_ptr<const RenderMesh>> meshes;
        std::vector<float> lo;
        std::vector<float> hi;
    };
    void launchAsync();

    Renderer& m_renderer;
    std::shared_ptr<const RenderMesh> m_mesh;
    std::shared_ptr<const postfields::ComputedSnapshot> m_snapshot;

    std::vector<bool> m_enabled;
    std::vector<glm::vec3> m_origin;
    std::vector<glm::vec3> m_normal;
    std::vector<std::string> m_field;

    QFutureWatcher<Batch> m_watcher;
    QTimer m_debounceTimer;

    uint64_t m_loadToken = 0;
    std::shared_ptr<std::atomic<uint64_t>> m_taskToken;
    bool m_livePending = false;
    bool m_active = false;
};
