#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "render/foundation/renderer.h"
#include "render/settings/async_task.h"
#include "io/mesh_loader.h"
#include "core/isosurface.h"

// IsosurfaceController — owns the isosurface lifecycle for the GUI thread:
// debounced async marching-cubes extraction, stale-task guarding, and the
// zero-copy shared_ptr handoff to the render thread.
//
// Qt-free core: worker threads post results to a completion queue;
// poll() (called by the host on its thread) drains results and expires
// the 150 ms debounce. Callbacks replace the old Qt signals.
class IsosurfaceController {
public:
    explicit IsosurfaceController(Renderer& renderer);

    bool showIsosurface() const { return m_showIsosurface; }
    void setShowIsosurface(bool v);

    float isovalue() const { return m_isovalue; }
    void setIsovalue(float v, float lo, float hi);
    const std::vector<float>& isovalues() const { return m_isovalues; }
    void setIsovalues(const std::vector<float>& vals, float lo, float hi);

    bool isAvailable() const;
    bool isAvailable(int placement) const;

    int placement() const { return m_placement; }
    void setPlacement(int p);

    // Stores the current mesh + active scalar field name so that a later
    // recompute (from toggle or debounce) doesn't need them passed again.
    void setCurrentMesh(std::shared_ptr<const RenderMesh> mesh, const std::string& field);
    void setCurrentMesh(std::shared_ptr<const RenderMesh> mesh, const std::string& field, int placement);
    void setCurrentMesh(std::shared_ptr<const RenderMesh> mesh, const std::string& field, int placement,
                        std::shared_ptr<const postfields::ComputedSnapshot> snap);
    void setCurrentField(const std::string& field) { m_currentField = field; }
    const std::string& currentField() const { return m_currentField; }
    void setSnapshot(std::shared_ptr<const postfields::ComputedSnapshot> snap) { m_snapshot = std::move(snap); }
    void recompute();
    // Live path for animation playback: relaunches only when no extraction
    // is in flight (else arms m_livePending, chained from poll()), so
    // per-frame calls during play animate the surface without piling up
    // queued tasks. recompute() stays immediate for step/seek/toggle paths.
    void requestLiveRecompute();
    void reset(float dataMin, float dataMax);
    void clear();

    // Drains completed extractions and expires the debounce timer.
    void poll();

    std::function<void()> onDisplayDirty;
    std::function<void(bool)> onShowIsosurfaceChanged;
    std::function<void(float)> onIsovalueChanged;
    std::function<void(const std::vector<float>&)> onIsovaluesChanged;
    std::function<void(int)> onPlacementChanged;

private:
    struct Result {
        uint64_t token = 0;
        RenderMesh mesh;
    };

    void launchAsync();
    void handleResult(Result&& result);

    Renderer& m_renderer;
    bool m_showIsosurface = false;
    float m_isovalue = 0.0f;
    std::vector<float> m_isovalues;
    int m_placement = 0; // 0=Vertex, 1=Cell Center (mirrors vectorPlacement)
    std::shared_ptr<const RenderMesh> m_currentMesh;
    std::string m_currentField;

    std::shared_ptr<async_core::CompletionQueue<Result>> m_queue =
        std::make_shared<async_core::CompletionQueue<Result>>();
    std::shared_ptr<std::atomic<bool>> m_running = std::make_shared<std::atomic<bool>>(false);
    async_core::Debounce m_debounce;

    uint64_t m_loadToken = 0;
    std::shared_ptr<std::atomic<uint64_t>> m_taskToken;
    // Armed when a live frame arrived mid-extraction; poll() chains one
    // relaunch so playback tracks the latest frame at compute speed.
    bool m_livePending = false;
    std::shared_ptr<const postfields::ComputedSnapshot> m_snapshot;
};
