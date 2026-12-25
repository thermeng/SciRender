#pragma once

// RenderSettingsCore — Qt-free core of the settings facade: owns the
// render state, the async controllers, PVD animation, recent-files, and
// (from S2b) mesh-load/post-field async flows and camera transitions.
// The Qt adapter (src/ui/render_settings.*) forwards Q_PROPERTY/signal
// traffic to this core; a non-Qt host drives it directly via poll().

#include <functional>
#include <string>
#include <vector>

#include "render/foundation/host_services.h"
#include "render/settings/animation_controller.h"
#include "render/settings/derived_volume_controller.h"
#include "render/settings/isosurface_controller.h"
#include "render/settings/plane_section_controller.h"

class Renderer;

class RenderSettingsCore {
public:
    explicit RenderSettingsCore(Renderer& renderer);

    RenderRenderState& state() { return m_state; }
    const RenderRenderState& state() const { return m_state; }

    void setStore(ISettingsStore* store);
    ISettingsStore* store() const { return m_store; }

    IsosurfaceController& isoController() { return m_isoController; }
    PlaneSectionController& sectionController() { return m_sectionController; }
    DerivedVolumeController& derivedVolumeController() { return m_derivedVolumeController; }
    AnimationController& animController() { return m_animController; }

    void markDirty() { m_dirty = true; }
    bool consumeDirty() { return m_dirty.exchange(false); }
    bool isDirty() const { return m_dirty.load(); }

    // Drains controller/anim completions and expires debounce/tick timers.
    void poll();

    // Recent files (MRU, capped at 8), persisted via the store as a
    // string list (legacy QSettings lists read transparently).
    void loadRecent();
    void saveRecent() const;
    void clearRecent();
    void addRecent(const std::string& path);
    const std::vector<std::string>& recentFiles() const { return m_recent; }

    std::function<void()> onMeshLoadStateChanged;
    std::function<void()> onMeshDataUpdated;

private:
    Renderer& m_renderer;
    ISettingsStore* m_store = nullptr;

    RenderRenderState m_state;
    std::atomic<bool> m_dirty{true};

    IsosurfaceController m_isoController;
    PlaneSectionController m_sectionController;
    DerivedVolumeController m_derivedVolumeController;
    AnimationController m_animController;

    std::vector<std::string> m_recent;
};
