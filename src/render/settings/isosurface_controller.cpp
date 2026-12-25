#include "render/settings/isosurface_controller.h"

#include <algorithm>
#include <thread>
#include <utility>

IsosurfaceController::IsosurfaceController(Renderer& renderer)
    : m_renderer(renderer) {}

bool IsosurfaceController::isAvailable() const {
    return isAvailable(m_placement);
}
bool IsosurfaceController::isAvailable(int placement) const {
    return m_currentMesh && isosurface::canExtract(*m_currentMesh, m_currentField, placement, m_snapshot.get());
}

void IsosurfaceController::setCurrentMesh(std::shared_ptr<const RenderMesh> mesh,
                                          const std::string& field) {
    m_currentMesh = std::move(mesh);
    m_currentField = field;
}
void IsosurfaceController::setCurrentMesh(std::shared_ptr<const RenderMesh> mesh,
                                          const std::string& field, int placement) {
    m_currentMesh = std::move(mesh);
    m_currentField = field;
    m_placement = std::clamp(placement, 0, 1);
}
void IsosurfaceController::setCurrentMesh(std::shared_ptr<const RenderMesh> mesh,
                                          const std::string& field, int placement,
                                          std::shared_ptr<const postfields::ComputedSnapshot> snap) {
    m_currentMesh = std::move(mesh);
    m_currentField = field;
    m_placement = std::clamp(placement, 0, 1);
    m_snapshot = std::move(snap);
}
void IsosurfaceController::setPlacement(int p) {
    int np = std::clamp(p, 0, 1);
    if (m_placement == np) return;
    m_placement = np;
    if (onPlacementChanged) onPlacementChanged(np);
    if (m_showIsosurface) recompute();
}

void IsosurfaceController::setShowIsosurface(bool v) {
    if (m_showIsosurface == v) return;
    m_showIsosurface = v;
    if (onShowIsosurfaceChanged) onShowIsosurfaceChanged(v);
    if (v) {
        // Flat user color (isosurfaceColor) — no colormap dependency.
        recompute();
    } else {
        // Disable immediately. The null handoff clears the GPU isosurface.
        m_renderer.setPendingIsosurface(nullptr);
        if (onDisplayDirty) onDisplayDirty();
    }
}

void IsosurfaceController::setIsovalue(float v, float lo, float hi) {
    if (hi < lo) std::swap(lo, hi);
    float clamped = (hi > lo) ? std::clamp(v, lo, hi) : lo;
    if (m_isovalue == clamped && m_isovalues.size()==1 && !m_isovalues.empty() && m_isovalues[0]==clamped) return;
    m_isovalue = clamped;
    m_isovalues = {clamped};
    if (onIsovalueChanged) onIsovalueChanged(clamped);
    if (onIsovaluesChanged) onIsovaluesChanged(m_isovalues);
    // Debounced: a slider scrub spawns no more than one task after the pause.
    m_debounce.arm(std::chrono::milliseconds(150), async_core::Clock::now());
}

void IsosurfaceController::setIsovalues(const std::vector<float>& vals, float lo, float hi) {
    if (hi < lo) std::swap(lo, hi);
    std::vector<float> clamped;
    clamped.reserve(vals.size());
    for (float v: vals) {
        float c = (hi > lo) ? std::clamp(v, lo, hi) : lo;
        clamped.push_back(c);
    }
    std::sort(clamped.begin(), clamped.end());
    clamped.erase(std::unique(clamped.begin(), clamped.end(), [](float a,float b){ return std::abs(a-b)<1e-7f; }), clamped.end());
    if (clamped.empty()) { m_isovalue = (lo+hi)*0.5f; m_isovalues.clear(); if (onIsovaluesChanged) onIsovaluesChanged(m_isovalues); return; }
    if (clamped == m_isovalues) return;
    m_isovalues = clamped;
    m_isovalue = m_isovalues.front();
    if (onIsovaluesChanged) onIsovaluesChanged(m_isovalues);
    if (onIsovalueChanged) onIsovalueChanged(m_isovalue);
    m_debounce.arm(std::chrono::milliseconds(150), async_core::Clock::now());
}

