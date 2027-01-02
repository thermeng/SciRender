#include "render/settings/render_settings_core.h"

#include "render/foundation/renderer.h"

#include <algorithm>
#include <filesystem>

RenderSettingsCore::RenderSettingsCore(Renderer& renderer)
    : m_renderer(renderer)
    , m_isoController(renderer)
    , m_sectionController(renderer)
    , m_derivedVolumeController(renderer) {}

void RenderSettingsCore::setStore(ISettingsStore* store) {
    m_store = store;
    m_renderer.setSettingsStore(store);
}

void RenderSettingsCore::poll() {
    m_isoController.poll();
    m_sectionController.poll();
    const bool needVoxelGrid = m_state.clipEnabled || m_state.showVolume
                               || m_state.anySlicePlaneEnabled();
    m_derivedVolumeController.setActive(needVoxelGrid);
    m_derivedVolumeController.poll();
    m_animController.poll();
}

void RenderSettingsCore::loadRecent() {
    m_recent.clear();
    if (!m_store) return;
    std::vector<std::string> values;
    if (!m_store->getStringList("recentFiles", values)) return;
    for (const std::string& v : values)
        if (!v.empty()) m_recent.push_back(v);
}

void RenderSettingsCore::saveRecent() const {
    if (!m_store) return;
    m_store->setStringList("recentFiles", m_recent);
}

void RenderSettingsCore::clearRecent() {
    m_recent.clear();
    saveRecent();
}

void RenderSettingsCore::addRecent(const std::string& path) {
    if (path.empty()) return;
    std::string absPath = path;
    std::error_code ec;
    const auto abs = std::filesystem::absolute(path, ec);
    if (!ec) absPath = abs.lexically_normal().string();
    m_recent.erase(std::remove(m_recent.begin(), m_recent.end(), absPath), m_recent.end());
    m_recent.insert(m_recent.begin(), absPath);
    while (m_recent.size() > 8) m_recent.pop_back();
    saveRecent();
}
