#include "render/settings/plane_section_controller.h"

#include <QtConcurrent/QtConcurrentRun>

#include <cmath>

PlaneSectionController::PlaneSectionController(Renderer& renderer, QObject* parent)
    : QObject(parent)
    , m_renderer(renderer) {
    connect(&m_watcher, &QFutureWatcher<Batch>::finished,
            this, &PlaneSectionController::onComputed);
    m_debounceTimer.setSingleShot(true);
    connect(&m_debounceTimer, &QTimer::timeout,
            this, &PlaneSectionController::onDebounceTimeout);
}

void PlaneSectionController::sync(const RenderRenderState& state,
                                  std::shared_ptr<const RenderMesh> mesh) {
    const bool meshChanged = mesh != m_mesh;
    const bool snapChanged = state.computed != m_snapshot;

    const int n = static_cast<int>(state.slicePlanes.size());
    bool paramsChanged = static_cast<int>(m_enabled.size()) != n;
    bool wanted = false;
    for (int i = 0; i < n; ++i) {
        const PlaneSection& s = state.slicePlanes[static_cast<std::size_t>(i)];
        const auto idx = static_cast<std::size_t>(i);
        if (idx >= m_enabled.size() || s.enabled != m_enabled[idx]) paramsChanged = true;
        if (idx >= m_origin.size() || glm::distance(s.origin, m_origin[idx]) > 1e-5f) paramsChanged = true;
        if (idx >= m_normal.size() || glm::distance(s.normal, m_normal[idx]) > 1e-5f) paramsChanged = true;
        if (idx >= m_field.size() || s.field != m_field[idx]) paramsChanged = true;
        if (s.enabled) wanted = true;
    }

    m_mesh = std::move(mesh);
    m_snapshot = state.computed;
    m_enabled.assign(n, false);
    m_origin.assign(n, glm::vec3(0, 0, 0));
    m_normal.assign(n, glm::vec3(1, 0, 0));
    m_field.assign(n, std::string());
    for (int i = 0; i < n; ++i) {
        const PlaneSection& s = state.slicePlanes[static_cast<std::size_t>(i)];
        const auto idx = static_cast<std::size_t>(i);
        m_enabled[idx] = s.enabled;
        m_origin[idx] = s.origin;
        m_normal[idx] = s.normal;
        m_field[idx] = s.field;
    }

    // Structured grids, image data and 2D meshes keep the voxel slice path.
    const bool active = wanted && m_mesh && plane_section::canExtract(*m_mesh);
    if (!active) {
        if (m_active) {
            m_active = false;
            m_debounceTimer.stop();
            ++m_loadToken;
            if (m_taskToken) m_taskToken->store(m_loadToken);
            m_livePending = false;
            m_renderer.setPendingSections({});
            emit displayDirty();
        }
        return;
    }

    if (meshChanged || snapChanged || !m_active) {
        m_active = true;
        m_debounceTimer.stop();
        if (m_watcher.isRunning()) m_livePending = true;
        else launchAsync();
    } else if (paramsChanged) {
        m_active = true;
        m_debounceTimer.start(150);
    }
}

void PlaneSectionController::clear() {
    m_active = false;
    m_livePending = false;
    ++m_loadToken;
    if (m_taskToken) m_taskToken->store(m_loadToken);
    m_watcher.waitForFinished();
    m_watcher.setFuture(QFuture<Batch>());
    m_taskToken.reset();
    m_mesh.reset();
    m_renderer.setPendingSections({});
    emit displayDirty();
}

void PlaneSectionController::onDebounceTimeout() {
    if (!m_active) return;
    launchAsync();
}

void PlaneSectionController::launchAsync() {
    if (!m_mesh) return;
    const uint64_t token = ++m_loadToken;
    m_taskToken = std::make_shared<std::atomic<uint64_t>>(token);
    const auto meshPtr = m_mesh;
    const auto snapPtr = m_snapshot;
    const auto enabled = m_enabled;
    const auto origin = m_origin;
    const auto normal = m_normal;
    const auto field = m_field;
    const int n = static_cast<int>(enabled.size());
    m_watcher.setFuture(QtConcurrent::run(
        [meshPtr, snapPtr, enabled, origin, normal, field, taskToken = m_taskToken, token, n]() -> Batch {
            taskToken->store(token);
            Batch b;
            b.meshes.assign(n, nullptr);
            b.lo.assign(n, 0.0f);
            b.hi.assign(n, 1.0f);
            for (int i = 0; i < n; ++i) {
                const auto idx = static_cast<std::size_t>(i);
                if (!enabled[idx]) continue;
                plane_section::Plane pl{glm::dvec3(origin[idx]), glm::dvec3(normal[idx])};
                auto r = plane_section::extract(*meshPtr, pl, field[idx], snapPtr.get());
                if (r.mesh.indices.empty()) continue;
                b.lo[idx] = r.scalarMin;
                b.hi[idx] = r.scalarMax;
                b.meshes[idx] = std::make_shared<const RenderMesh>(std::move(r.mesh));
            }
            return b;
        }));
}

void PlaneSectionController::onComputed() {
    // Dropped if every plane was turned off while this cut ran, or a newer cut
    // superseded it.
    if (!m_active) { m_livePending = false; return; }
    if (!m_taskToken || m_taskToken->load() != m_loadToken) return;

    const Batch b = m_watcher.result();
    const int n = static_cast<int>(b.meshes.size());
    for (int i = 0; i < n; ++i) {
        const auto idx = static_cast<std::size_t>(i);
        if (b.meshes[idx]) emit rangeChanged(i, b.lo[idx], b.hi[idx]);
    }
    m_renderer.setPendingSections(b.meshes);
    emit displayDirty();

    if (m_livePending) {
        m_livePending = false;
        launchAsync();
    }
}