void IsosurfaceController::reset(float dataMin, float dataMax) {
    const bool wasOn = m_showIsosurface;
    m_showIsosurface = false;
    m_livePending = false;
    m_isovalue = (dataMin + dataMax) * 0.5f;
    m_isovalues = {m_isovalue};
    ++m_loadToken; // in-flight result becomes stale and is dropped by poll()
    m_renderer.setPendingIsosurface(nullptr);
    if (wasOn) {
        if (onShowIsosurfaceChanged) onShowIsosurfaceChanged(false);
    }
    if (onIsovalueChanged) onIsovalueChanged(m_isovalue);
    if (onIsovaluesChanged) onIsovaluesChanged(m_isovalues);
}

void IsosurfaceController::clear() {
    m_showIsosurface = false;
    m_livePending = false;
    ++m_loadToken;
    if (m_taskToken) m_taskToken->store(m_loadToken);
    m_taskToken.reset();
    m_queue->drain(); // discard anything already computed; latecomers go stale by token
    m_currentMesh.reset();
    m_currentField.clear();
    m_currentField.shrink_to_fit();
    m_renderer.setPendingIsosurface(nullptr);
    if (onDisplayDirty) onDisplayDirty();
}

void IsosurfaceController::recompute() {
    if (!m_showIsosurface || !m_currentMesh || !isosurface::canExtract(*m_currentMesh, m_currentField, m_placement, m_snapshot.get())) {
        m_renderer.setPendingIsosurface(nullptr);
        if (onDisplayDirty) onDisplayDirty();
        return;
    }
    m_livePending = false;
    launchAsync();
}

void IsosurfaceController::requestLiveRecompute() {
    if (!m_showIsosurface || !m_currentMesh) return;
    if (!isosurface::canExtract(*m_currentMesh, m_currentField, m_placement, m_snapshot.get())) {
        m_renderer.setPendingIsosurface(nullptr);
        if (onDisplayDirty) onDisplayDirty();
        return;
    }
    if (m_running->load()) { m_livePending = true; return; }
    m_livePending = false;
    launchAsync();
}

void IsosurfaceController::poll() {
    for (auto& result : m_queue->drain())
        handleResult(std::move(result));
    if (m_debounce.expired(async_core::Clock::now()))
        recompute();
}

void IsosurfaceController::launchAsync() {
    // Only the latest token's result is applied; poll() drops results that
    // finish after a toggle-off or a superseding relaunch.
    const uint64_t token = ++m_loadToken;
    m_taskToken = std::make_shared<std::atomic<uint64_t>>(token);
    const auto isos = m_isovalues.empty() ? std::vector<float>{m_isovalue} : m_isovalues;
    const auto meshPtr = m_currentMesh;
    const auto field = m_currentField;
    const int placement = m_placement;
    auto snapPtr = m_snapshot;
    auto queue = m_queue;
    auto running = m_running;
    auto taskToken = m_taskToken;
    running->store(true);
    std::thread([meshPtr, isos, field, placement, snapPtr, taskToken, token, queue, running]() mutable {
        taskToken->store(token);
        RenderMesh mesh = isosurface::extractIsosurface(*meshPtr, isos, field, placement, snapPtr.get());
        running->store(false);
        queue->post(Result{token, std::move(mesh)});
    }).detach();
}

void IsosurfaceController::handleResult(Result&& result) {
    // Dropped if the user toggled the isosurface off while this compute ran,
    // or if a newer recompute superseded this result.
    if (!m_showIsosurface) { m_livePending = false; return; }
    if (!m_taskToken || m_taskToken->load() != m_loadToken) return;
    if (result.token != m_loadToken) return;

    RenderMesh& iso = result.mesh;
    if (!iso.vertices.empty()) {
        auto sp = std::make_shared<const RenderMesh>(std::move(iso));
        m_renderer.setPendingIsosurface(sp);
    } else {
        // No crossing at this level -> keep an empty surface (clears prior one).
        m_renderer.setPendingIsosurface(nullptr);
    }
    if (onDisplayDirty) onDisplayDirty();
    // Playback chained relaunch: a frame arrived mid-extraction, so run once
    // more against the latest mesh instead of freezing until pause.
    if (m_livePending) {
        m_livePending = false;
        requestLiveRecompute();
    }
}
