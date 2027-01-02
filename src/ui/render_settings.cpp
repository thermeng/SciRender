#include "ui/render_settings.h"
#include "core/plane_section.h"
#include "render/foundation/render_config.h"
#include "ui/animation_exporter.h"
#include "core/Colormaps.h"
#include "core/FieldStore.h"
#include "io/mesh_loader.h"
#include "core/mesh_quality.h"
#include "core/isosurface.h"
#include "core/post_fields.h"

#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <iterator>
#include <cmath>
#include <exception>
#include <limits>
#include <iostream>
#include <QFileInfo>
#include <QSettings>

namespace {

// QSettings-backed ISettingsStore (GUI thread only — QSettings is not
// safe for concurrent use from multiple threads).
class QSettingsStore final : public ISettingsStore {
public:
    ~QSettingsStore() override { m_s.sync(); } // flush pending writes (crash safety)
    bool getFloat(const std::string& k, double& v) const override {
        const QString key = QString::fromStdString(k);
        if (!m_s.contains(key)) return false;
        v = m_s.value(key).toDouble();
        return true;
    }
    void setFloat(const std::string& k, double v) override { m_s.setValue(QString::fromStdString(k), v); }
    bool getInt(const std::string& k, int& v) const override {
        const QString key = QString::fromStdString(k);
        if (!m_s.contains(key)) return false;
        v = m_s.value(key).toInt();
        return true;
    }
    void setInt(const std::string& k, int v) override { m_s.setValue(QString::fromStdString(k), v); }
    bool getBool(const std::string& k, bool& v) const override {
        const QString key = QString::fromStdString(k);
        if (!m_s.contains(key)) return false;
        v = m_s.value(key).toBool();
        return true;
    }
    void setBool(const std::string& k, bool v) override { m_s.setValue(QString::fromStdString(k), v); }
    bool getString(const std::string& k, std::string& v) const override {
        const QString key = QString::fromStdString(k);
        if (!m_s.contains(key)) return false;
        v = m_s.value(key).toString().toStdString();
        return true;
    }
    void setString(const std::string& k, const std::string& v) override {
        m_s.setValue(QString::fromStdString(k), QString::fromStdString(v));
    }
    std::vector<std::string> keysWithPrefix(const std::string& prefix) const override {
        const QString p = QString::fromStdString(prefix);
        std::vector<std::string> out;
        for (const QString& k : m_s.allKeys())
            if (k.startsWith(p)) out.push_back(k.toStdString());
        return out;
    }
    void remove(const std::string& k) override { m_s.remove(QString::fromStdString(k)); }
    // Native QSettings list format: reads legacy "recentFiles" lists as-is.
    bool getStringList(const std::string& k, std::vector<std::string>& values) const override {
        const QString key = QString::fromStdString(k);
        if (!m_s.contains(key)) return false;
        values.clear();
        for (const QString& s : m_s.value(key).toStringList()) values.push_back(s.toStdString());
        return true;
    }
    void setStringList(const std::string& k, const std::vector<std::string>& values) override {
        QStringList list;
        for (const auto& s : values) list << QString::fromStdString(s);
        m_s.setValue(QString::fromStdString(k), list);
        m_s.sync();
    }

private:
    QSettings m_s;
};

} // namespace

RenderSettings::RenderSettings(QObject* parent)
    : QObject(parent)
    , m_renderer()
    , m_core(m_renderer)
    , m_state(m_core.state())
    , m_isoController(m_core.isoController())
    , m_derivedVolumeController(m_core.derivedVolumeController())
    , m_sectionController(m_core.sectionController())
    , m_animController(m_core.animController()) {
    m_qsettingsStore = std::make_unique<QSettingsStore>();
    m_core.setStore(m_qsettingsStore.get());
    loadRecentFromSettings();

    m_animationExporter = new AnimationExporter(this);
    m_animationExporter->wire(&m_animController, this);

    // Fly-to-face camera transitions: GUI-side 16 ms driver, see tickCameraTransition().
    m_camAnimTimer = new QTimer(this);
    m_camAnimTimer->setInterval(16);
    connect(m_camAnimTimer, &QTimer::timeout, this, &RenderSettings::tickCameraTransition);

    m_pollTimer = new QTimer(this);
    m_pollTimer->setInterval(16);
    connect(m_pollTimer, &QTimer::timeout, this, [this]() {
        m_core.poll();
    });
    m_pollTimer->start();

    connect(&m_meshWatcher, &QFutureWatcher<MeshLoadResult>::finished,
            this, &RenderSettings::onMeshParsed);

    // PVD animation: frames arrive as immutable shared_ptr meshes; errors go
    // to the status bar. (Qt-free core callbacks, wired here in the adapter.)
    m_animController.onFrameReady = [this](std::shared_ptr<const RenderMesh> mesh, int frameIndex, double time) {
        onAnimationFrame(std::move(mesh), frameIndex, time);
    };
    m_animController.onErrorOccurred = [this](const std::string& msg) { setStatus(QString::fromStdString(msg)); };
    // Deferred isosurface refresh: while playing we set m_pendingIsosurfaceRefresh
    // instead of launching marching-cubes per frame. On pause/stop flush it.
    m_animController.onStateChanged = [this]() {
        emit animationStateChanged();
        if (m_pendingIsosurfaceRefresh && !m_animController.isPlaying()
            && m_state.showIsosurface && m_meshData.loadedMesh) {
            m_pendingIsosurfaceRefresh = false;
    m_isoController.setCurrentMesh(m_meshData.loadedMesh, m_state.isosurfaceField, m_state.isosurfacePlacement, m_state.computed);
            m_isoController.recompute();
        }
    };

    // IsosurfaceController callbacks -> RenderSettings m_state update + signal.
    m_isoController.onShowIsosurfaceChanged = [this](bool v) {
        m_state.showIsosurface = v;
        markStateDirty();
        emit viewChanged(ChangeFlag::Display);
    };
    m_isoController.onIsovalueChanged = [this](float v) {
        m_state.isovalue = v;
        if (m_state.isovalues.empty()) m_state.isovalues = {v};
        else if (m_state.isovalues.size()==1) m_state.isovalues[0]=v;
        emit viewChanged(ChangeFlag::Display);
    };
    m_isoController.onIsovaluesChanged = [this](const std::vector<float>& vals){
        m_state.isovalues = vals;
        if (!vals.empty()) m_state.isovalue = vals.front();
        emit viewChanged(ChangeFlag::Display);
    };
    m_isoController.onDisplayDirty = [this]() {
        markStateDirty();
        emit viewChanged(ChangeFlag::Display);
    };
    m_isoController.onPlacementChanged = [this](int p) {
        if (m_state.isosurfacePlacement != p) {
            m_state.isosurfacePlacement = p;
            markStateDirty();
            emit viewChanged(ChangeFlag::Display);
        }
    };

    // The derived voxel grid (unstructured volume/slice) is built off-thread,
    // so repaint when it lands — nothing else marks the viewport dirty then.
    m_derivedVolumeController.onBuilt = [this]() {
        markStateDirty();
        emit viewChanged(ChangeFlag::Display);
    };

    // Plane sections: the cut lands asynchronously, so repaint when it does and
    // adopt its exact scalar range for the per-axis colourbar.
    m_sectionController.onDisplayDirty = [this]() {
        markStateDirty();
        emit viewChanged(ChangeFlag::Display);
    };
    m_sectionController.onRangeChanged = [this](int axis, float lo, float hi) {
                // axis is the section's position in slicePlanes (index-only
                // identity); guard against the section count, not the legacy 3.
                // Guard both slicePlanes and the index-aligned scalar-range
                // vectors so a future change that breaks their alignment
                // cannot write out of bounds.
                if (axis < 0 || axis >= static_cast<int>(m_state.slicePlanes.size())
                    || axis >= static_cast<int>(m_state.sliceScalarMin.size())
                    || axis >= static_cast<int>(m_state.sliceScalarMax.size())) return;
                m_state.sliceScalarMin[axis] = lo;
                m_state.sliceScalarMax[axis] = hi;
            };

    connect(&m_postWatcher, &QFutureWatcher<PostFieldsAsyncResult>::finished,
            this, &RenderSettings::onPostFieldsReady);
}

RenderSettings::~RenderSettings() = default;

void RenderSettings::publishRenderState(::Renderer* scene) {
    migrateLegacySlicePlanesIfNeeded();
    // Section cuts depend on the mesh, the computed snapshot and the per-axis
    // parameters, so diffing them here catches every path that can change one
    // (mesh load, animation frame, post-field snapshot, slider). The diff is a
    // handful of comparisons when nothing moved.
    m_sectionController.sync(m_state, m_meshData.loadedMesh);
    if (!m_stateDirty && !m_store.isDirty()) return;
    m_store.state() = m_state;
    // The P0→P1 overlay draws only while the Plots viewport is open AND the
    // user ticked Show line — the checkbox alone must not light it up in a
    // closed plots session.
    m_store.state().showLineProbe = m_state.showLineProbe && m_lineProbeWindowOpen;
    // Volume/slice are meaningless on flat (2D) meshes: suppress them in the
    // published copy only — the user's toggles stay intact for 3D meshes.
    if (m_store.state().hasMeshLoaded) {
        const double dx = m_store.state().worldMaxX - m_store.state().worldMinX;
        const double dy = m_store.state().worldMaxY - m_store.state().worldMinY;
        const double dz = m_store.state().worldMaxZ - m_store.state().worldMinZ;
        const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
        if (diag > 0.0 && dz <= diag * 1e-6) {
            m_store.state().showVolume = false;
            for (auto& p : m_store.state().slicePlanes) p.enabled = false;
        }
    }
    m_store.markDirty();
    if (m_store.publish(scene)) m_stateDirty = false;
}

void RenderSettings::setFpsText(const QString& text) {
    if (fpsText == text) return;
    fpsText = text;
    emit fpsChanged();
}

void RenderSettings::setStatus(const QString& msg) {
    if (statusMessage == msg) return;
    statusMessage = msg;
    emit statusMessageChanged();
}

void RenderSettings::setWireframe(bool enabled) {
    if (m_state.showWireframe == enabled) return;
    m_state.showWireframe = enabled;
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setUseLod(bool enabled) {
    if (m_state.useLod == enabled) return;
    m_state.useLod = enabled;
    m_renderer.markCameraMoving();
    markStateDirty(); emit viewChanged(ChangeFlag::Camera);
}

void RenderSettings::setMsaaSamples(int n) {
    n = (n <= 0) ? 0 : (n <= 2 ? 2 : 4); // ponytail: only 0/2/4 supported; snap odd/stray QML values
    if (msaaSamples == n) return;
    msaaSamples = n;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setScreenshotResolution(int v) {
    v = qBound(0, v, 4);
    if (m_screenshotResolution == v) return;
    m_screenshotResolution = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setScreenshotAASamples(int n) {
    n = (n <= 0) ? 0 : (n <= 2 ? 2 : 4);
    if (m_screenshotAASamples == n) return;
    m_screenshotAASamples = n;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::toggleSurface(bool visible) {
    if (m_state.showSurface == visible) return;
    m_state.showSurface = visible;
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::snapToOrthoView(int axis) {
    snapToPresetAnimated(axis);
}

void RenderSettings::snapToAxisView(int axis, bool flip) {
    snapToPresetAnimated(flip ? (axis * 2 + 1) : (axis * 2));
}

void RenderSettings::snapGizmoAxis(int axis) {
    if (axis < 0 || axis > 5) return;
    const int a = axis / 2;
    static const glm::dvec3 units[3] = { {1,0,0}, {0,1,0}, {0,0,1} };
    const glm::dvec3 d = glm::normalize(m_state.camera.position - m_state.camera.focalPoint);
    glm::dvec3 ad = glm::abs(d);
    int ai = 0;
    double maxc = ad.x;
    if (ad.y > maxc) { maxc = ad.y; ai = 1; }
    if (ad.z > maxc) { maxc = ad.z; ai = 2; }
    double comp = (ai == 0) ? d.x : (ai == 1) ? d.y : d.z;
    int currentFace = ai * 2 + (comp < 0 ? 1 : 0);
    int target = (axis == currentFace) ? (axis ^ 1) : axis;
    snapToAxisView(target / 2, (target % 2) == 1);
}

// ---------------------------------------------------------------------------
// Animated camera transitions (fly-to-face)
//
// Snap paths hand the target pose to beginCameraTransition(); a 16 ms timer
// interpolates over ~400 ms with cubic ease-in-out. Each tick mirrors exactly
// what one mouse-move orbit step does (mutate m_state.camera,
// markCameraMoving, markStateDirty, emit viewChanged(Camera)), so LOD motion
// handling and repaint scheduling are indistinguishable from a hand orbit.
// Manual camera input calls cancelCameraTransition() first — no tug-of-war.
// ---------------------------------------------------------------------------
namespace {
constexpr double kCamAnimMs = 400.0;
}

void RenderSettings::snapToPresetAnimated(int preset) {
    Camera probe = m_state.camera;          // pure math on a copy
    probe.snapToOrthoView(preset);
    const CameraPose to{ probe.position, probe.focalPoint, probe.viewUp };
    const CameraPose from{ m_state.camera.position, m_state.camera.focalPoint, m_state.camera.viewUp };
    constexpr double kEps = 1e-12;
    if (glm::length(from.pos - to.pos) < kEps
        && glm::length(from.focal - to.focal) < kEps
        && glm::length(from.up - to.up) < kEps) {
        return;  // already on that face
    }
    beginCameraTransition(to);
}

void RenderSettings::beginCameraTransition(const CameraPose& to) {
    // Retargeting mid-flight starts from wherever the camera is right now.
    m_camAnimFrom = CameraPose{ m_state.camera.position, m_state.camera.focalPoint, m_state.camera.viewUp };
    m_camAnimTo = to;
    m_camAnimating = true;
    m_camAnimClock.restart();
    if (!m_camAnimTimer->isActive()) m_camAnimTimer->start();
}

void RenderSettings::cancelCameraTransition() {
    if (!m_camAnimating) return;
    m_camAnimating = false;
    m_camAnimTimer->stop();
}

void RenderSettings::schedulePostMotionRepaint() {
    // Mirrors ViewportWidget::mouseReleaseEvent's post-motion redraw. The LOD
    // debounce (0.14 s) must expire, then one frame clears the moving flag and
    // presents the full-resolution swap. Guarded: if a newer transition (or a
    // manual drag) is running when this fires, that path owns recovery.
    QTimer::singleShot(RenderConfig::defaults().postMotionRedrawMs, this, [this]() {
        if (!m_camAnimating) {
            markStateDirty();
            emit viewChanged(ChangeFlag::Camera);
        }
    });
}

void RenderSettings::tickCameraTransition() {
    if (!m_camAnimating) { m_camAnimTimer->stop(); return; }

    const double elapsed = static_cast<double>(m_camAnimClock.elapsed());
    const bool done = elapsed >= kCamAnimMs;
    // Land bit-exact on the requested pose rather than on the last sample.
    const CameraPose p = done ? m_camAnimTo
                              : interpolatePose(m_camAnimFrom, m_camAnimTo,
                                                easeInOutCubic(elapsed / kCamAnimMs));
    m_state.camera.position = p.pos;
    m_state.camera.focalPoint = p.focal;
    m_state.camera.viewUp = glm::normalize(p.up);
    m_state.camera.orthogonalizeViewUp();
    if (done) {
        m_camAnimating = false;
        m_camAnimTimer->stop();
        schedulePostMotionRepaint();
    }
    m_renderer.markCameraMoving();
    markStateDirty();
    emit viewChanged(ChangeFlag::Camera);
}

// Target pose for "reset camera": world-center focal point, fit-all distance,
// classic CAD isometric vantage — camera in the (+X,+Y,+Z) corner so all three
// axis faces read equally, world +Y kept screen-up (matches the historical
// default view's orientation). Computed entirely on a probe copy so callers can
// diff it against the live camera; only the distance/maxDistance guards are
// written through immediately — they are clamps consumed by dolly, not
// interpolated visual state, and manual input during a flight cancels anyway.
CameraPose RenderSettings::computeFitAllIsoPose() {
    Camera probe = m_state.camera;
    probe.focalPoint = glm::dvec3(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);

    const double dx = m_state.worldMaxX - m_state.worldMinX;
    const double dy = m_state.worldMaxY - m_state.worldMinY;
    const double dz = m_state.worldMaxZ - m_state.worldMinZ;
    const double diag = std::sqrt(dx * dx + dy * dy + dz * dz);
    const double fitRadius = diag * 0.5;

    const double fov = glm::radians(45.0);
    double dist = fitRadius / std::tan(fov * 0.5);
    dist *= RenderConfig::defaults().cameraFitMultiplier;
    probe.distance = dist < 1.0 ? 1.0 : dist;
    probe.maxDistance = std::max(1000.0, probe.distance * 50.0);

    const glm::dvec3 isoDir = glm::normalize(glm::dvec3(1.0, 1.0, 1.0));
    probe.position = probe.focalPoint + isoDir * probe.distance;
    probe.viewUp = glm::dvec3(0.0, 1.0, 0.0);
    probe.orthogonalizeViewUp();

    m_state.camera.distance = probe.distance;
    m_state.camera.maxDistance = probe.maxDistance;

    return { probe.position, probe.focalPoint, probe.viewUp };
}

// User-facing reset (menu, button, quick-bar, R key): flies smoothly to the
// isometric fit-all pose. Retargeting mid-flight starts from the current pose.
void RenderSettings::resetCamera() {
    // Capture the start FIRST — computeFitAllIsoPose writes the dolly guards
    // into the live camera, and the from/to diff below is what decides
    // whether a transition runs at all.
    const CameraPose from{ m_state.camera.position, m_state.camera.focalPoint, m_state.camera.viewUp };
    const CameraPose to = computeFitAllIsoPose();
    constexpr double kEps = 1e-12;
    if (glm::length(from.pos - to.pos) < kEps
        && glm::length(from.focal - to.focal) < kEps
        && glm::length(from.up - to.up) < kEps) {
        return;  // already framed
    }
    beginCameraTransition(to);
}

// Instant variant for contexts where a swoosh would be wrong — notably the
// mesh-load path, where the data itself changed and the user expects a fresh,
// immediate framing rather than a 400 ms glide from the previous model's view.
void RenderSettings::resetCameraInstant() {
    const CameraPose p = computeFitAllIsoPose();
    m_state.camera.position = p.pos;
    m_state.camera.focalPoint = p.focal;
    m_state.camera.viewUp = p.up;
    m_renderer.markCameraMoving();
    markStateDirty(); emit viewChanged(ChangeFlag::Camera);
    schedulePostMotionRepaint();  // same LOD-recovery need as any motion burst
}

void RenderSettings::loadRecentFromSettings() {
    m_core.loadRecent();
    syncRecentView();
}

void RenderSettings::saveRecentToSettings() const {
    m_core.saveRecent();
}

void RenderSettings::clearRecentFiles() {
    m_core.clearRecent();
    syncRecentView();
}

void RenderSettings::addRecentFile(const QString& filePath) {
    m_core.addRecent(filePath.toStdString());
    syncRecentView();
}

void RenderSettings::syncRecentView() {
    recentFiles.clear();
    for (const std::string& p : m_core.recentFiles())
        recentFiles << QString::fromStdString(p);
}

const std::vector<RenderSettings::StateEntry>& RenderSettings::persistenceTable() {
    static const std::vector<StateEntry> table = [] {
        std::vector<StateEntry> t;
        auto add = [&t](const char* key,
                        std::function<QVariant(const RenderSettings&)> get,
                        std::function<void(RenderSettings&, const QVariant&)> set) {
            t.push_back({key, std::move(get), std::move(set)});
        };
        // float members
        add("matSpecular",         [](const RenderSettings& r) { return QVariant(r.m_state.lighting.matSpecular); },         [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.matSpecular = v.toFloat(); });
        add("matRoughness",        [](const RenderSettings& r) { return QVariant(r.m_state.lighting.matRoughness); },        [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.matRoughness = v.toFloat(); });
        add("matMetallic",         [](const RenderSettings& r) { return QVariant(r.m_state.lighting.matMetallic); },         [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.matMetallic = v.toFloat(); });
        add("lightKeyIntensity",   [](const RenderSettings& r) { return QVariant(r.m_state.lighting.lightKeyIntensity); },   [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.lightKeyIntensity = v.toFloat(); });
        add("lightWarm",           [](const RenderSettings& r) { return QVariant(r.m_state.lighting.lightWarm); },           [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.lightWarm = v.toFloat(); });
        add("volumeStepSize",      [](const RenderSettings& r) { return QVariant(r.m_state.volumeStepSize); },               [](RenderSettings& r, const QVariant& v) { r.m_state.volumeStepSize = v.toFloat(); });
        add("volumeOpacity",       [](const RenderSettings& r) { return QVariant(r.m_state.volumeOpacity); },                [](RenderSettings& r, const QVariant& v) { r.m_state.volumeOpacity = v.toFloat(); });
        add("slicePlanePosX",        [](const RenderSettings& r) { return QVariant(r.m_state.slicePlanePos[0]); },              [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlanePos[0] = v.toFloat(); });
        add("slicePlanePosY",        [](const RenderSettings& r) { return QVariant(r.m_state.slicePlanePos[1]); },              [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlanePos[1] = v.toFloat(); });
        add("slicePlanePosZ",        [](const RenderSettings& r) { return QVariant(r.m_state.slicePlanePos[2]); },              [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlanePos[2] = v.toFloat(); });
        auto addVec3 = [&](const char* kx, const char* ky, const char* kz, int i, bool origin) {
            add(kx, [i,origin](const RenderSettings& r){ const auto& v = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; return QVariant(v.x); },
                [i,origin](RenderSettings& r, const QVariant& v){ auto& vec = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; vec.x = v.toFloat(); });
            add(ky, [i,origin](const RenderSettings& r){ const auto& v = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; return QVariant(v.y); },
                [i,origin](RenderSettings& r, const QVariant& v){ auto& vec = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; vec.y = v.toFloat(); });
            add(kz, [i,origin](const RenderSettings& r){ const auto& v = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; return QVariant(v.z); },
                [i,origin](RenderSettings& r, const QVariant& v){ auto& vec = origin ? r.m_state.slicePlaneOrigin[i] : r.m_state.slicePlaneNormal[i]; vec.z = v.toFloat(); });
        };
        addVec3("slicePlaneOrigin0X","slicePlaneOrigin0Y","slicePlaneOrigin0Z",0,true);
        addVec3("slicePlaneOrigin1X","slicePlaneOrigin1Y","slicePlaneOrigin1Z",1,true);
        addVec3("slicePlaneOrigin2X","slicePlaneOrigin2Y","slicePlaneOrigin2Z",2,true);
        addVec3("slicePlaneNormal0X","slicePlaneNormal0Y","slicePlaneNormal0Z",0,false);
        addVec3("slicePlaneNormal1X","slicePlaneNormal1Y","slicePlaneNormal1Z",1,false);
        addVec3("slicePlaneNormal2X","slicePlaneNormal2Y","slicePlaneNormal2Z",2,false);
        add("slicePlaneOpacityX",    [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneOpacity[0]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneOpacity[0] = v.toFloat(); });
        add("slicePlaneOpacityY",    [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneOpacity[1]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneOpacity[1] = v.toFloat(); });
        add("slicePlaneOpacityZ",    [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneOpacity[2]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneOpacity[2] = v.toFloat(); });
        add("vectorScale",         [](const RenderSettings& r) { return QVariant(r.m_state.vectorScale); },                  [](RenderSettings& r, const QVariant& v) { r.m_state.vectorScale = v.toFloat(); });
        add("colorbarFontFamily",  [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_state.colorbarFontFamily)); },   [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarFontFamily = v.toString().toStdString(); });
        add("colorbarFontBold",    [](const RenderSettings& r) { return QVariant(r.m_state.colorbarFontBold); },     [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarFontBold = v.toBool(); });
        add("colorbarFontItalic",  [](const RenderSettings& r) { return QVariant(r.m_state.colorbarFontItalic); },    [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarFontItalic = v.toBool(); });
        add("colorbarFontScale",   [](const RenderSettings& r) { return QVariant(r.m_state.colorbarFontScale); },            [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarFontScale = v.toFloat(); });
        add("colorbarTickFontScale", [](const RenderSettings& r) { return QVariant(r.m_state.colorbarTickFontScale); },       [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarTickFontScale = v.toFloat(); });
        add("colorbarLengthScale", [](const RenderSettings& r) { return QVariant(r.m_state.colorbarLengthScale); },          [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarLengthScale = v.toFloat(); });
        add("colorbarThicknessScale", [](const RenderSettings& r) { return QVariant(r.m_state.colorbarThicknessScale); },    [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarThicknessScale = v.toFloat(); });
        add("colorbarPanelOpacity",[](const RenderSettings& r) { return QVariant(r.m_state.colorbarPanelOpacity); },         [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarPanelOpacity = v.toFloat(); });
        // bool members
        add("lightKitEnabled",     [](const RenderSettings& r) { return QVariant(r.m_state.lighting.lightKitEnabled); },     [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.lightKitEnabled = v.toBool(); });
        add("colormapReversed",    [](const RenderSettings& r) { return QVariant(r.m_state.colormapReversed); },              [](RenderSettings& r, const QVariant& v) { r.m_state.colormapReversed = v.toBool(); });
        add("meshUseScalarColor",  [](const RenderSettings& r) { return QVariant(r.m_state.meshUseScalarColor); },            [](RenderSettings& r, const QVariant& v) { r.m_state.meshUseScalarColor = v.toBool(); });
        add("showVolume",          [](const RenderSettings& r) { return QVariant(r.m_state.showVolume); },                    [](RenderSettings& r, const QVariant& v) { r.m_state.showVolume = v.toBool(); });
        add("volumeUseColormap",   [](const RenderSettings& r) { return QVariant(r.m_state.volumeUseColormap); },             [](RenderSettings& r, const QVariant& v) { r.m_state.volumeUseColormap = v.toBool(); });
        add("volumeColormapReversed", [](const RenderSettings& r) { return QVariant(r.m_state.volumeColormapReversed); },     [](RenderSettings& r, const QVariant& v) { r.m_state.volumeColormapReversed = v.toBool(); });
        add("slicePlaneEnabledX",   [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneEnabled[0]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneEnabled[0] = v.toBool(); });
        add("slicePlaneEnabledY",   [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneEnabled[1]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneEnabled[1] = v.toBool(); });
        add("slicePlaneEnabledZ",   [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneEnabled[2]); },          [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneEnabled[2] = v.toBool(); });
        add("slicePlaneShowColorbarX", [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneShowColorbar[0]); },  [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneShowColorbar[0] = v.toBool(); });
        add("slicePlaneShowColorbarY", [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneShowColorbar[1]); },  [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneShowColorbar[1] = v.toBool(); });
        add("slicePlaneShowColorbarZ", [](const RenderSettings& r) { return QVariant(r.m_state.slicePlaneShowColorbar[2]); },  [](RenderSettings& r, const QVariant& v) { r.m_state.slicePlaneShowColorbar[2] = v.toBool(); });
        add("sliceScalarNameX", [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_state.sliceScalarName[0])); }, [](RenderSettings& r, const QVariant& v) { r.m_state.sliceScalarName[0] = v.toString().toStdString(); });
        add("sliceScalarNameY", [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_state.sliceScalarName[1])); }, [](RenderSettings& r, const QVariant& v) { r.m_state.sliceScalarName[1] = v.toString().toStdString(); });
        add("sliceScalarNameZ", [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_state.sliceScalarName[2])); }, [](RenderSettings& r, const QVariant& v) { r.m_state.sliceScalarName[2] = v.toString().toStdString(); });
        add("volumeSliceUseColormap", [](const RenderSettings& r) { return QVariant(r.m_state.volumeSliceUseColormap); },     [](RenderSettings& r, const QVariant& v) { r.m_state.volumeSliceUseColormap = v.toBool(); });
        add("volumeSliceColormapReversed", [](const RenderSettings& r) { return QVariant(r.m_state.volumeSliceColormapReversed); }, [](RenderSettings& r, const QVariant& v) { r.m_state.volumeSliceColormapReversed = v.toBool(); });
        add("vectorScaleByMagnitude", [](const RenderSettings& r) { return QVariant(r.m_state.vectorScaleByMagnitude); },     [](RenderSettings& r, const QVariant& v) { r.m_state.vectorScaleByMagnitude = v.toBool(); });
        add("flatShading",         [](const RenderSettings& r) { return QVariant(r.m_state.flatShading); },                   [](RenderSettings& r, const QVariant& v) { r.m_state.flatShading = v.toBool(); });
        add("colorbarPanelEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.colorbarPanelEnabled); },         [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarPanelEnabled = v.toBool(); });
        add("colorbarShowAnnotation", [](const RenderSettings& r) { return QVariant(r.m_state.colorbarShowAnnotation); },     [](RenderSettings& r, const QVariant& v) { r.m_state.colorbarShowAnnotation = v.toBool(); });
        add("filterEnabled",       [](const RenderSettings& r) { return QVariant(r.m_state.filterEnabled); },                 [](RenderSettings& r, const QVariant& v) { r.m_state.filterEnabled = v.toBool(); });
        add("quickBarCollapsed",   [](const RenderSettings& r) { return QVariant(r.quickBarCollapsed); },                     [](RenderSettings& r, const QVariant& v) { r.quickBarCollapsed = v.toBool(); });
        add("showGizmo",           [](const RenderSettings& r) { return QVariant(r.m_state.showGizmo); },                     [](RenderSettings& r, const QVariant& v) { r.m_state.showGizmo = v.toBool(); });
        add("showGizmoNegative", [](const RenderSettings& r) { return QVariant(r.m_state.showGizmoNegative); },            [](RenderSettings& r, const QVariant& v) { r.m_state.showGizmoNegative = v.toBool(); });
        add("showBounds",          [](const RenderSettings& r) { return QVariant(r.m_state.showBounds); },                    [](RenderSettings& r, const QVariant& v) { r.m_state.showBounds = v.toBool(); });
        add("showLightMarkers",    [](const RenderSettings& r) { return QVariant(r.m_state.lighting.showLightMarkers); },     [](RenderSettings& r, const QVariant& v) { r.m_state.lighting.showLightMarkers = v.toBool(); });
        add("colorRangeOverrideEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.colorRangeOverrideEnabled); }, [](RenderSettings& r, const QVariant& v) { r.m_state.colorRangeOverrideEnabled = v.toBool(); });
        add("volumeColorRangeOverrideEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.volumeColorRangeOverrideEnabled); }, [](RenderSettings& r, const QVariant& v) { r.m_state.volumeColorRangeOverrideEnabled = v.toBool(); });
        add("sliceColorRangeOverrideEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.sliceColorRangeOverrideEnabled); }, [](RenderSettings& r, const QVariant& v) { r.m_state.sliceColorRangeOverrideEnabled = v.toBool(); });
        add("glyphMagRangeOverrideEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.glyphMagRangeOverrideEnabled); }, [](RenderSettings& r, const QVariant& v) { r.m_state.glyphMagRangeOverrideEnabled = v.toBool(); });
        add("streamlineMagRangeOverrideEnabled", [](const RenderSettings& r) { return QVariant(r.m_state.streamlineMagRangeOverrideEnabled); }, [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineMagRangeOverrideEnabled = v.toBool(); });
        // int members
        add("colormapChoice",      [](const RenderSettings& r) { return QVariant(r.m_state.colormapChoice); },                [](RenderSettings& r, const QVariant& v) { r.m_state.colormapChoice = v.toInt(); });
        add("gizmoCorner",         [](const RenderSettings& r) { return QVariant(r.m_state.gizmoCorner); },                   [](RenderSettings& r, const QVariant& v) { r.m_state.gizmoCorner = v.toInt(); });
        add("gizmoSizeChoice",     [](const RenderSettings& r) { return QVariant(r.m_state.gizmoSizeChoice); },               [](RenderSettings& r, const QVariant& v) { r.m_state.gizmoSizeChoice = v.toInt(); });
        add("colorRangeLo",        [](const RenderSettings& r) { return QVariant(r.m_state.colorRangeLo); },                  [](RenderSettings& r, const QVariant& v) { r.m_state.colorRangeLo = v.toFloat(); });
        add("colorRangeHi",        [](const RenderSettings& r) { return QVariant(r.m_state.colorRangeHi); },                  [](RenderSettings& r, const QVariant& v) { r.m_state.colorRangeHi = v.toFloat(); });
        add("volumeColorRangeLo",  [](const RenderSettings& r) { return QVariant(r.m_state.volumeColorRangeLo); },            [](RenderSettings& r, const QVariant& v) { r.m_state.volumeColorRangeLo = v.toFloat(); });
        add("volumeColorRangeHi",  [](const RenderSettings& r) { return QVariant(r.m_state.volumeColorRangeHi); },            [](RenderSettings& r, const QVariant& v) { r.m_state.volumeColorRangeHi = v.toFloat(); });
        add("sliceColorRangeLo",   [](const RenderSettings& r) { return QVariant(r.m_state.sliceColorRangeLo); },             [](RenderSettings& r, const QVariant& v) { r.m_state.sliceColorRangeLo = v.toFloat(); });
        add("sliceColorRangeHi",   [](const RenderSettings& r) { return QVariant(r.m_state.sliceColorRangeHi); },             [](RenderSettings& r, const QVariant& v) { r.m_state.sliceColorRangeHi = v.toFloat(); });
        add("glyphMagRangeLo",     [](const RenderSettings& r) { return QVariant(r.m_state.glyphMagRangeLo); },               [](RenderSettings& r, const QVariant& v) { r.m_state.glyphMagRangeLo = v.toFloat(); });
        add("glyphMagRangeHi",     [](const RenderSettings& r) { return QVariant(r.m_state.glyphMagRangeHi); },               [](RenderSettings& r, const QVariant& v) { r.m_state.glyphMagRangeHi = v.toFloat(); });
        add("glyphCompRangeOverrideEnabledX", [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeOverrideEnabled[0]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeOverrideEnabled[0] = v.toBool(); });
        add("glyphCompRangeOverrideEnabledY", [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeOverrideEnabled[1]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeOverrideEnabled[1] = v.toBool(); });
        add("glyphCompRangeOverrideEnabledZ", [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeOverrideEnabled[2]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeOverrideEnabled[2] = v.toBool(); });
        add("glyphCompRangeLoX",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeLo[0]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeLo[0] = v.toFloat(); });
        add("glyphCompRangeHiX",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeHi[0]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeHi[0] = v.toFloat(); });
        add("glyphCompRangeLoY",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeLo[1]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeLo[1] = v.toFloat(); });
        add("glyphCompRangeHiY",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeHi[1]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeHi[1] = v.toFloat(); });
        add("glyphCompRangeLoZ",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeLo[2]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeLo[2] = v.toFloat(); });
        add("glyphCompRangeHiZ",   [](const RenderSettings& r) { return QVariant(r.m_state.glyphCompRangeHi[2]); },            [](RenderSettings& r, const QVariant& v) { r.m_state.glyphCompRangeHi[2] = v.toFloat(); });
        add("streamlineMagRangeLo",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineMagRangeLo); },          [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineMagRangeLo = v.toFloat(); });
        add("streamlineMagRangeHi",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineMagRangeHi); },          [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineMagRangeHi = v.toFloat(); });
        add("streamlineColorMode",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineColorMode); },            [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineColorMode = v.toInt(); });
        add("streamlineCompRangeOverrideEnabledX", [](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeOverrideEnabled[0]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeOverrideEnabled[0] = v.toBool(); });
        add("streamlineCompRangeOverrideEnabledY", [](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeOverrideEnabled[1]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeOverrideEnabled[1] = v.toBool(); });
        add("streamlineCompRangeOverrideEnabledZ", [](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeOverrideEnabled[2]); }, [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeOverrideEnabled[2] = v.toBool(); });
        add("streamlineCompRangeLoX",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeLo[0]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeLo[0] = v.toFloat(); });
        add("streamlineCompRangeHiX",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeHi[0]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeHi[0] = v.toFloat(); });
        add("streamlineCompRangeLoY",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeLo[1]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeLo[1] = v.toFloat(); });
        add("streamlineCompRangeHiY",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeHi[1]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeHi[1] = v.toFloat(); });
        add("streamlineCompRangeLoZ",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeLo[2]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeLo[2] = v.toFloat(); });
        add("streamlineCompRangeHiZ",[](const RenderSettings& r) { return QVariant(r.m_state.streamlineCompRangeHi[2]); },           [](RenderSettings& r, const QVariant& v) { r.m_state.streamlineCompRangeHi[2] = v.toFloat(); });
        add("volumeColormapChoice",[](const RenderSettings& r) { return QVariant(r.m_state.volumeColormapChoice); },          [](RenderSettings& r, const QVariant& v) { r.m_state.volumeColormapChoice = v.toInt(); });
        add("volumeSliceColormapChoice", [](const RenderSettings& r) { return QVariant(r.m_state.volumeSliceColormapChoice); }, [](RenderSettings& r, const QVariant& v) { r.m_state.volumeSliceColormapChoice = v.toInt(); });
        add("vectorPlacement",     [](const RenderSettings& r) { return QVariant(r.m_state.vectorPlacement); },               [](RenderSettings& r, const QVariant& v) { r.m_state.vectorPlacement = std::clamp(v.toInt(), 0, 1); });
        add("isosurfacePlacement", [](const RenderSettings& r) { return QVariant(r.m_state.isosurfacePlacement); },           [](RenderSettings& r, const QVariant& v) { r.m_state.isosurfacePlacement = std::clamp(v.toInt(), 0, 1); });
        add("scalarPlacement",     [](const RenderSettings& r) { return QVariant(r.m_state.scalarPlacement); },               [](RenderSettings& r, const QVariant& v) { r.m_state.scalarPlacement = std::clamp(v.toInt(), 0, 1); });
        add("probeFormat",         [](const RenderSettings& r) { return QVariant(r.m_state.probeFormat); },                   [](RenderSettings& r, const QVariant& v) { r.m_state.probeFormat = std::clamp(v.toInt(), 0, 2); });
        add("probePlacement",      [](const RenderSettings& r) { return QVariant(r.m_state.probePlacement); },                [](RenderSettings& r, const QVariant& v) { r.m_state.probePlacement = std::clamp(v.toInt(), 0, 1); });
        add("vectorVisMode",       [](const RenderSettings& r) { return QVariant(r.m_state.vectorVisMode); },                 [](RenderSettings& r, const QVariant& v) { r.m_state.vectorVisMode = std::clamp(v.toInt(), 0, 2); });
        add("licSteps",            [](const RenderSettings& r) { return QVariant(r.m_state.licSteps); },                      [](RenderSettings& r, const QVariant& v) { r.setLicSteps(v.toInt()); });
        add("licStepSize",         [](const RenderSettings& r) { return QVariant(static_cast<double>(r.m_state.licStepSize)); }, [](RenderSettings& r, const QVariant& v) {
            double val = v.toDouble();
            // Migrate old fraction-of-diagonal values (< 0.5) to screen pixels.
            if (val > 0.0 && val < 0.5) val *= 400.0;
            r.setLicStepSize(val);
        });
        add("licNoiseFreq",        [](const RenderSettings& r) { return QVariant(static_cast<double>(r.m_state.licNoiseFreq)); }, [](RenderSettings& r, const QVariant& v) { r.setLicNoiseFreq(v.toDouble()); });
        add("licNoiseGrain",       [](const RenderSettings& r) { return QVariant(r.m_state.licNoiseGrain); },                 [](RenderSettings& r, const QVariant& v) { r.setLicNoiseGrain(v.toInt()); });
        add("licEnhanced",         [](const RenderSettings& r) { return QVariant(r.m_state.licEnhanced); },                  [](RenderSettings& r, const QVariant& v) { r.setLicEnhanced(v.toBool()); });
        add("licOnly",             [](const RenderSettings& r) { return QVariant(r.m_state.licOnly); },                          [](RenderSettings& r, const QVariant& v) { r.setLicOnly(v.toBool()); });
        add("maxPeelLayers",       [](const RenderSettings& r) { return QVariant(r.m_state.maxPeelLayers); },                 [](RenderSettings& r, const QVariant& v) { r.setMaxPeelLayers(v.toInt()); });
        add("postVelocitySource",  [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_postVelocitySource)); }, [](RenderSettings& r, const QVariant& v) { r.m_postVelocitySource = v.toString().toStdString(); });
        add("postPressureSource",  [](const RenderSettings& r) { return QVariant(QString::fromStdString(r.m_postPressureSource)); }, [](RenderSettings& r, const QVariant& v) { r.m_postPressureSource = v.toString().toStdString(); });
        add("postWantVorticity",   [](const RenderSettings& r) { return QVariant(r.m_postWantVorticity); },            [](RenderSettings& r, const QVariant& v) { r.m_postWantVorticity = v.toBool(); });
        add("postWantHelicity",    [](const RenderSettings& r) { return QVariant(r.m_postWantHelicity); },             [](RenderSettings& r, const QVariant& v) { r.m_postWantHelicity = v.toBool(); });
        add("postWantQ",           [](const RenderSettings& r) { return QVariant(r.m_postWantQ); },                    [](RenderSettings& r, const QVariant& v) { r.m_postWantQ = v.toBool(); });
        add("postWantGradP",       [](const RenderSettings& r) { return QVariant(r.m_postWantGradP); },                [](RenderSettings& r, const QVariant& v) { r.m_postWantGradP = v.toBool(); });
        add("postAutoReextract",   [](const RenderSettings& r) { return QVariant(r.m_postAutoReextract); },            [](RenderSettings& r, const QVariant& v) { r.m_postAutoReextract = v.toBool(); });
        add("volumeTFEnabled",     [](const RenderSettings& r) { return QVariant(r.m_state.volumeTFEnabled); },              [](RenderSettings& r, const QVariant& v) { r.m_state.volumeTFEnabled = v.toBool(); });
        add("volumeTFCurve",       [](const RenderSettings& r) { return QVariant(QString::fromStdString(tf::serialize(r.m_state.volumeTransferCurve))); }, [](RenderSettings& r, const QVariant& v) { r.m_state.volumeTransferCurve = tf::deserialize(v.toString().toStdString()); });
        add("isovalues",           [](const RenderSettings& r) { QVariantList o; for(float f: r.m_state.isovalues) o<<QVariant((double)f); if(o.isEmpty()) o<<QVariant((double)r.m_state.isovalue); return QVariant(o); }, [](RenderSettings& r, const QVariant& v) { auto l=v.toList(); std::vector<float> out; for(auto &q:l) out.push_back(q.toFloat()); if(!out.empty()){ r.m_state.isovalues=out; r.m_state.isovalue=out.front(); } });
        // Plot monitor display prefs (outside render state; direct assignment
        // on restore, like every other row — no signal per field).
        {
            static const char* const kMonKeys[2][15] = {
                {"plotMon0Log","plotMon0Legend","plotMon0Grid","plotMon0MinorGrid","plotMon0GridOpacity","plotMon0History","plotMon0XAxis","plotMon0AutoY","plotMon0YMin","plotMon0YMax","plotMon0LegendX","plotMon0LegendY","plotMon0AutoX","plotMon0XMin","plotMon0XMax"},
                {"plotMon1Log","plotMon1Legend","plotMon1Grid","plotMon1MinorGrid","plotMon1GridOpacity","plotMon1History","plotMon1XAxis","plotMon1AutoY","plotMon1YMin","plotMon1YMax","plotMon1LegendX","plotMon1LegendY","plotMon1AutoX","plotMon1XMin","plotMon1XMax"}
            };
            for (int i = 0; i < 2; ++i) {
                add(kMonKeys[i][0], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].logScale); },    [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].logScale = v.toBool(); });
                add(kMonKeys[i][1], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].legend); },      [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].legend = v.toBool(); });
                add(kMonKeys[i][2], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].grid); },        [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].grid = v.toBool(); });
                add(kMonKeys[i][3], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].minorGrid); },   [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].minorGrid = v.toBool(); });
                add(kMonKeys[i][4], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].gridOpacity); }, [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].gridOpacity = v.toDouble(); });
                add(kMonKeys[i][5], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].historyWindow); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].historyWindow = v.toInt(); });
                add(kMonKeys[i][6], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].xAxis); },        [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].xAxis = std::clamp(v.toInt(), 0, 1); });
                add(kMonKeys[i][7], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].autoY); },        [i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].autoY = v.toBool(); });
                add(kMonKeys[i][8], [i](const RenderSettings& r){ return QVariant(double(r.m_monDisplay[i].yMin)); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].yMin = v.toFloat(); });
                add(kMonKeys[i][9], [i](const RenderSettings& r){ return QVariant(double(r.m_monDisplay[i].yMax)); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].yMax = v.toFloat(); });
                add(kMonKeys[i][10], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].legendX); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].legendX = std::clamp(v.toDouble(), 0.0, 1.0); });
                add(kMonKeys[i][11], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].legendY); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].legendY = std::clamp(v.toDouble(), 0.0, 1.0); });
                add(kMonKeys[i][12], [i](const RenderSettings& r){ return QVariant(r.m_monDisplay[i].autoX); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].autoX = v.toBool(); });
                add(kMonKeys[i][13], [i](const RenderSettings& r){ return QVariant(double(r.m_monDisplay[i].xMin)); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].xMin = v.toFloat(); });
                add(kMonKeys[i][14], [i](const RenderSettings& r){ return QVariant(double(r.m_monDisplay[i].xMax)); },[i](RenderSettings& r, const QVariant& v){ r.m_monDisplay[i].xMax = v.toFloat(); });
            }
        }
        return t;
    }();
    return table;
}

void RenderSettings::saveStateToSettings() const {
    QSettings s;
    s.beginGroup("state");
    // Camera (3-vector) and background color are stored as QVariantLists.
    s.setValue("camDistance", m_state.camera.distance);
    s.setValue("camFocal", QVariantList{ m_state.camera.focalPoint.x, m_state.camera.focalPoint.y, m_state.camera.focalPoint.z });
    s.setValue("camPos", QVariantList{ m_state.camera.position.x, m_state.camera.position.y, m_state.camera.position.z });
    s.setValue("camUp", QVariantList{ m_state.camera.viewUp.x, m_state.camera.viewUp.y, m_state.camera.viewUp.z });
    s.setValue("bgColor", QVariantList{ m_state.bgColor[0], m_state.bgColor[1], m_state.bgColor[2] });
    s.setValue("textColor", QVariantList{ m_state.textColor[0], m_state.textColor[1], m_state.textColor[2] });
    // Scalar settings, table-driven.
    for (const auto& e : persistenceTable()) s.setValue(e.key, e.get(*this));
    // Dynamic plane-section list (new model). Legacy per-axis keys above are
    // still written so old files keep roundtripping; the list is authoritative.
    s.setValue("planeSectionCount", static_cast<int>(m_state.slicePlanes.size()));
    for (int i = 0; i < static_cast<int>(m_state.slicePlanes.size()); ++i) {
        const PlaneSection& p = m_state.slicePlanes[i];
        const QString base = QString("planeSection/%1").arg(i);
        s.setValue(base + "/enabled", p.enabled);
        s.setValue(base + "/preset", p.preset);
        s.setValue(base + "/originX", p.origin.x);
        s.setValue(base + "/originY", p.origin.y);
        s.setValue(base + "/originZ", p.origin.z);
        s.setValue(base + "/normalX", p.normal.x);
        s.setValue(base + "/normalY", p.normal.y);
        s.setValue(base + "/normalZ", p.normal.z);
        s.setValue(base + "/field", QString::fromStdString(p.field));
        s.setValue(base + "/opacity", p.opacity);
        s.setValue(base + "/showColorbar", p.showColorbar);
    }
    // GUI members with bespoke storage.
    s.setValue("msaaSamples", msaaSamples);
    s.setValue("screenshotResolution", m_screenshotResolution);
    s.setValue("screenshotAASamples", m_screenshotAASamples);
    s.endGroup();
}

void RenderSettings::restoreStateFromSettings() {
    QSettings s;
    if (!s.childGroups().contains("state")) return;
    s.beginGroup("state");
    auto readVec3 = [&](const QString& key, glm::dvec3& out) {
        QVariantList v = s.value(key).toList();
        if (v.size() == 3) out = glm::dvec3(v[0].toDouble(), v[1].toDouble(), v[2].toDouble());
    };
    auto readFColor = [&](const QString& key, float* c) {
        QVariantList v = s.value(key).toList();
        if (v.size() == 3) { c[0] = v[0].toFloat(); c[1] = v[1].toFloat(); c[2] = v[2].toFloat(); }
    };
    if (s.contains("camDistance")) {
        m_state.camera.distance = s.value("camDistance").toDouble();
        readVec3("camFocal", m_state.camera.focalPoint);
        readVec3("camPos", m_state.camera.position);
        readVec3("camUp", m_state.camera.viewUp);
        m_state.camera.maxDistance = std::max(1000.0, m_state.camera.distance * 50.0);
        m_state.camera.orthogonalizeViewUp();
    }
    readFColor("bgColor", m_state.bgColor);
    readFColor("textColor", m_state.textColor);
    // Scalar settings, table-driven. Missing keys keep the constructor default,
    // which already matches the historical restore defaults for the slice
    // colormap fields.
    const bool hasNewPlaneKeys = s.contains("slicePlaneOrigin0X");
    for (const auto& e : persistenceTable())
        if (s.contains(e.key)) e.set(*this, s.value(e.key));
    m_legacySlicePlanesNeedMigration = s.contains("slicePlanePosX") && !hasNewPlaneKeys;
    // Dynamic plane-section list: new keys win over the legacy slots. When a
    // file carries no list keys but has legacy per-axis keys, migrate them
    // into the vector (one entry per legacy axis, preserving each axis's
    // enabled state). Once list keys exist they are authoritative.
    const bool hasListKeys = s.contains("planeSectionCount");
    if (hasListKeys) {
        m_state.slicePlanes.clear();
        int count = s.value("planeSectionCount").toInt();
        count = std::clamp(count, 0, 4096);
        for (int i = 0; i < count; ++i) {
            const QString base = QString("planeSection/%1").arg(i);
            PlaneSection p;
            p.enabled = s.value(base + "/enabled", true).toBool();
            p.preset = s.value(base + "/preset", 0).toInt();
            p.origin.x = s.value(base + "/originX", 0.0).toFloat();
            p.origin.y = s.value(base + "/originY", 0.0).toFloat();
            p.origin.z = s.value(base + "/originZ", 0.0).toFloat();
            p.normal.x = s.value(base + "/normalX", 1.0).toFloat();
            p.normal.y = s.value(base + "/normalY", 0.0).toFloat();
            p.normal.z = s.value(base + "/normalZ", 0.0).toFloat();
            p.field = s.value(base + "/field", "").toString().toStdString();
            p.opacity = s.value(base + "/opacity", 0.35).toFloat();
            p.showColorbar = s.value(base + "/showColorbar", false).toBool();
            m_state.slicePlanes.push_back(p);
        }
        markStateDirty();
    } else if (s.contains("slicePlanePosX") || s.contains("slicePlanePosY")
               || s.contains("slicePlanePosZ") || s.contains("slicePlaneEnabledX")
               || s.contains("slicePlaneEnabledY") || s.contains("slicePlaneEnabledZ")) {
        // Migrate the legacy per-axis slots into the vector (faithful roundtrip;
        // disabled axes stay disabled). The table above already populated the
        // [3] arrays from these same keys.
        for (int axis = 0; axis < 3; ++axis) {
            PlaneSection p;
            p.enabled = m_state.slicePlaneEnabled[axis];
            p.preset = axis;
            p.origin = m_state.slicePlaneOrigin[axis];
            p.normal = m_state.slicePlaneNormal[axis];
            p.field = m_state.sliceScalarName[axis];
            p.opacity = m_state.slicePlaneOpacity[axis];
            p.showColorbar = m_state.slicePlaneShowColorbar[axis];
            m_state.slicePlanes.push_back(p);
        }
        markStateDirty();
    }
    // Keep the per-section scalar-range storage aligned with the section list
    // so rangeChanged() and the draw path can index sliceScalarMin/Max by section.
    m_state.sliceScalarMin.assign(m_state.slicePlanes.size(), 0.0f);
    m_state.sliceScalarMax.assign(m_state.slicePlanes.size(), 1.0f);
    // Sync vectorVisMode ↔ showVectors/showLic for legacy settings that stored
    // the two bools directly. New path stores vectorVisMode.
    if (!s.contains("vectorVisMode")) {
        bool hasOldVectors = s.contains("showVectors");
        bool hasOldLic = s.contains("showLic");
        if (hasOldVectors || hasOldLic) {
            bool sv = hasOldVectors ? s.value("showVectors").toBool() : m_state.showVectors;
            bool sl = hasOldLic ? s.value("showLic").toBool() : m_state.showLic;
            if (sl) m_state.vectorVisMode = 2;
            else if (sv) m_state.vectorVisMode = 1;
            else m_state.vectorVisMode = 0;
        }
    }
    m_state.vectorVisMode = std::clamp(m_state.vectorVisMode, 0, 2);
    m_state.vectorPlacement = std::clamp(m_state.vectorPlacement, 0, 1);
    m_state.isosurfacePlacement = std::clamp(m_state.isosurfacePlacement, 0, 1);
    m_state.scalarPlacement = std::clamp(m_state.scalarPlacement, 0, 1);
    m_state.probeFormat = std::clamp(m_state.probeFormat, 0, 2);
    m_state.probePlacement = std::clamp(m_state.probePlacement, 0, 1);
    m_isoController.setPlacement(m_state.isosurfacePlacement);
    if (!m_state.isovalues.empty()) {
        auto [lo,hi] = isosurfaceFieldRange();
        // if no mesh yet, clamp will be 0-1; still set
        m_isoController.setIsovalues(m_state.isovalues, lo, hi);
    }
    tf::normalize(m_state.volumeTransferCurve);
    m_state.showVectors = (m_state.vectorVisMode == 1);
    m_state.showLic = (m_state.vectorVisMode == 2);
    // GUI members with bespoke validation.
    if (s.contains("msaaSamples")) {
        const int n = s.value("msaaSamples").toInt();
        msaaSamples = (n <= 0) ? 0 : (n <= 2 ? 2 : 4);
    }
    if (s.contains("screenshotResolution")) {
        m_screenshotResolution = qBound(0, s.value("screenshotResolution").toInt(), 4);
    }
    if (s.contains("screenshotAASamples")) {
        const int n = s.value("screenshotAASamples").toInt();
        m_screenshotAASamples = (n <= 0) ? 0 : (n <= 2 ? 2 : 4);
    }
    s.endGroup();
}

void RenderSettings::loadMesh(const QString& filePath) {
    if (filePath.isEmpty()) return;
    std::string stdPath = filePath.toStdString();
    if (stdPath.rfind("file:///", 0) == 0) stdPath = stdPath.substr(8);
    else if (stdPath.rfind("file://", 0) == 0) stdPath = stdPath.substr(7);

    // PVD collections are time sequences, not single meshes — they are routed
    // to AnimationController, which streams frames through onAnimationFrame().
    const QFileInfo pvdInfo(QString::fromStdString(stdPath));
    if (pvdInfo.suffix().compare(QLatin1String("pvd"), Qt::CaseInsensitive) == 0) {
        m_animSequenceActive = false; // fresh sequence re-initializes ranges
        addRecentFile(QString::fromStdString(stdPath));
        setStatus(QString("Loading animation %1…").arg(pvdInfo.fileName()));
        m_animController.loadPvd(stdPath);
        return;
    }

    // A plain mesh replaces any running animation.
    m_animController.clear();
    m_animSequenceActive = false;

    // Parse OFF the GUI thread so heavy mesh files never block the UI.
    // The parse produces a RenderMesh that we wrap in an immutable shared_ptr;
    // no per-vertex array is copied on the GUI thread. The QFutureWatcher's
    // finished() runs on the GUI thread and does the bookkeeping below.
    if (m_meshWatcher.isRunning()) {
        m_meshWatcher.cancel();
    }
    const uint64_t token = ++m_loadToken;
    auto taskToken = std::make_shared<std::atomic<uint64_t>>(token);
    m_taskToken = taskToken;
    // Chain load → analyze so the main thread can show progressive status.
    // Each phase runs off-thread; the continuation starts automatically when parsing completes.
    auto loadFuture = QtConcurrent::run([stdPath]() { return loadMeshFile(stdPath); });
    auto resultFuture = loadFuture.then([taskToken, token](RenderMesh loaded) -> MeshLoadResult {
        taskToken->store(token); // mark this task's generation on completion
        MeshLoadResult res;
        res.mesh = std::make_shared<const RenderMesh>(std::move(loaded));
        res.quality = analyzeMeshQuality(*res.mesh);
        return res;
    });
    m_loadingPath = stdPath;
    m_meshWatcher.setFuture(resultFuture);
    setStatus(QString("Loading %1…").arg(QString::fromStdString(stdPath)));
}

void RenderSettings::onMeshParsed() {
    // Ignore results from a cancelled or superseded load. A newer loadMesh()
    // increments m_loadToken; if this task's generation no longer matches, drop it
    // so it cannot clobber state or report a false "could not load" error.
    if (!m_taskToken || m_taskToken->load() != m_loadToken) return;
    // loadMeshFile() throws for unsupported formats. The exception is stored
    // in the QFuture and rethrown here on the GUI thread — catching it here
    // is the difference between a status message and a terminated process.
    MeshLoadResult res;
    try {
        res = m_meshWatcher.result();
    } catch (const std::exception& e) {
        setStatus(QString("Could not load: %1").arg(QString::fromStdString(e.what())));
        return;
    } catch (...) {
        setStatus("Could not load mesh");
        return;
    }
    std::shared_ptr<const RenderMesh> loaded = res.mesh;
    if (!loaded) return;

    if (loaded->vertices.empty()) {
        setStatus(QString("Could not load: unsupported format or empty file"));
        return;
    }

    // New mesh invalidates any previous post-proc snapshot (different grid).
    clearPostFields();

    // The single heavy CPU payload now lives in m_meshData.loadedMesh (shared, immutable).
    m_meshData.loadedMesh = loaded;

    // Build a LIGHT GUI meta copy: keep only the cheap metadata (names, bounds,
    // active scalar array) so field switches work without the heavy vertex/
    // normal/index/vector payloads. The heavy geometry stays ONLY in m_meshData.loadedMesh
    // (immutable, shared with the renderer); attributes (all scalar/vector field
    // arrays) also stay ONLY in m_meshData.loadedMesh and are read from there on switch.    // Keep only the light metadata copy; geometry and all field payloads stay
    // in m_meshData.loadedMesh (shared with the renderer).
    m_meshData.guiMeta = RenderMesh{};
    m_meshData.guiMeta.scalars = loaded->scalars;
    m_meshData.guiMeta.scalarName = loaded->scalarName;
    m_meshData.guiMeta.availableScalarNames = loaded->availableScalarNames;
    m_meshData.guiMeta.availableVectorNames = loaded->availableVectorNames;
    m_meshData.guiMeta.availableCellVectorNames = loaded->availableCellVectorNames;
    m_meshData.guiMeta.vectorName = loaded->vectorName;
    m_meshData.guiMeta.cellVectorName = loaded->cellVectorName;
    m_meshData.guiMeta.patchNames = loaded->patchNames;
    m_meshData.guiMeta.datasetType = loaded->datasetType;
    m_meshData.guiMeta.fileFormat = loaded->fileFormat;
    m_meshData.guiMeta.sourcePointCount = loaded->sourcePointCount;
    m_meshData.guiMeta.bounds = loaded->bounds;
    m_meshData.guiMeta.hasBounds = loaded->hasBounds;
    m_meshData.guiMeta.gridDimX = loaded->gridDimX;
    m_meshData.guiMeta.gridDimY = loaded->gridDimY;
    m_meshData.guiMeta.gridDimZ = loaded->gridDimZ;
    m_meshData.guiMeta.renderAsPoints = loaded->renderAsPoints;

    m_state.worldMinX = loaded->bounds.minX; m_state.worldMaxX = loaded->bounds.maxX;
    m_state.worldMinY = loaded->bounds.minY; m_state.worldMaxY = loaded->bounds.maxY;
    m_state.worldMinZ = loaded->bounds.minZ; m_state.worldMaxZ = loaded->bounds.maxZ;
    m_state.worldCenterX = loaded->bounds.centerX;
    m_state.worldCenterY = loaded->bounds.centerY;
    m_state.worldCenterZ = loaded->bounds.centerZ;
    m_state.worldRadius  = loaded->bounds.worldRadius;

    QFileInfo fileInfo(QString::fromStdString(m_loadingPath));
    m_meshData.fileName = fileInfo.fileName().toStdString();
    m_meshData.triangleCount = static_cast<int>(loaded->indices.size() / 3);
    m_meshData.pointCount = loaded->sourcePointCount >= 0
        ? loaded->sourcePointCount
        : static_cast<int>(loaded->vertices.size() / 3);
    m_meshData.datasetType = loaded->datasetType;
    m_meshData.meshFormat = loaded->fileFormat;
    m_state.hasMeshLoaded = true;

    // Vector field availability gate for colorbars / UI.
    m_state.meshHasVectors = !loaded->pointVectorsData.empty();
    m_state.meshHasCellVectors = !loaded->cellVectorsData.empty();

    // Auto-adjust vectorPlacement to match the mesh's vector data:
    // - Cell-center placement requires cell vectors; if absent, fall back to vertex.
    // - If only cell vectors exist (no point vectors), use cell-center so glyphs render.
    if (!m_state.meshHasCellVectors && m_state.vectorPlacement == 1) {
        m_state.vectorPlacement = 0;
    } else if (!m_state.meshHasVectors && m_state.meshHasCellVectors) {
        m_state.vectorPlacement = 1;
    }

    if (!m_state.meshHasVectors) {
        m_state.showStreamlines = false;
    }

    // Auto-adjust isosurface placement: Cell Center requires cell scalars.
    bool hasCellScalars = loaded->attributes && !loaded->attributes->cellScalars.empty();
    if (!hasCellScalars && m_state.isosurfacePlacement == 1) {
        m_state.isosurfacePlacement = 0;
        m_isoController.setPlacement(0);
    }

    // Reset per-mesh vector state.
    m_state.showVectors = false;
    m_state.showLic = false;
    m_state.vectorVisMode = 0;
    m_state.showVolume = false;
    m_state.showPlaneSections = false;
    m_state.slicePlaneEnabled[0] = m_state.slicePlaneEnabled[1] = m_state.slicePlaneEnabled[2] = false;
    m_state.vectorColorMode = 1;
    m_state.glyphMagRangeOverrideEnabled = false;
    m_state.glyphMagRangeLo = 0.0f;
    m_state.glyphMagRangeHi = -1.0f;
    for (int i = 0; i < 3; ++i) {
        m_state.glyphCompRangeOverrideEnabled[i] = false;
        m_state.glyphCompRangeLo[i] = 0.0f;
        m_state.glyphCompRangeHi[i] = -1.0f;
    }
    m_state.clipEnabled = false;
    m_state.crinkleClipMode = false;
    m_state.clipEnabledX = m_state.clipEnabledY = m_state.clipEnabledZ = false;
    if (!loaded->vectorName.empty()) {
        m_meshData.guiMeta.vectorName = loaded->vectorName;
        m_state.vectorField = loaded->vectorName;
        m_state.streamlineVectorField = loaded->vectorName;
    } else if (!loaded->cellVectorName.empty()) {
        m_meshData.guiMeta.vectorName = loaded->cellVectorName;
        m_state.vectorField = loaded->cellVectorName;
        m_state.streamlineVectorField = loaded->cellVectorName;
    } else {
        m_meshData.guiMeta.vectorName.clear();
        m_state.vectorField.clear();
        m_state.streamlineVectorField.clear();
    }
    // Default post-proc sources for the new mesh (user can change).
    if (m_postVelocitySource.empty() && !loaded->availableVectorNames.empty())
        m_postVelocitySource = loaded->availableVectorNames.front();
    if (m_postPressureSource.empty() && !loaded->availableScalarNames.empty())
        m_postPressureSource = loaded->availableScalarNames.front();
    markStateDirty(); emit meshDataUpdated();

    if (!loaded->scalars.empty()) {
        m_state.meshHasScalars = true;
        m_state.meshUseScalarColor = false;          // ponytail: don't color on load
        m_state.showScalarColorbar = true;
        m_state.activeScalarName = loaded->scalarName;
// Auto-select placement: Cell Center if active field has cell data (so initial
// colorbar matches the wide range for cell fields like Pressure).
{
    bool hasCell = loaded->attributes && loaded->attributes->cellScalars.find(m_state.activeScalarName) != loaded->attributes->cellScalars.end();
    bool hasPoint = loaded->attributes && loaded->attributes->pointScalars.find(m_state.activeScalarName) != loaded->attributes->pointScalars.end();
    if (hasCell && hasPoint) m_state.scalarPlacement = 1;
    else if (hasCell) m_state.scalarPlacement = 1;
    else m_state.scalarPlacement = 0;
}
        recomputeScalarRange();
        resetFilters(m_state.dataScalarMin, m_state.dataScalarMax);
        resetColorRangeOverride();
        resetVolumeColorRangeOverride();
        resetSliceColorRangeOverride();
        resetGlyphMagRangeOverride();
        resetStreamlineMagRangeOverride();
     } else {
         // No direct scalars — check derived scalars from vectors (velocity [Magnitude] etc.)
        // and post-processed snapshot. This fixes bug where vector-only meshes greyed out Scalar/Slice/Volume.
        bool hasDerived = FieldStore::hasAnyScalar(*loaded, m_state.computed.get());
        if (hasDerived) {
            m_state.meshHasScalars = true;
            m_state.meshUseScalarColor = false;
            m_state.showScalarColorbar = true;
            auto avail = FieldStore::availableScalars(*loaded, m_state.computed.get());
            if (!avail.empty()) {
                if (m_state.activeScalarName.empty() || std::find(avail.begin(), avail.end(), m_state.activeScalarName) == avail.end()) {
                    m_state.activeScalarName = avail.front();
                }
                auto f = FieldStore::resolveScalar(*loaded, {m_state.activeScalarName, FieldStore::Placement::Vertex}, m_state.computed.get());
                if (!f.data) f = FieldStore::resolveScalar(*loaded, {m_state.activeScalarName, FieldStore::Placement::CellCenter}, m_state.computed.get());
                if (f.data) {
                    m_state.dataScalarMin = f.range.min; m_state.dataScalarMax = f.range.max;
                    m_state.scalarMin = f.range.min; m_state.scalarMax = f.range.max;
                    m_state.scalarPlacement = f.isCell ? 1 : 0;
                }
            }
            // Filters restart off at the derived range
            resetFilters(m_state.dataScalarMin, m_state.dataScalarMax);
            resetColorRangeOverride();
            resetVolumeColorRangeOverride();
            resetSliceColorRangeOverride();
            resetGlyphMagRangeOverride();
            resetStreamlineMagRangeOverride();
        } else {
            m_state.meshHasScalars = false;
            m_state.meshUseScalarColor = false;
            m_state.showScalarColorbar = false;
            // For structured grids, surface extraction clears mesh.scalars but point scalars survive in attributes.
            // Use FieldStore deep seam so range logic stays single-source.
            {
                float mn = 0.0f, mx = 1.0f;
                bool have = false;
                if (loaded->attributes && !loaded->attributes->pointScalars.empty()) {
                    const auto& ps = loaded->attributes->pointScalars;
                    auto it = ps.find(loaded->scalarName);
                    if (it == ps.end()) it = ps.begin();
                    if (it != ps.end() && !it->second.empty()) {
                        auto r = FieldStore::computeRange(it->second);
                        mn = r.min; mx = r.max; have = true;
                    }
                }
                if (have) {
                    m_state.dataScalarMin = mn;
                    m_state.dataScalarMax = mx;
                    m_state.scalarMin = mn;
                    m_state.scalarMax = mx;
                } else {
                    m_state.dataScalarMin = 0.0f;
                    m_state.dataScalarMax = 1.0f;
                }
            }
            resetFilters(m_state.dataScalarMin, m_state.dataScalarMax);
            resetColorRangeOverride();
            resetVolumeColorRangeOverride();
            resetSliceColorRangeOverride();
            resetGlyphMagRangeOverride();
            resetStreamlineMagRangeOverride();
        }
    }

    // Line probe is per-mesh — hide and reset to mesh diagonal on new mesh load
    m_state.showLineProbe = false;
    m_state.lineP0 = glm::vec3(m_state.worldMinX, m_state.worldMinY, m_state.worldMinZ);
    m_state.lineP1 = glm::vec3(m_state.worldMaxX, m_state.worldMaxY, m_state.worldMaxZ);
    m_state.showProbe = false;
    m_state.probePos = glm::vec3(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);

    // Isosurface: a fresh mesh starts with the surface off, the contour field
    // defaulted to the surface active scalar, and the threshold centered on
    // THAT field's range. (The ISO mesh is cleared on the render thread by
    // the null handoff in reset().)
    m_state.isosurfaceField = m_state.activeScalarName;
    {
        auto [isoLo, isoHi] = isosurfaceFieldRange();
        m_isoController.reset(isoLo, isoHi);
    }
    m_isoController.setPlacement(m_state.isosurfacePlacement);
    m_isoController.setCurrentMesh(m_meshData.loadedMesh, m_state.isosurfaceField, m_state.isosurfacePlacement);

    resetCameraInstant();

    // Hand the immutable payload to the render thread (shared_ptr, no copy).
    m_renderer.setPendingMesh(m_meshData.loadedMesh);

    // Build the derived voxel grid for an unstructured 3D mesh (asynchronously;
    // the renderer re-scatters the field into it each frame). Plain VTK loads
    // go through this path rather than applyLoadedMesh, so it must be triggered
    // here too.
    m_derivedVolumeController.setCurrentMesh(m_meshData.loadedMesh);

    addRecentFile(QString::fromStdString(m_loadingPath));

    emit meshLoadStateChanged();
    markStateDirty(); emit meshDataUpdated();
    setStatus("");
    saveStateToSettings();
}

void RenderSettings::onAnimationFrame(std::shared_ptr<const RenderMesh> mesh, int frameIndex, double time) {
    if (!mesh || mesh->vertices.empty()) return;

    const bool firstFrame = !m_animSequenceActive;
    m_animSequenceActive = true;

    // LIGHT per-frame publish: swap the geometry payload + metadata, keep the
    // camera, display toggles, field selections, filter window, recent files
    // and quality overlay exactly as the user left them.
    // Capture the PREVIOUS mesh BEFORE overwriting — the topology fast-path
    // below must compare against what the GPU actually holds, not against the
    // frame we just received (a self-compare would always report "unchanged").
    std::shared_ptr<const RenderMesh> prevMesh = m_meshData.loadedMesh;
    m_meshData.loadedMesh = mesh;
    m_meshData.triangleCount = static_cast<int>(mesh->indices.size() / 3);
    m_meshData.pointCount = mesh->sourcePointCount >= 0
        ? mesh->sourcePointCount
        : static_cast<int>(mesh->vertices.size() / 3);
    m_meshData.datasetType = mesh->datasetType;
    m_meshData.meshFormat = mesh->fileFormat;

    // World bounds track the frame (usually constant across a sequence) but
    // the camera is NOT reset — an animation must not yank the view.
    m_state.worldMinX = mesh->bounds.minX; m_state.worldMaxX = mesh->bounds.maxX;
    m_state.worldMinY = mesh->bounds.minY; m_state.worldMaxY = mesh->bounds.maxY;
    m_state.worldMinZ = mesh->bounds.minZ; m_state.worldMaxZ = mesh->bounds.maxZ;
    m_state.worldCenterX = mesh->bounds.centerX;
    m_state.worldCenterY = mesh->bounds.centerY;
    m_state.worldCenterZ = mesh->bounds.centerZ;
    m_state.worldRadius  = mesh->bounds.worldRadius;
    m_state.hasMeshLoaded = true;

    // Vector availability gates (same fixups as onMeshParsed, but preserving
    // show* toggles so playback doesn't switch overlays off every frame).
    m_state.meshHasVectors = !mesh->pointVectorsData.empty();
    m_state.meshHasCellVectors = !mesh->cellVectorsData.empty();

    // Field continuity: keep the user's active scalar/vector when this frame
    // carries it; otherwise fall back to the frame's first available. The
    // snapshot is part of the seam: post-proc fields (vorticity/helicity/Q)
    // live only in m_state.computed, so the continuity check must consult it —
    // without it any snapshot-selected field "resolves" down to a mesh field
    // on every frame and playback silently switches the visualization field.
    const std::string resolvedScalar = FieldStore::resolveActiveScalar(*mesh, m_state.activeScalarName, FieldStore::Placement::Vertex, m_state.computed.get());
    if (!resolvedScalar.empty()) m_state.activeScalarName = resolvedScalar;
    // Iso contour field has its own continuity (independent of surface field).
    const std::string resolvedIso = FieldStore::resolveActiveScalar(*mesh, m_state.isosurfaceField, FieldStore::toPlacement(m_state.isosurfacePlacement), m_state.computed.get());
    if (!resolvedIso.empty()) m_state.isosurfaceField = resolvedIso;
    m_meshData.guiMeta.scalarName = m_state.activeScalarName;
    m_meshData.guiMeta.availableScalarNames = mesh->availableScalarNames;
    m_meshData.guiMeta.availableVectorNames = mesh->availableVectorNames;
    m_meshData.guiMeta.availableCellVectorNames = mesh->availableCellVectorNames;
    if (m_state.meshHasVectors) {
        if (m_state.vectorField.empty()
            || std::find(mesh->availableVectorNames.begin(), mesh->availableVectorNames.end(),
                         m_state.vectorField) == mesh->availableVectorNames.end())
            m_state.vectorField = FieldStore::resolveVectorName(*mesh, "", FieldStore::Placement::Vertex, m_state.computed.get());
        if (m_state.streamlineVectorField.empty()
            || std::find(mesh->availableVectorNames.begin(), mesh->availableVectorNames.end(),
                         m_state.streamlineVectorField) == mesh->availableVectorNames.end())
            m_state.streamlineVectorField = m_state.vectorField;
        m_meshData.guiMeta.vectorName = m_state.vectorField;
    } else if (m_state.meshHasCellVectors) {
        m_meshData.guiMeta.vectorName = mesh->cellVectorName;
    }

    // Scalar range: normalize against the ACTIVE field resolved through the
    // same seam as the GPU payload (FieldResolver::scalarData) — NOT the
    // parser-default mesh->scalars, which desyncs as soon as the user selects
    // another field and knows nothing about cell-only or derived fields.
    // Whole-sequence mode (default) holds a GLOBAL range so colormap, colorbar
    // and filters don't flicker between frames: seeded on the first frame or a
    // mid-sequence field switch, expand-only afterwards. Per-frame mode
    // rescales to each frame's own extent.
    float mn = 0.0f, mx = 1.0f;
    // Snapshot-aware: helicity/Q live in computed snapshot, not mesh attributes
    const auto* snapPtr = m_state.computed.get();
    const FieldStore::Placement scalarPlacement = m_state.scalarPlacement == 1
        ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
    // Owning handle: derived scalars ([Magnitude]/[X]/[Y]/[Z]) are synthesized
    // into FieldStore's per-thread cache. Holding the ref-counted owner here
    // keeps the array valid even if a later resolve refills the cache for
    // another mesh — which happens on every frame of a transient run.
    FieldStore::ScalarField activeField =
        FieldStore::resolveScalar(*mesh, {m_state.activeScalarName, scalarPlacement}, snapPtr);
    if (!activeField.data) {
        // fallback to legacy resolver (covers cell->point extrapolated)
        float legacyMin = 0.0f, legacyMax = 1.0f;
if (const std::vector<float>* legacy =
        FieldStore::scalarData(*mesh, m_state.activeScalarName, legacyMin, legacyMax, FieldStore::toPlacement(m_state.scalarPlacement), m_state.computed.get())) {
            activeField.data = legacy;
            activeField.range = {legacyMin, legacyMax};
        }
    }
    if (activeField.data) { mn = activeField.range.min; mx = activeField.range.max; }
    const bool haveRange = activeField.data != nullptr || (snapPtr && snapPtr->scalars.find(m_state.activeScalarName)!=snapPtr->scalars.end());
    const bool hasAny = FieldStore::hasAnyScalar(*mesh, snapPtr);
    if (!haveRange) {
        mn = 0.0f; mx = 1.0f; activeField = {};
        // If vector-only mesh with derived scalars, still report hasScalars true
        // and pick a derived field as active if none is set
        if (hasAny && m_state.activeScalarName.empty()) {
            auto avail = FieldStore::availableScalars(*mesh, snapPtr);
            if (!avail.empty()) {
                m_state.activeScalarName = avail.front();
                // re-resolve for range
                activeField = FieldStore::resolveScalar(*mesh, {m_state.activeScalarName, scalarPlacement}, snapPtr);
                if (activeField.data) { mn = activeField.range.min; mx = activeField.range.max; }
            }
        }
    }
    if (mx - mn < 1e-6f) mx = mn + 1.0f;

    // Reseeding on a mid-sequence field switch lives inside advance(): expanding
    // a union across a field switch would map one field's values onto another
    // field's range.
    float effMin = mn, effMax = mx;
    m_animRange.advance(firstFrame, m_state.activeScalarName, mn, mx, effMin, effMax);

    m_state.meshHasScalars = haveRange || hasAny;
    if (firstFrame) {
        // Do not auto-enable scalar visualization — user must enable manually
        m_state.meshUseScalarColor = false;
        m_state.showScalarColorbar = m_state.meshHasScalars;
        resetFilters(effMin, effMax);
        { auto [isoLo, isoHi] = isosurfaceFieldRange(); m_isoController.reset(isoLo, isoHi); }
        resetColorRangeOverride(effMin, effMax);
        resetVolumeColorRangeOverride();
        resetSliceColorRangeOverride();
        resetGlyphMagRangeOverride();
        resetStreamlineMagRangeOverride();
    }
    m_state.dataScalarMin = effMin;
    m_state.dataScalarMax = effMax;
    m_state.scalarMin = effMin;
    m_state.scalarMax = effMax;

    // Isosurface follows the animated mesh. While playing, the throttled live
    // path relaunches only when no extraction is in flight (chained from
    // onComputed), so the surface animates without queuing overlapping
    // O(numCells) tasks. The pending flag still guarantees an exact final
    // refresh on pause/stop (see stateChanged handler below).
    m_isoController.setCurrentMesh(mesh, m_state.isosurfaceField, m_state.isosurfacePlacement, m_state.computed);
    if (m_state.showIsosurface && !m_animController.isPlaying()) {
        m_isoController.recompute();
    } else if (m_state.showIsosurface && m_animController.isPlaying()) {
        m_pendingIsosurfaceRefresh = true;
        m_isoController.requestLiveRecompute();
    }

    // Phase 1.1: scalar-only fast path for fixed-mesh animations.
    // Compare the incoming frame against the mesh the GPU last received
    // (prevMesh), NOT against m_meshData.loadedMesh (already == mesh above —
    // that self-compare always reported "unchanged" and silently disabled the
    // full-upload path for topology-varying sequences).
    bool topologyUnchanged = false;
    if (!firstFrame && prevMesh && mesh->geometryHash != 0
        && prevMesh->geometryHash == mesh->geometryHash
        && prevMesh->vertices.size() == mesh->vertices.size()
        && prevMesh->indices.size() == mesh->indices.size()
        && prevMesh->gridDimX == mesh->gridDimX
        && prevMesh->gridDimY == mesh->gridDimY
        && prevMesh->gridDimZ == mesh->gridDimZ) {
        topologyUnchanged = true;
    }
    auto makePayload = [&](const FieldStore::ScalarField& field) -> std::shared_ptr<const std::vector<float>> {
        const std::vector<float>* src = field.data;
        if (!src) return nullptr;
        // Snapshot scalars are per-node (125) but SBO needs per-vertex (177) when mesh is split.
        // Unstructured post fields also use sourcePointCount (125) vs vertices 177. Check both.
        const size_t gridNodes = (mesh->gridDimX > 0 && mesh->gridDimY > 0 && mesh->gridDimZ > 0)
                               ? (size_t)mesh->gridDimX * (size_t)mesh->gridDimY * (size_t)mesh->gridDimZ : 0;
        const bool needExpand = !mesh->vertexSourceIndex.empty()
                             && mesh->vertexSourceIndex.size() == mesh->vertices.size() / 3
                             && src->size() != mesh->vertices.size() / 3
                             && (src->size() == gridNodes
                                 || (mesh->sourcePointCount > 0 && src->size() == (size_t)mesh->sourcePointCount));
        if (needExpand) {
            auto expanded = std::make_shared<std::vector<float>>();
            expanded->resize(mesh->vertices.size() / 3);
            const auto& lut = mesh->vertexSourceIndex;
            for (size_t i = 0; i < lut.size(); ++i) {
                uint32_t s = lut[i];
                if (s < src->size()) (*expanded)[i] = (*src)[s];
            }
            return expanded;
        }
        // Derived scalars are already ref-counted by FieldStore — share the
        // owner instead of copying the array on every frame.
        if (field.owner) return field.owner;
        // Avoid O(N) copy for stored point/cell scalars: alias mesh ownership.
        const std::string& nm = m_state.activeScalarName;
        bool storedInMesh = false;
        if (mesh->attributes) {
            if (mesh->attributes->pointScalars.find(nm) != mesh->attributes->pointScalars.end()) storedInMesh = true;
            else if (mesh->attributes->cellScalars.find(nm) != mesh->attributes->cellScalars.end()) storedInMesh = true;
        }
        if (!storedInMesh && !mesh->scalars.empty() && nm == mesh->scalarName) storedInMesh = true;
        // Snapshot scalars are not storedInMesh, but we already handled expansion above.
        if (storedInMesh && !needExpand) {
            // aliasing shared_ptr keeps mesh alive without copy
            return std::shared_ptr<const std::vector<float>>(mesh, src);
        }
        return std::make_shared<const std::vector<float>>(*src);
    };
    auto hasVolume = [&]() -> bool {
        if (mesh->hasVolumeGrid()) {
            if (mesh->hasScalarData()) return true;
            if (m_state.computed && !m_state.computed->scalars.empty()) return true;
            // Also check via FieldStore for derived snapshot scalars
            float mn,mx;
            if (FieldStore::scalarData(*mesh, m_state.activeScalarName, mn, mx, FieldStore::Placement::Vertex, m_state.computed.get())) return true;
        }
        // Unstructured 3D meshes: the volume texture is derived from the cells.
        if (volume::eligible(*mesh)) {
            if (mesh->hasScalarData()) return true;
            float mn,mx;
            if (FieldStore::scalarData(*mesh, m_state.activeScalarName, mn, mx, FieldStore::Placement::Vertex, m_state.computed.get())) return true;
        }
        return false;
    };
    if (topologyUnchanged) {
        // Only scalars (and derived) changed — re-upload SBO (+ volume texture).
        // Reuse activeField captured above to avoid second O(N) scan.
        if (activeField.data) {
            auto payload = makePayload(activeField);
            m_renderer.markScalarDirty(payload);
            if (hasVolume()) {
                m_renderer.markVolumeDirty(mesh);
            }
        }
        // Vector data changes per frame but geometry is stable: refresh vector
        // glyphs without re-uploading geometry.
        if (m_state.meshHasVectors || m_state.meshHasCellVectors) {
            m_renderer.markVectorDirty(mesh);
        }
    } else {
        // Full upload for topology-changing frames (adaptive mesh, first frame)
        m_renderer.setPendingMesh(mesh);
        // Voxel topology changed too: rebuild the derived grid (no-op when the
        // signature is unchanged).
        m_derivedVolumeController.setCurrentMesh(mesh);
        if (activeField.data) {
            auto payload = makePayload(activeField);
            m_renderer.markScalarDirty(payload);
            if (hasVolume()) {
                m_renderer.markVolumeDirty(mesh);
            }
        }
    }

    markStateDirty();
    emit meshLoadStateChanged();
    emit meshDataUpdated();
}

void RenderSettings::openRecent(const QString& filePath) {
    if (filePath.isEmpty()) return;
    loadMesh(filePath);
}

void RenderSettings::setQuickBarCollapsed(bool collapsed) {
    if (quickBarCollapsed == collapsed) return;
    quickBarCollapsed = collapsed;
    emit quickBarCollapsedChanged();
}

void RenderSettings::clearMeshes(bool skipGpu) {
    clearPostFields();
    m_animController.clear();
    m_animSequenceActive = false;
    m_animRange.invalidate();
    if (!skipGpu) m_renderer.clearGpuMeshes();

    // Release QFutureWatcher shared state that pins the last MeshLoadResult
    // (RenderMesh + MeshQuality vectors). Without this, Clear keeps the
    // previous mesh alive until the next load overwrites the future.
    // Invalidate the load token BEFORE setFuture(): an empty future is already
    // complete, so setFuture() may emit finished() synchronously, which would
    // call onMeshParsed().  If the token hasn't been bumped yet, the stale-
    // result guard in onMeshParsed() would pass and process a null result.
    // (Same pattern as loadMesh() and IsosurfaceController::clear().)
    ++m_loadToken;
    if (m_taskToken) m_taskToken->store(m_loadToken);
    m_taskToken.reset();
    if (m_meshWatcher.isRunning()) m_meshWatcher.cancel();
    m_meshWatcher.setFuture(QFuture<MeshLoadResult>());
    m_loadingPath.clear();
    m_loadingPath.shrink_to_fit();
    FieldStore::clearCache();

    m_meshData.loadedMesh.reset();
    m_meshData = MeshData{};
    // Ensure guiMeta's vectors release capacity (move-assign leaves old
    // capacity in the temporary; explicit swap guarantees free).
    {
        RenderMesh empty;
        m_meshData.guiMeta = std::move(empty);
    }
    m_state.streamlineVectorField.clear();
    m_state.streamlineVectorField.shrink_to_fit();
    m_state.vectorField.clear();
    m_state.vectorField.shrink_to_fit();
    m_state.activeScalarName.clear();
    m_state.activeScalarName.shrink_to_fit();

    m_state.hasMeshLoaded = false;
    m_state.meshHasScalars = false;
    m_state.meshHasVectors = false;
    m_state.meshHasCellVectors = false;
    m_state.showVectors = false;
    m_state.showStreamlines = false;
    m_state.showVolume = false;
    m_state.meshUseScalarColor = false;
    m_state.showScalarColorbar = false;
    m_state.showPlaneSections = false;
    m_state.slicePlaneEnabled[0] = m_state.slicePlaneEnabled[1] = m_state.slicePlaneEnabled[2] = false;
    m_state.slicePlaneShowColorbar[0] = m_state.slicePlaneShowColorbar[1] = m_state.slicePlaneShowColorbar[2] = false;
    m_state.sliceScalarName[0].clear();
    m_state.sliceScalarName[1].clear();
    m_state.sliceScalarName[2].clear();
    m_state.sliceScalarName[0].shrink_to_fit();
    m_state.sliceScalarName[1].shrink_to_fit();
    m_state.sliceScalarName[2].shrink_to_fit();

    // Reset scalar range / world bounds to defaults (same as RenderRenderState ctor)
    m_state.worldMinX = -10.0; m_state.worldMaxX = 10.0;
    m_state.worldMinY = -10.0; m_state.worldMaxY = 10.0;
    m_state.worldMinZ = -10.0; m_state.worldMaxZ = 10.0;
    m_state.worldCenterX = 0.0; m_state.worldCenterY = 0.0; m_state.worldCenterZ = 0.0;
    m_state.worldRadius = 1.0;
    m_state.dataScalarMin = 0.0f; m_state.dataScalarMax = 1.0f;
    m_state.scalarMin = 0.0f; m_state.scalarMax = 1.0f;
    m_state.filterMin = 0.0f; m_state.filterMax = 1.0f;
    m_state.filterEnabled = false;
    m_state.volumeFilterMin = 0.0f; m_state.volumeFilterMax = 1.0f;
    m_state.volumeFilterEnabled = false;
    m_state.sliceScalarMin.assign(m_state.slicePlanes.size(), 0.0f);
    m_state.sliceScalarMax.assign(m_state.slicePlanes.size(), 1.0f);
    m_state.colorRangeOverrideEnabled = false;
    m_state.colorRangeLo = 0.0f; m_state.colorRangeHi = 1.0f;
    m_state.volumeColorRangeOverrideEnabled = false;
    m_state.volumeColorRangeLo = 0.0f; m_state.volumeColorRangeHi = 1.0f;
    m_state.sliceColorRangeOverrideEnabled = false;
    m_state.sliceColorRangeLo = 0.0f; m_state.sliceColorRangeHi = 1.0f;
    m_state.glyphMagRangeOverrideEnabled = false;
    m_state.glyphMagRangeLo = 0.0f; m_state.glyphMagRangeHi = -1.0f;
    for (int i = 0; i < 3; ++i) {
        m_state.glyphCompRangeOverrideEnabled[i] = false;
        m_state.glyphCompRangeLo[i] = 0.0f;
        m_state.glyphCompRangeHi[i] = -1.0f;
        m_state.streamlineCompRangeOverrideEnabled[i] = false;
        m_state.streamlineCompRangeLo[i] = 0.0f;
        m_state.streamlineCompRangeHi[i] = -1.0f;
        m_state.vectorCompMin[i] = 0.0f;
        m_state.vectorCompMax[i] = 0.0f;
        m_state.streamlineCompMin[i] = 0.0f;
        m_state.streamlineCompMax[i] = 0.0f;
    }
    m_state.streamlineMagRangeOverrideEnabled = false;
    m_state.streamlineMagRangeLo = 0.0f; m_state.streamlineMagRangeHi = -1.0f;
    m_state.vectorMagTransform = 0;
    m_state.showIsosurface = false;
    m_state.isovalue = 0.0f;
    m_state.isovalues.clear();
    m_state.isovalues.shrink_to_fit();
    m_state.isosurfaceField.clear();
    m_state.isosurfaceField.shrink_to_fit();
    // Line probe overlay must be hidden on clear / fresh launch (not persisted)
    m_state.showLineProbe = false;
    m_state.lineP0 = glm::vec3(m_state.worldMinX, m_state.worldMinY, m_state.worldMinZ);
    m_state.lineP1 = glm::vec3(m_state.worldMaxX, m_state.worldMaxY, m_state.worldMaxZ);
    m_state.showProbe = false;
    m_state.probePos = glm::vec3(m_state.worldCenterX, m_state.worldCenterY, m_state.worldCenterZ);

    m_isoController.clear();
    m_derivedVolumeController.clear();
    m_sectionController.clear();
    markStateDirty();
    m_state.qualityDegenerateTris.reset(); m_state.qualityOpenEdges.reset(); m_state.qualityNonManifoldEdges.reset();
    emit meshLoadStateChanged();
}

void RenderSettings::requestScreenshot(const QString& path) {
    if (path.isEmpty()) return;
    emit screenshotRequested(path);
}

void RenderSettings::recomputeScalarRange() {
    float mn = 0.f, mx = 1.f;
    bool have = false;
    if (m_meshData.loadedMesh) {
        float rmn, rmx;
        auto placement = m_state.scalarPlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
        if (auto* d = FieldStore::scalarData(*m_meshData.loadedMesh, m_state.activeScalarName, rmn, rmx, placement, m_state.computed.get())) {
            mn = rmn; mx = rmx; have = true;
        }
    }
    if (!have && !m_meshData.guiMeta.scalars.empty()) {
        auto r = FieldStore::computeRange(m_meshData.guiMeta.scalars);
        mn = r.min; mx = r.max; have = true;
    }
    if (!have) {
        if (m_state.dataScalarMin != m_state.dataScalarMax) return;
        mn = 0.f; mx = 1.f;
    }
    m_state.dataScalarMin = mn; m_state.dataScalarMax = mx;
    m_state.scalarMin = mn; m_state.scalarMax = mx;
    updateCategoricalScalarState();
}

void RenderSettings::updateCategoricalScalarState() {
    const auto* mesh = m_meshData.loadedMesh.get();
    const bool categorical = mesh && isCategoricalPatchScalar(*mesh, m_state.activeScalarName);
    m_state.scalarCategorical = categorical;
    m_state.scalarCategoryCount = categorical ? static_cast<int>(mesh->patchNames.size()) : 0;
    m_state.scalarCategoryLabels = categorical ? mesh->patchNames : std::vector<std::string>{};
    if (!categorical) return;
    const auto [catMin, catMax] = Colormaps::categoricalRange(m_state.scalarCategoryCount);
    m_state.scalarMin = catMin;
    m_state.scalarMax = catMax;
    m_state.dataScalarMin = m_state.scalarMin;
    m_state.dataScalarMax = m_state.scalarMax;
    m_state.colorRangeOverrideEnabled = false;
    resetFilters(m_state.scalarMin, m_state.scalarMax);
}

void RenderSettings::resetFilters(float mn, float mx) {
    m_state.filterEnabled = false;
    m_state.volumeFilterEnabled = false;
    m_state.filterMin = mn;
    m_state.filterMax = mx;
    m_state.volumeFilterMin = mn;
    m_state.volumeFilterMax = mx;
}

void RenderSettings::setActiveScalarField(const QString& fieldName) {
    if (fieldName.toStdString() == m_state.activeScalarName) return;
    if (!m_meshData.loadedMesh) return;
    float mn, mx;
    auto snap = m_state.computed.get();
    auto place = m_state.scalarPlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
    const auto* data = FieldStore::scalarData(*m_meshData.loadedMesh, fieldName.toStdString(), mn, mx, place, snap);
    if (!data) {
        auto altPlace = place == FieldStore::Placement::CellCenter ? FieldStore::Placement::Vertex : FieldStore::Placement::CellCenter;
        data = FieldStore::scalarData(*m_meshData.loadedMesh, fieldName.toStdString(), mn, mx, altPlace, snap);
        if (!data) return;
        m_state.scalarPlacement = (altPlace == FieldStore::Placement::CellCenter ? 1 : 0);
    }
    m_state.activeScalarName = fieldName.toStdString();
    m_meshData.guiMeta.scalarName = m_state.activeScalarName;

    // Post-split meshes store scalars per-vertex (177) but computed post
    // fields are per-node (125). Expand via vertexSourceIndex so the SBO
    // upload matches the GPU vertex count.
    std::shared_ptr<const std::vector<float>> payload;
    if (data->size() == m_meshData.loadedMesh->vertices.size() / 3
        || m_meshData.loadedMesh->vertexSourceIndex.empty()
        || m_meshData.loadedMesh->vertexSourceIndex.size() != m_meshData.loadedMesh->vertices.size() / 3) {
        payload = std::make_shared<const std::vector<float>>(*data);
    } else if (data->size() == (size_t)m_meshData.loadedMesh->sourcePointCount
               || data->size() == (size_t)(m_meshData.loadedMesh->gridDimX * m_meshData.loadedMesh->gridDimY * m_meshData.loadedMesh->gridDimZ)) {
        auto expanded = std::make_shared<std::vector<float>>();
        expanded->resize(m_meshData.loadedMesh->vertices.size() / 3);
        const auto& lut = m_meshData.loadedMesh->vertexSourceIndex;
        for (size_t i = 0; i < lut.size(); ++i) {
            uint32_t src = lut[i];
            if (src < data->size()) (*expanded)[i] = (*data)[src];
            else (*expanded)[i] = (*data)[0];
        }
        payload = expanded;
    } else {
        payload = std::make_shared<const std::vector<float>>(*data);
    }
    m_meshData.guiMeta.scalars = *payload;
    m_state.dataScalarMin = mn; m_state.dataScalarMax = mx;
    m_state.scalarMin = mn;     m_state.scalarMax = mx;
    recomputeScalarRange();
    // Filters restart off at the new field's range: the old window was
    // narrowed on the previous field (resetFilters explains why not setters).
    resetFilters(m_state.dataScalarMin, m_state.dataScalarMax);
    resetColorRangeOverride();
    resetVolumeColorRangeOverride();
    resetSliceColorRangeOverride();
    // Mid-sequence switch: reseed the animation range accumulator from THIS
    // frame so playback normalizes the new field against its own range, not
    // the previous field's union. (AnimRangeState::advance also reseeds on any
    // field-name mismatch — this covers a paused sequence.)
    if (m_animSequenceActive) {
        m_animRange.field = fieldName.toStdString();
        m_animRange.rangeMin = mn;
        m_animRange.rangeMax = mx;
    }
    emit meshLoadStateChanged();

    m_renderer.markScalarDirty(payload);
    if (m_meshData.loadedMesh)
        m_renderer.markVolumeDirty(m_meshData.loadedMesh);
    markStateDirty();
    emit meshDataUpdated();
    // Also notify viewChanged so isosurface slider (volume_page) and any
    // display that depends on dataScalarMin/Max refreshes. meshLoadStateChanged
    // alone does not reach syncVolumePage.
    emit viewChanged(ChangeFlag::Display);
    if (m_state.showIsosurface && m_state.meshHasScalars) {
        // Iso field is independent of the surface field — only the placement
        // auto-adjust applies, against the ISO field's own cell data.
        if (m_state.isosurfacePlacement == 1) {
            bool hasCell = m_meshData.loadedMesh && m_meshData.loadedMesh->attributes
                && m_meshData.loadedMesh->attributes->cellScalars.find(m_state.isosurfaceField) != m_meshData.loadedMesh->attributes->cellScalars.end();
            if (!hasCell) {
                m_state.isosurfacePlacement = 0;
                m_isoController.setPlacement(0);
            }
        }
        m_isoController.setCurrentField(m_state.isosurfaceField);
        m_isoController.recompute();
    }
}

std::pair<float,float> RenderSettings::isosurfaceFieldRange() const {
    if (m_meshData.loadedMesh && !m_state.isosurfaceField.empty()) {
        float mn, mx;
        auto snap = m_state.computed.get();
        auto placement = m_state.isosurfacePlacement == 1
            ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
        if (FieldStore::scalarData(*m_meshData.loadedMesh, m_state.isosurfaceField, mn, mx, placement, snap))
            return {mn, mx};
        auto alt = placement == FieldStore::Placement::CellCenter
            ? FieldStore::Placement::Vertex : FieldStore::Placement::CellCenter;
        if (FieldStore::scalarData(*m_meshData.loadedMesh, m_state.isosurfaceField, mn, mx, alt, snap))
            return {mn, mx};
    }
    return {0.0f, 1.0f};
}

void RenderSettings::setIsovalue(double v) {
    auto [lo, hi] = isosurfaceFieldRange();
    m_isoController.setIsovalue(static_cast<float>(v), lo, hi);
}

QVariantList RenderSettings::getIsovalues() const {
    QVariantList out;
    const auto& src = m_isoController.isovalues().empty() ? std::vector<float>{m_state.isovalue} : m_isoController.isovalues();
    // Prefer controller's list if RenderSettings not yet synced, else m_state
    const auto& use = m_state.isovalues.empty() ? src : m_state.isovalues;
    for (float f: use) out << QVariant(static_cast<double>(f));
    if (out.isEmpty()) out << QVariant(static_cast<double>(m_state.isovalue));
    return out;
}
void RenderSettings::setIsovalues(const QVariantList& vals) {
    auto [lo, hi] = isosurfaceFieldRange();
    std::vector<float> v; v.reserve(vals.size());
    for (auto& q: vals) v.push_back(static_cast<float>(q.toDouble()));
    if (v.empty()) return;
    m_state.isovalues = v;
    m_state.isovalue = v.front();
    m_isoController.setIsovalues(v, lo, hi);
    if (m_state.showIsosurface) m_isoController.recompute();
}
void RenderSettings::addIsovalue(double v) {
    auto vals = getIsovalues(); QVariantList nl = vals; nl << QVariant(v);
    setIsovalues(nl);
}
void RenderSettings::removeIsovalue(int idx) {
    auto v = m_state.isovalues;
    if (v.empty()) v = {m_state.isovalue};
    if (idx<0 || idx >= (int)v.size()) return;
    if (v.size()<=1) return; // keep at least one
    v.erase(v.begin()+idx);
    setIsovalues(QVariantList([&]{ QVariantList o; for(float f:v) o<<QVariant((double)f); return o;}()));
}
void RenderSettings::setIsovalueAt(int idx, double v) {
    auto vals = m_state.isovalues;
    if (vals.empty()) vals = {m_state.isovalue};
    if (idx<0 || idx >= (int)vals.size()) return;
    vals[idx]=static_cast<float>(v);
    setIsovalues(QVariantList([&]{ QVariantList o; for(float f:vals) o<<QVariant((double)f); return o;}()));
}

// Transfer-function helpers
QVariantList RenderSettings::getVolumeTransferPoints() const {
    QVariantList out;
    for (auto& p: m_state.volumeTransferCurve) {
        QVariantMap m; m["pos"]=p.pos; m["alpha"]=p.alpha; out<<m;
    }
    return out;
}
void RenderSettings::setVolumeTransferCurve(const QVariantList& pts) {
    tf::Curve c;
    for (auto& q: pts) {
        auto m = q.toMap();
        float pos = m.value("pos").toFloat();
        float a = m.value("alpha").toFloat();
        c.push_back({pos,a});
    }
    if (c.empty()) return;
    tf::normalize(c);
    if (c==m_state.volumeTransferCurve) return;
    m_state.volumeTransferCurve=c;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::resetVolumeTransferFunction() {
    tf::Curve c = tf::defaultCurve();
    // Curve only. This used to also clear volumeTFEnabled, so the panel's
    // "Reset" button silently switched the transfer function off — an unrelated
    // side effect hidden behind a button labelled "Reset". Enabling and the
    // curve shape are now independent; nothing else calls this.
    if (c==m_state.volumeTransferCurve) return;
    m_state.volumeTransferCurve=c;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::setVolumeTransferPreset(int preset) {
    tf::Curve c;
    switch(preset){ case 1: c=tf::stepCurve(); break; case 2: c=tf::linearLowCurve(); break; default: c=tf::defaultCurve(); break; }
    if (c!=m_state.volumeTransferCurve){ m_state.volumeTransferCurve=c; markStateDirty(); emit viewChanged(ChangeFlag::Display); }
}

void RenderSettings::setIsosurfaceField(const QString& fieldName) {
    std::string name = fieldName.toStdString();
    if (name.empty() || name == m_state.isosurfaceField || !m_meshData.loadedMesh) return;
    // Validate against the loaded mesh + snapshot (stored + derived + computed).
    float mn = 0.0f, mx = 1.0f;
    {
        auto snap = m_state.computed.get();
        float a, b;
        bool ok = FieldStore::scalarData(*m_meshData.loadedMesh, name, a, b,
            m_state.isosurfacePlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex, snap) != nullptr;
        if (!ok) {
            float c, d;
            ok = FieldStore::scalarData(*m_meshData.loadedMesh, name, c, d,
                m_state.isosurfacePlacement == 1 ? FieldStore::Placement::Vertex : FieldStore::Placement::CellCenter, snap) != nullptr;
            if (ok) { a = c; b = d; }
        }
        if (!ok) { setStatus(QString("Unknown isosurface field: %1").arg(fieldName)); return; }
        mn = a; mx = b;
    }
    m_state.isosurfaceField = name;
    m_isoController.setCurrentField(name);
    if (!m_state.isovalues.empty()) {
        std::vector<float> clamped; clamped.reserve(m_state.isovalues.size());
        for (float v: m_state.isovalues) clamped.push_back(std::clamp(v, mn, mx));
        std::sort(clamped.begin(), clamped.end());
        clamped.erase(std::unique(clamped.begin(), clamped.end(), [](float a,float b){ return std::abs(a-b)<1e-7f;}), clamped.end());
        if (clamped.empty()) clamped.push_back((mn+mx)*0.5f);
        m_state.isovalues = clamped;
        m_state.isovalue = clamped.front();
        m_isoController.setIsovalues(clamped, mn, mx);
    } else {
        float target = (m_state.isovalue < mn || m_state.isovalue > mx) ? (mn + mx) * 0.5f : m_state.isovalue;
        m_isoController.setIsovalue(target, mn, mx);
    }
    if (m_state.showIsosurface) m_isoController.recompute();
    markStateDirty();
    emit meshDataUpdated();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setScalarPlacement(int v) {
    int p = std::clamp(v, 0, 1);
    if (m_state.scalarPlacement == p) return;
    // Cell Center requires cell scalars for active field; fallback if absent
    if (p == 1 && m_meshData.loadedMesh && m_meshData.loadedMesh->attributes) {
        const auto& cs = m_meshData.loadedMesh->attributes->cellScalars;
        if (cs.find(m_state.activeScalarName) == cs.end()) {
            // No cell data for active field — keep Vertex
            // Still store placement for future fields that do have cell data
        }
    }
    m_state.scalarPlacement = p;
    if (m_meshData.loadedMesh) {
        float mn, mx;
        auto snap = m_state.computed.get();
        auto place = m_state.scalarPlacement == 1 ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
        const std::vector<float>* data = FieldStore::scalarData(*m_meshData.loadedMesh, m_state.activeScalarName, mn, mx, place, snap);
        if (data) {
            m_state.dataScalarMin = mn;
            m_state.dataScalarMax = mx;
            m_state.scalarMin = mn;
            m_state.scalarMax = mx;
            // Same invariant as setActiveScalarField: filters restart off at
            // the effective range of the placement actually resolved.
            resetFilters(mn, mx);
            resetColorRangeOverride();
            resetVolumeColorRangeOverride();
            resetSliceColorRangeOverride();
            std::shared_ptr<const std::vector<float>> payload;
            if (data->size() == m_meshData.loadedMesh->vertices.size() / 3
                || m_meshData.loadedMesh->vertexSourceIndex.empty()
                || m_meshData.loadedMesh->vertexSourceIndex.size() != m_meshData.loadedMesh->vertices.size() / 3) {
                payload = std::make_shared<const std::vector<float>>(*data);
            } else if (data->size() == (size_t)m_meshData.loadedMesh->sourcePointCount
                       || data->size() == (size_t)(m_meshData.loadedMesh->gridDimX * m_meshData.loadedMesh->gridDimY * m_meshData.loadedMesh->gridDimZ)) {
                auto expanded = std::make_shared<std::vector<float>>();
                expanded->resize(m_meshData.loadedMesh->vertices.size() / 3);
                const auto& lut = m_meshData.loadedMesh->vertexSourceIndex;
                for (size_t i = 0; i < lut.size(); ++i) {
                    uint32_t src = lut[i];
                    if (src < data->size()) (*expanded)[i] = (*data)[src];
                    else (*expanded)[i] = (*data)[0];
                }
                payload = expanded;
            } else {
                payload = std::make_shared<const std::vector<float>>(*data);
            }
            m_meshData.guiMeta.scalars = *payload;
            m_renderer.markScalarDirty(payload);
            if (m_meshData.loadedMesh) m_renderer.markVolumeDirty(m_meshData.loadedMesh);
        }
    }
    // Isosurface contours its own field: follow the surface placement toggle
    // only while the iso field still tracks the surface field (or is itself
    // derived), so marching-cubes geometry updates on Vertex↔Cell toggles.
    if (m_state.showIsosurface && m_meshData.loadedMesh) {
        bool isDerived = false;
        auto dNames = FieldStore::derivedScalarNames(*m_meshData.loadedMesh);
        if (std::find(dNames.begin(), dNames.end(), m_state.isosurfaceField) != dNames.end()) isDerived = true;
        if (isDerived || m_state.isosurfaceField == m_state.activeScalarName) {
            if (m_state.isosurfacePlacement != p) {
                m_state.isosurfacePlacement = p;
                m_isoController.setPlacement(p);
            }
            m_isoController.setCurrentField(m_state.isosurfaceField);
            m_isoController.recompute();
        }
    }
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

static bool validSliceNormal(const glm::vec3& n) {
    return std::isfinite(n.x) && std::isfinite(n.y) && std::isfinite(n.z) && glm::length(n) > 1e-8f;
}

static glm::vec3 meshBoundsCenter(const RenderMesh* mesh) {
    if (!mesh) return glm::vec3(0.0f);
    return glm::vec3(static_cast<float>((mesh->bounds.minX + mesh->bounds.maxX) * 0.5),
                     static_cast<float>((mesh->bounds.minY + mesh->bounds.maxY) * 0.5),
                     static_cast<float>((mesh->bounds.minZ + mesh->bounds.maxZ) * 0.5));
}

void RenderSettings::migrateLegacySlicePlanesIfNeeded() {
    if (!m_legacySlicePlanesNeedMigration || !m_meshData.loadedMesh) return;
    const RenderMesh& mesh = *m_meshData.loadedMesh;
    const glm::vec3 center = meshBoundsCenter(&mesh);
    for (int axis = 0; axis < 3; ++axis) {
        glm::vec3 n(axis == 0, axis == 1, axis == 2);
        m_state.slicePlaneNormal[axis] = n;
        const double minv = axis==0?mesh.bounds.minX:axis==1?mesh.bounds.minY:mesh.bounds.minZ;
        const double maxv = axis==0?mesh.bounds.maxX:axis==1?mesh.bounds.maxY:mesh.bounds.maxZ;
        glm::vec3 o = center;
        o[axis] = static_cast<float>(minv + static_cast<double>(m_state.slicePlanePos[axis]) * (maxv - minv));
        m_state.slicePlaneOrigin[axis] = o;
    }
    m_legacySlicePlanesNeedMigration = false;
    markStateDirty();
}

bool RenderSettings::hasExactSectionData() const {
    return m_meshData.loadedMesh && plane_section::canExtract(*m_meshData.loadedMesh);
}

double RenderSettings::meshBoundsDiagonal() const {
    if (!m_meshData.loadedMesh) return 1.0;
    const auto& b = m_meshData.loadedMesh->bounds;
    const double dx = b.maxX - b.minX, dy = b.maxY - b.minY, dz = b.maxZ - b.minZ;
    const double d = std::sqrt(dx*dx + dy*dy + dz*dz);
    return d > 1e-12 ? d : 1.0;
}

QVector3D RenderSettings::getSlicePlaneOrigin(int axis) const {
    if (axis < 0 || axis > 2) return {};
    const glm::vec3& o = m_state.slicePlaneOrigin[axis];
    return QVector3D(o.x, o.y, o.z);
}

QVector3D RenderSettings::getSlicePlaneNormal(int axis) const {
    if (axis < 0 || axis > 2) return {};
    const glm::vec3& n = m_state.slicePlaneNormal[axis];
    return QVector3D(n.x, n.y, n.z);
}

void RenderSettings::setSlicePlaneOrigin(int axis, const QVector3D& origin) {
    if (axis < 0 || axis > 2) return;
    const glm::vec3 o(origin.x(), origin.y(), origin.z());
    if (!std::isfinite(o.x) || !std::isfinite(o.y) || !std::isfinite(o.z)) return;
    if (glm::distance(o, m_state.slicePlaneOrigin[axis]) <= 1e-6f) return;
    m_state.slicePlaneOrigin[axis] = o;
    // Keep legacy pos in sync for axis-aligned normals/fallback.
    const glm::vec3 n = m_state.slicePlaneNormal[axis];
    if (m_meshData.loadedMesh) {
        const RenderMesh& mesh = *m_meshData.loadedMesh;
        const int a = (std::abs(n.x) > 0.9f) ? 0 : (std::abs(n.y) > 0.9f) ? 1 : 2;
        const double minv = a==0?mesh.bounds.minX:a==1?mesh.bounds.minY:mesh.bounds.minZ;
        const double maxv = a==0?mesh.bounds.maxX:a==1?mesh.bounds.maxY:mesh.bounds.maxZ;
        const double extent = maxv - minv;
        if (extent > 1e-12) m_state.slicePlanePos[axis] = static_cast<float>(std::clamp((o[a] - minv) / extent, 0.0, 1.0));
    }
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setSlicePlaneNormal(int axis, const QVector3D& normal) {
    if (axis < 0 || axis > 2) return;
    glm::vec3 n(normal.x(), normal.y(), normal.z());
    if (!validSliceNormal(n)) return;
    n = glm::normalize(n);
    if (glm::distance(n, m_state.slicePlaneNormal[axis]) <= 1e-6f) return;
    m_state.slicePlaneNormal[axis] = n;
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setSlicePlanePreset(int axis, int preset) {
    if (axis < 0 || axis > 2) return;
    if (preset < 0 || preset > 2) return; // 3=Custom is no-op
    glm::vec3 n(0.0f); n[preset] = 1.0f;
    glm::vec3 o = meshBoundsCenter(m_meshData.loadedMesh.get());
    if (m_meshData.loadedMesh) {
        const RenderMesh& mesh = *m_meshData.loadedMesh;
        const double minv = preset==0?mesh.bounds.minX:preset==1?mesh.bounds.minY:mesh.bounds.minZ;
        const double maxv = preset==0?mesh.bounds.maxX:preset==1?mesh.bounds.maxY:mesh.bounds.maxZ;
        o[preset] = static_cast<float>((minv + maxv) * 0.5);
        m_state.slicePlanePos[axis] = 0.5f;
    }
    m_state.slicePlaneNormal[axis] = n;
    m_state.slicePlaneOrigin[axis] = o;
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

int RenderSettings::getSlicePlanePreset(int axis) const {
    if (axis < 0 || axis > 2) return 3;
    const glm::vec3& n = m_state.slicePlaneNormal[axis];
    if (glm::distance(n, glm::vec3(1,0,0)) < 1e-4f) return 0;
    if (glm::distance(n, glm::vec3(0,1,0)) < 1e-4f) return 1;
    if (glm::distance(n, glm::vec3(0,0,1)) < 1e-4f) return 2;
    return 3;
}

const PlaneSection& RenderSettings::planeSectionAt(int i) const {
    Q_ASSERT(i >= 0 && i < m_state.slicePlanes.size());
    // Index-based identity; the caller must supply a valid index
    // (0 <= i < planeSectionCount()).
    return m_state.slicePlanes[i];
}

int RenderSettings::addPlaneSection(const PlaneSection& s) {
    m_state.slicePlanes.push_back(s);
    m_state.sliceScalarMin.push_back(0.0f);
    m_state.sliceScalarMax.push_back(1.0f);
    markStateDirty();
    emit viewChanged(ChangeFlag::Slicing);
    return static_cast<int>(m_state.slicePlanes.size()) - 1;
}

void RenderSettings::removePlaneSection(int i) {
    if (i < 0 || i >= static_cast<int>(m_state.slicePlanes.size())) return;
    m_state.slicePlanes.erase(m_state.slicePlanes.begin() + i);
    m_state.sliceScalarMin.erase(m_state.sliceScalarMin.begin() + i);
    m_state.sliceScalarMax.erase(m_state.sliceScalarMax.begin() + i);
    markStateDirty();
    emit viewChanged(ChangeFlag::Slicing);
}

void RenderSettings::setPlaneSectionEnabled(int i, bool on) {
    if (i < 0 || i >= static_cast<int>(m_state.slicePlanes.size())) return;
    if (m_state.slicePlanes[i].enabled == on) return;
    m_state.slicePlanes[i].enabled = on;
    markStateDirty();
    emit viewChanged(ChangeFlag::Slicing);
}

void RenderSettings::updatePlaneSection(int i, const PlaneSection& s) {
    if (i < 0 || i >= static_cast<int>(m_state.slicePlanes.size())) return;
    PlaneSection& cur = m_state.slicePlanes[i];
    if (cur.enabled == s.enabled && cur.preset == s.preset && cur.field == s.field
        && cur.opacity == s.opacity && cur.showColorbar == s.showColorbar
        && glm::all(glm::equal(cur.origin, s.origin))
        && glm::all(glm::equal(cur.normal, s.normal)))
        return;
    cur = s;
    markStateDirty();
    emit viewChanged(ChangeFlag::Slicing);
}

void RenderSettings::setShowPlaneSections(bool v) {
    if (m_state.showPlaneSections != v) {
        m_state.showPlaneSections = v;
        markStateDirty();
        emit viewChanged(ChangeFlag::Display);
    }
}

// -----------------------------------------------------------------------------
void RenderSettings::nudgeSlicePlaneAlongNormal(int axis, double delta) {
    if (axis < 0 || axis > 2 || !std::isfinite(delta)) return;
    const glm::vec3 n = m_state.slicePlaneNormal[axis];
    if (!validSliceNormal(n)) return;
    setSlicePlaneOrigin(axis, QVector3D(m_state.slicePlaneOrigin[axis].x + n.x * static_cast<float>(delta),
                                        m_state.slicePlaneOrigin[axis].y + n.y * static_cast<float>(delta),
                                        m_state.slicePlaneOrigin[axis].z + n.z * static_cast<float>(delta)));
}

void RenderSettings::setSlicePlanePosX(double v) { setSlicePlanePos(0, v); }
void RenderSettings::setSlicePlanePosY(double v) { setSlicePlanePos(1, v); }
void RenderSettings::setSlicePlanePosZ(double v) { setSlicePlanePos(2, v); }

void RenderSettings::setSlicePlanePos(int axis, double v) {
    if (axis < 0 || axis > 2 || !std::isfinite(v)) return;
    const float pos = static_cast<float>(std::clamp(v, 0.0, 1.0));
    m_state.slicePlanePos[axis] = pos;
    if (m_meshData.loadedMesh) {
        const RenderMesh& mesh = *m_meshData.loadedMesh;
        glm::vec3 n = m_state.slicePlaneNormal[axis];
        if (!validSliceNormal(n)) n = glm::vec3(axis == 0, axis == 1, axis == 2);
        n = glm::normalize(n);
        const glm::vec3 center = meshBoundsCenter(&mesh);
        // Project bounds extents onto normal to get a sensible travel range.
        const glm::vec3 halfExt(static_cast<float>((mesh.bounds.maxX - mesh.bounds.minX) * 0.5),
                                static_cast<float>((mesh.bounds.maxY - mesh.bounds.minY) * 0.5),
                                static_cast<float>((mesh.bounds.maxZ - mesh.bounds.minZ) * 0.5));
        const float r = std::abs(n.x) * halfExt.x + std::abs(n.y) * halfExt.y + std::abs(n.z) * halfExt.z;
        m_state.slicePlaneOrigin[axis] = center + n * ((pos - 0.5f) * 2.0f * r);
    }
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setSlicePlaneField(int axis, const QString& fieldName) {
    if (axis < 0 || axis > 2) return;
    std::string name = fieldName.toStdString();
    // Always propagate the selection: even re-selecting the current field must
    // invalidate the cached slice texture and trigger a repaint, otherwise the
    // plane can stay stale until an unrelated scalar upload happens.
    m_state.sliceScalarName[axis] = name;
    if (m_meshData.loadedMesh) m_renderer.markVolumeDirty(m_meshData.loadedMesh);
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setActiveVectorField(const QString& fieldName) {
    if (fieldName.isEmpty()) return;
    std::string name = fieldName.toStdString();
    const auto av = getAvailableVectors();
    bool found = false;
    for (auto &s : av) if (s.toStdString() == name) { found = true; break; }
    if (!found) {
        setStatus(QString("Unknown vector field: %1").arg(fieldName));
        return;
    }
    m_meshData.guiMeta.vectorName = name;
    m_state.vectorField = name;
    m_renderer.markVectorGlyphDirty();
    resetGlyphMagRangeOverride();
    markStateDirty(); emit meshDataUpdated();
}

void RenderSettings::setStreamlineVectorField(const QString& fieldName) {
    if (fieldName.isEmpty()) return;
    const auto av = getAvailableVectors();
    bool found = false;
    for (auto &s : av) if (s == fieldName) { found = true; break; }
    if (!found) {
        setStatus(QString("Unknown vector field: %1").arg(fieldName));
        return;
    }
    m_state.streamlineVectorField = fieldName.toStdString();
    m_renderer.markStreamlineDirty();
    resetStreamlineMagRangeOverride();
    markStateDirty(); emit meshDataUpdated();
}

void RenderSettings::setColormapChoice(int choice) {
    if (m_state.colormapChoice == choice) return;
    m_state.colormapChoice = choice;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setVectorColormapChoice(int v) {
    if (m_state.vectorColormapChoice == v) return;
    m_state.vectorColormapChoice = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Vectors);
}

void RenderSettings::setStreamlineColormapChoice(int v) {
    if (m_state.streamlineColormapChoice == v) return;
    m_state.streamlineColormapChoice = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setVolumeColormapChoice(int v) {
    if (m_state.volumeColormapChoice == v) return;
    m_state.volumeColormapChoice = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setVolumeSliceColormapChoice(int v) {
    if (m_state.volumeSliceColormapChoice == v) return;
    m_state.volumeSliceColormapChoice = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setColormapReversed(bool reversed) {
    if (m_state.colormapReversed == reversed) return;
    m_state.colormapReversed = reversed;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setVectorColormapReversed(bool reversed) {
    if (m_state.vectorColormapReversed == reversed) return;
    m_state.vectorColormapReversed = reversed;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setScalarColorBands(int bands) {
    int b = bands < 0 ? 0 : (bands > 32 ? 32 : bands);
    if (m_state.scalarColorBands == b) return;
    m_state.scalarColorBands = b;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setVectorColorBands(int bands) {
    int b = bands < 0 ? 0 : (bands > 32 ? 32 : bands);
    if (m_state.vectorColorBands == b) return;
    m_state.vectorColorBands = b;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setStreamlineColorBands(int bands) {
    int b = bands < 0 ? 0 : (bands > 32 ? 32 : bands);
    if (m_state.streamlineColorBands == b) return;
    m_state.streamlineColorBands = b;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setVolumeColorBands(int bands) {
    int b = bands < 0 ? 0 : (bands > 32 ? 32 : bands);
    if (m_state.volumeColorBands == b) return;
    m_state.volumeColorBands = b;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setVolumeSliceColorBands(int bands) {
    int b = bands < 0 ? 0 : (bands > 32 ? 32 : bands);
    if (m_state.volumeSliceColorBands == b) return;
    m_state.volumeSliceColorBands = b;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setFilterMin(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::min(v, m_state.filterMax);
    if (m_state.filterMin == v) return;
    m_state.filterMin = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::setFilterMax(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::max(v, m_state.filterMin);
    if (m_state.filterMax == v) return;
    m_state.filterMax = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::setFilterEnabled(bool v) {
    if (m_state.filterEnabled == v) return;
    m_state.filterEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::setVolumeFilterMin(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::min(v, m_state.volumeFilterMax);
    if (m_state.volumeFilterMin == v) return;
    m_state.volumeFilterMin = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::setVolumeFilterMax(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::max(v, m_state.volumeFilterMin);
    if (m_state.volumeFilterMax == v) return;
    m_state.volumeFilterMax = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}
void RenderSettings::setVolumeFilterEnabled(bool v) {
    if (m_state.volumeFilterEnabled == v) return;
    m_state.volumeFilterEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

// ---- fixed custom colormap range -------------------------------------------

void RenderSettings::setColorRangeOverrideEnabled(bool v) {
    if (m_state.colorRangeOverrideEnabled == v) return;
    // Enabling with a degenerate/untouched [0,1] window: seed it from the data
    // range so the first toggle visibly does something sane.
    if (v && m_state.colorRangeHi - m_state.colorRangeLo <= 0.0f) {
        m_state.colorRangeLo = m_state.dataScalarMin;
        m_state.colorRangeHi = m_state.dataScalarMax;
    }
    m_state.colorRangeOverrideEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setColorRangeLo(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::min(v, m_state.colorRangeHi);
    if (m_state.colorRangeLo == v) return;
    m_state.colorRangeLo = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::setColorRangeHi(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::max(v, m_state.colorRangeLo);
    if (m_state.colorRangeHi == v) return;
    m_state.colorRangeHi = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}

void RenderSettings::resetColorRangeOverride() {
    resetColorRangeOverride(m_state.dataScalarMin, m_state.dataScalarMax);
}

void RenderSettings::resetColorRangeOverride(float lo, float hi) {
    const bool wasDirty = m_state.colorRangeOverrideEnabled
        || m_state.colorRangeLo != lo
        || m_state.colorRangeHi != hi;
    m_state.colorRangeOverrideEnabled = false;
    m_state.colorRangeLo = lo;
    m_state.colorRangeHi = hi;
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

// ---- per-pass fixed colormap windows ---------------------------------------
// Volume/slice clamp into the scalar data range (GUI-owned copy). Magnitude
// pairs enforce ordering only and seed from the renderer's scan values on
// first enable; their resets park the pair in a degenerate state so a later
// enable re-seeds against whatever data is current.

void RenderSettings::resetColorRangeOverrideImpl(bool& enabled, float& lo, float& hi,
                                                 float snapLo, float snapHi) {
    const bool wasDirty = enabled || lo != snapLo || hi != snapHi;
    enabled = false;
    lo = snapLo;
    hi = snapHi;
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

void RenderSettings::setVolumeColorRangeOverrideEnabled(bool v) {
    if (m_state.volumeColorRangeOverrideEnabled == v) return;
    if (v && m_state.volumeColorRangeHi - m_state.volumeColorRangeLo <= 0.0f) {
        m_state.volumeColorRangeLo = m_state.dataScalarMin;
        m_state.volumeColorRangeHi = m_state.dataScalarMax;
    }
    m_state.volumeColorRangeOverrideEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setVolumeColorRangeLo(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::min(v, m_state.volumeColorRangeHi);
    if (m_state.volumeColorRangeLo == v) return;
    m_state.volumeColorRangeLo = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setVolumeColorRangeHi(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::max(v, m_state.volumeColorRangeLo);
    if (m_state.volumeColorRangeHi == v) return;
    m_state.volumeColorRangeHi = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetVolumeColorRangeOverride() {
    resetColorRangeOverrideImpl(m_state.volumeColorRangeOverrideEnabled,
                                m_state.volumeColorRangeLo, m_state.volumeColorRangeHi,
                                m_state.dataScalarMin, m_state.dataScalarMax);
}

void RenderSettings::setSliceColorRangeOverrideEnabled(bool v) {
    if (m_state.sliceColorRangeOverrideEnabled == v) return;
    if (v && m_state.sliceColorRangeHi - m_state.sliceColorRangeLo <= 0.0f) {
        m_state.sliceColorRangeLo = m_state.dataScalarMin;
        m_state.sliceColorRangeHi = m_state.dataScalarMax;
    }
    m_state.sliceColorRangeOverrideEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setSliceColorRangeLo(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::min(v, m_state.sliceColorRangeHi);
    if (m_state.sliceColorRangeLo == v) return;
    m_state.sliceColorRangeLo = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setSliceColorRangeHi(float v) {
    v = qBound(m_state.dataScalarMin, v, m_state.dataScalarMax);
    v = std::max(v, m_state.sliceColorRangeLo);
    if (m_state.sliceColorRangeHi == v) return;
    m_state.sliceColorRangeHi = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetSliceColorRangeOverride() {
    resetColorRangeOverrideImpl(m_state.sliceColorRangeOverrideEnabled,
                                m_state.sliceColorRangeLo, m_state.sliceColorRangeHi,
                                m_state.dataScalarMin, m_state.dataScalarMax);
}

void RenderSettings::setGlyphMagRangeOverrideEnabled(bool v) {
    if (m_state.glyphMagRangeOverrideEnabled == v) return;
    if (v && m_state.glyphMagRangeHi - m_state.glyphMagRangeLo <= 0.0f) {
        m_state.glyphMagRangeLo = m_renderer.vectorMagMin();
        m_state.glyphMagRangeHi = std::max(m_renderer.vectorMagMax(), m_renderer.vectorMagMin() + 1e-6f);
    }
    m_state.glyphMagRangeOverrideEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setGlyphMagRangeLo(float v) {
    v = std::min(v, m_state.glyphMagRangeHi);
    if (m_state.glyphMagRangeLo == v) return;
    m_state.glyphMagRangeLo = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setGlyphMagRangeHi(float v) {
    v = std::max(v, m_state.glyphMagRangeLo);
    if (m_state.glyphMagRangeHi == v) return;
    m_state.glyphMagRangeHi = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetGlyphMagRangeOverride() {
    const bool wasDirty = m_state.glyphMagRangeOverrideEnabled
        || m_state.glyphMagRangeHi >= m_state.glyphMagRangeLo;
    // Park degenerate so the next enable re-seeds against current data.
    m_state.glyphMagRangeOverrideEnabled = false;
    m_state.glyphMagRangeLo = 0.0f;
    m_state.glyphMagRangeHi = -1.0f;
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

void RenderSettings::setStreamlineMagRangeOverrideEnabled(bool v) {
    if (m_state.streamlineMagRangeOverrideEnabled == v) return;
    if (v && m_state.streamlineMagRangeHi - m_state.streamlineMagRangeLo <= 0.0f) {
        m_state.streamlineMagRangeLo = m_renderer.streamlineMagMin();
        m_state.streamlineMagRangeHi = std::max(m_renderer.streamlineMagMax(), m_renderer.streamlineMagMin() + 1e-6f);
    }
    m_state.streamlineMagRangeOverrideEnabled = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setStreamlineMagRangeLo(float v) {
    v = std::min(v, m_state.streamlineMagRangeHi);
    if (m_state.streamlineMagRangeLo == v) return;
    m_state.streamlineMagRangeLo = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setStreamlineMagRangeHi(float v) {
    v = std::max(v, m_state.streamlineMagRangeLo);
    if (m_state.streamlineMagRangeHi == v) return;
    m_state.streamlineMagRangeHi = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetStreamlineDefaults() {
    // Quiesce first: particles index into the live paths, so they must be
    // dropped before the recompute below replaces them (crash when Reset
    // is pressed mid-animation).
    m_renderer.quiesceStreamlineParticles();
    // Restore a valid field instead of "" (which resolves to no data and
    // silently empties the streamline + particle view).
    const QStringList available = getAvailableVectors();
    m_state.streamlineVectorField = available.isEmpty()
        ? m_state.vectorField
        : available.first().toStdString();
    m_state.seed = {};
    m_state.streamlineDirection = "Both";
    m_state.showStreamlineArrows = true;
    m_state.streamlineArrowSpacingFrac = 0.15f;
    m_state.streamlineArrowSize = 0.02f;
    m_state.streamlineRibbonWidth = 0.0001f;
    m_state.streamlineTaperFactor = 0.0f;
    m_state.streamlineStyle = 0;
    m_state.streamlineColorMode = 0;
    m_state.streamlineOpacity = 1.0f;
    m_state.streamlineShadingMode = 1;
    m_renderer.markStreamlineDirty();
    m_renderer.markParticleCountDirty(); // re-init particles on the new paths
    markStateDirty();
    emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::resetStreamlineMagRangeOverride() {
    const bool wasDirty = m_state.streamlineMagRangeOverrideEnabled
        || m_state.streamlineMagRangeHi >= m_state.streamlineMagRangeLo;
    m_state.streamlineMagRangeOverrideEnabled = false;
    m_state.streamlineMagRangeLo = 0.0f;
    m_state.streamlineMagRangeHi = -1.0f;
    for (int i = 0; i < 3; ++i) {
        m_state.streamlineCompRangeOverrideEnabled[i] = false;
        m_state.streamlineCompRangeLo[i] = 0.0f;
        m_state.streamlineCompRangeHi[i] = -1.0f;
    }
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

void RenderSettings::setStreamlineCompRangeOverrideEnabled(int comp, bool v) {
    comp = std::clamp(comp, 0, 2);
    if (m_state.streamlineCompRangeOverrideEnabled[comp] == v) return;
    if (v && m_state.streamlineCompRangeHi[comp] - m_state.streamlineCompRangeLo[comp] <= 0.0f) {
        const float cMin = m_renderer.streamlineCompMin(comp);
        const float cMax = m_renderer.streamlineCompMax(comp);
        m_state.streamlineCompRangeLo[comp] = cMin;
        m_state.streamlineCompRangeHi[comp] = std::max(cMax, cMin + 1e-6f);
    }
    m_state.streamlineCompRangeOverrideEnabled[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setStreamlineCompRangeLo(int comp, float v) {
    comp = std::clamp(comp, 0, 2);
    v = std::min(v, m_state.streamlineCompRangeHi[comp]);
    if (m_state.streamlineCompRangeLo[comp] == v) return;
    m_state.streamlineCompRangeLo[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setStreamlineCompRangeHi(int comp, float v) {
    comp = std::clamp(comp, 0, 2);
    v = std::max(v, m_state.streamlineCompRangeLo[comp]);
    if (m_state.streamlineCompRangeHi[comp] == v) return;
    m_state.streamlineCompRangeHi[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetStreamlineCompRangeOverride(int comp) {
    comp = std::clamp(comp, 0, 2);
    const bool wasDirty = m_state.streamlineCompRangeOverrideEnabled[comp]
        || m_state.streamlineCompRangeHi[comp] >= m_state.streamlineCompRangeLo[comp];
    m_state.streamlineCompRangeOverrideEnabled[comp] = false;
    m_state.streamlineCompRangeLo[comp] = 0.0f;
    m_state.streamlineCompRangeHi[comp] = -1.0f;
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

void RenderSettings::setGlyphCompRangeOverrideEnabled(int comp, bool v) {
    comp = std::clamp(comp, 0, 2);
    if (m_state.glyphCompRangeOverrideEnabled[comp] == v) return;
    if (v && m_state.glyphCompRangeHi[comp] - m_state.glyphCompRangeLo[comp] <= 0.0f) {
        const float cMin = m_state.vectorCompMin[comp];
        const float cMax = m_state.vectorCompMax[comp];
        m_state.glyphCompRangeLo[comp] = cMin;
        m_state.glyphCompRangeHi[comp] = std::max(cMax, cMin + 1e-6f);
    }
    m_state.glyphCompRangeOverrideEnabled[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setGlyphCompRangeLo(int comp, float v) {
    comp = std::clamp(comp, 0, 2);
    v = std::min(v, m_state.glyphCompRangeHi[comp]);
    if (m_state.glyphCompRangeLo[comp] == v) return;
    m_state.glyphCompRangeLo[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::setGlyphCompRangeHi(int comp, float v) {
    comp = std::clamp(comp, 0, 2);
    v = std::max(v, m_state.glyphCompRangeLo[comp]);
    if (m_state.glyphCompRangeHi[comp] == v) return;
    m_state.glyphCompRangeHi[comp] = v;
    markStateDirty(); emit viewChanged(ChangeFlag::Colormap);
}
void RenderSettings::resetGlyphCompRangeOverride(int comp) {
    comp = std::clamp(comp, 0, 2);
    const bool wasDirty = m_state.glyphCompRangeOverrideEnabled[comp]
        || m_state.glyphCompRangeHi[comp] >= m_state.glyphCompRangeLo[comp];
    m_state.glyphCompRangeOverrideEnabled[comp] = false;
    m_state.glyphCompRangeLo[comp] = 0.0f;
    m_state.glyphCompRangeHi[comp] = -1.0f;
    if (wasDirty) { markStateDirty(); emit viewChanged(ChangeFlag::Colormap); }
}

void RenderSettings::setAnimScaleGlobal(bool global) {
    if (m_animRange.global == global) return;
    m_animRange.global = global;
    // Drop the accumulated union so the next frame reseeds under the new mode
    // instead of expanding a range accumulated for the other mode.
    m_animRange.invalidate();
    markStateDirty(); emit viewChanged(ChangeFlag::Display);
}

void RenderSettings::applyLightingPreset(int preset) {
    m_state.lighting.applyPreset(preset);
    markStateDirty(); emit viewChanged(ChangeFlag::Lighting);
}

void RenderSettings::resetLighting() {
    m_state.lighting.reset();
    markStateDirty(); emit viewChanged(ChangeFlag::Lighting);
}

QStringList RenderSettings::getAvailableScalars() const {
    QStringList base;
    if (m_meshData.loadedMesh) {
        auto names = FieldStore::availableScalars(*m_meshData.loadedMesh, m_state.computed.get());
        for (auto& n: names) base.append(QString::fromStdString(n));
    } else if (m_state.computed) {
        for (const auto& [k, v] : m_state.computed->scalars) base.append(QString::fromStdString(k));
    } else {
        for (const auto& name : m_meshData.guiMeta.availableScalarNames)
            base.append(QString::fromStdString(name));
    }
    // De-dup snapshot scalars already covered by FieldStore::availableScalars; keep sort stable
    base.removeDuplicates();
    base.sort();
    return base;
}

bool RenderSettings::isPostCartesian() const {
    if (!m_meshData.loadedMesh) return false;
    postfields::CartesianGrid g;
    return postfields::extractCartesianGrid(*m_meshData.loadedMesh, g);
}

bool RenderSettings::canExtractPostFields() const {
    if (!m_meshData.loadedMesh) return false;
    if (m_meshData.loadedMesh->pointVectorsData.size()>0) return true;
    if (m_meshData.loadedMesh->cellVectorsData.size()>0) return true;
    if (m_meshData.loadedMesh->attributes){
        if (!m_meshData.loadedMesh->attributes->pointScalars.empty()) return true;
        if (!m_meshData.loadedMesh->attributes->cellScalars.empty()) return true;
        if (!m_meshData.loadedMesh->attributes->pointVectors.empty()) return true;
        // cellVectors stored as mesh.cellVectorsData, attributes has none; check mesh vectors
    }
    if (!m_meshData.loadedMesh->availableVectorNames.empty()) return true;
    if (!m_meshData.loadedMesh->availableCellVectorNames.empty()) return true;
    if (!m_meshData.loadedMesh->availableScalarNames.empty()) return true;
    postfields::CartesianGrid g;
    if (postfields::extractCartesianGrid(*m_meshData.loadedMesh, g)) return true;
    return false;
}

void RenderSettings::clearPostFields() {
    if (m_postTaskToken) m_postTaskToken->store(m_postGen + 1);
    m_postTaskToken.reset();
    if (m_postWatcher.isRunning()) m_postWatcher.cancel();
    m_postWatcher.setFuture(QFuture<PostFieldsAsyncResult>());
    m_postSnapshot.reset();
    m_state.computed.reset();
    m_postStatus.clear();
    markStateDirty(); emit meshDataUpdated();
    emit statusMessageChanged();
}

void RenderSettings::extractPostFields() {
    if (!m_meshData.loadedMesh) { m_postStatus="No mesh loaded"; setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return; }
    if (m_postWatcher.isRunning()) { m_postStatus="Post-processing already running (cancellable)"; setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return; }
    const std::string vel = m_postVelocitySource;
    const std::string pres = m_postPressureSource;
    const bool needVel = m_postWantVorticity || m_postWantHelicity || m_postWantQ;
    const bool needP = m_postWantGradP;
    if (needVel && vel.empty()) { m_postStatus="Select a velocity vector field"; setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return; }
    if (needP && pres.empty()) { m_postStatus="Select a pressure scalar field"; setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return; }
    if (!needVel && !needP) { m_postStatus="Nothing selected to extract (check Vorticity/Helicity/Q/GradP)"; setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return; }
    auto meshPtr = m_meshData.loadedMesh;
    {
        postfields::CartesianGrid grid;
        bool isCartesian = postfields::extractCartesianGrid(*meshPtr, grid);
        bool haveVf=false, havePf=false;
        if (isCartesian){
            postfields::PointVectorField vf{}; postfields::PointScalarField pf{};
            if (needVel) haveVf = postfields::extractPointVectors(*meshPtr, grid, vel, vf) || postfields::extractPointVectorsUnstructured(*meshPtr, vel, vf);
            if (needP) havePf = postfields::extractPointScalars(*meshPtr, grid, pres, pf) || postfields::extractPointScalarsUnstructured(*meshPtr, pres, pf);
        } else {
            postfields::PointVectorField vf{}; postfields::PointScalarField pf{};
            if (needVel) haveVf = postfields::extractPointVectorsUnstructured(*meshPtr, vel, vf);
            if (needP) havePf = postfields::extractPointScalarsUnstructured(*meshPtr, pres, pf);
        }
        if (needVel && !haveVf) {
            m_postStatus=QString("Velocity field '%1' not found").arg(QString::fromStdString(vel)).toStdString();
            setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return;
        }
        if (needP && !havePf) {
            m_postStatus=QString("Pressure field '%1' not found").arg(QString::fromStdString(pres)).toStdString();
            setStatus(QString::fromStdString(m_postStatus)); emit statusMessageChanged(); return;
        }
    }
    const uint64_t gen = ++m_postGen;
    auto token = std::make_shared<std::atomic<uint64_t>>(gen);
    m_postTaskToken = token;
    m_postStatus = "Extracting... (async, cancellable, 2nd-order wall)";
    setStatus(QString::fromStdString(m_postStatus));
    emit statusMessageChanged();
    auto fut = QtConcurrent::run([meshPtr, vel, pres, needVel, needP, token, gen,
                                  wantVort=this->m_postWantVorticity, wantHel=this->m_postWantHelicity,
                                  wantQ=this->m_postWantQ, wantGrad=this->m_postWantGradP]() -> PostFieldsAsyncResult {
        PostFieldsAsyncResult out;
        if (token->load() != gen) { out.error = "Cancelled"; return out; }
        postfields::CartesianGrid grid;
        bool isCartesian = postfields::extractCartesianGrid(*meshPtr, grid);
        postfields::PointVectorField vf{}; postfields::PointScalarField pf{};
        bool haveVf=false, havePf=false;
        if (isCartesian){
            if (needVel) haveVf = postfields::extractPointVectors(*meshPtr, grid, vel, vf);
            if (needP) havePf = postfields::extractPointScalars(*meshPtr, grid, pres, pf);
            if (needVel && !haveVf) haveVf = postfields::extractPointVectorsUnstructured(*meshPtr, vel, vf);
            if (needP && !havePf) havePf = postfields::extractPointScalarsUnstructured(*meshPtr, pres, pf);
        } else {
            if (needVel) haveVf = postfields::extractPointVectorsUnstructured(*meshPtr, vel, vf);
            if (needP) havePf = postfields::extractPointScalarsUnstructured(*meshPtr, pres, pf);
        }
        if (needVel && !haveVf) { out.error = "Velocity field '" + vel + "' not found"; return out; }
        if (needP && !havePf) { out.error = "Pressure field '" + pres + "' not found"; return out; }
        postfields::PostFieldsRequest req;
        if (haveVf) req.velocity = vf.data;
        if (havePf) req.pressure = pf.data;
        req.wantVorticity = wantVort; req.wantHelicity = wantHel; req.wantQ = wantQ; req.wantGradP = wantGrad;
        QString meshInfo = QString("%1 %2x%3x%4 (%5 points) vecs:%6 scalars:%7")
            .arg(QString::fromStdString(meshPtr->datasetType))
            .arg(meshPtr->gridDimX).arg(meshPtr->gridDimY).arg(meshPtr->gridDimZ)
            .arg(meshPtr->vertices.size()/3)
            .arg(meshPtr->availableVectorNames.size() + meshPtr->availableCellVectorNames.size())
            .arg(meshPtr->availableScalarNames.size());
        postfields::PostFieldsResult res;
        QString method;
        if (isCartesian && haveVf==needVel && havePf==needP) {
            res = postfields::computePostFields(grid, req);
            method = "Cartesian finite-differences (2nd-order wall)";
            if (!res.ok){
                res = postfields::computePostFields(*meshPtr, req);
                method = "LSQ fallback";
            }
        } else {
            res = postfields::computePostFields(*meshPtr, req);
            method = isCartesian ? "LSQ (Cartesian haveVf/Pf mismatch)" : "LSQ unstructured/structured";
        }
        if (token->load() != gen) { out.error = "Cancelled"; return out; }
        if (!res.ok) {
            out.error = res.error + " | " + meshInfo.toStdString() + " method=" + method.toStdString();
            return out;
        }
        auto hasGarbage = [](const std::vector<float>& v){ for(float f: v) if(!std::isfinite(f)) return true; return false; };
        auto hasGarbageVec = [](const std::vector<glm::vec3>& v){ for(auto &t: v) if(!std::isfinite(t.x)||!std::isfinite(t.y)||!std::isfinite(t.z)) return true; return false; };
        if ((res.hasHelicity && hasGarbage(res.helicity)) || (res.hasQ && hasGarbage(res.qCriterion)) || (res.hasVorticity && hasGarbageVec(res.vorticity)) || (res.hasGradP && hasGarbageVec(res.gradP))){
            out.error = "Garbage (NaN/Inf) in result — check field scaling / mesh spacing | " + meshInfo.toStdString();
            return out;
        }
        auto snap = std::make_shared<postfields::ComputedSnapshot>();
        if (res.hasVorticity) {
            const std::string n = postfields::vorticityName(vel);
            auto v = std::make_shared<const std::vector<glm::vec3>>(std::move(res.vorticity));
            snap->vectors[n] = v;
        }
        if (res.hasHelicity) {
            const std::string n = postfields::helicityName(vel);
            auto v = std::make_shared<const std::vector<float>>(std::move(res.helicity));
            auto r = FieldStore::computeRange(*v);
            snap->scalars[n] = v;
            snap->scalarRanges[n] = {r.min, r.max};
        }
        if (res.hasQ) {
            const std::string n = postfields::qCriterionName(vel);
            auto v = std::make_shared<const std::vector<float>>(std::move(res.qCriterion));
            auto r = FieldStore::computeRange(*v);
            snap->scalars[n] = v;
            snap->scalarRanges[n] = {r.min, r.max};
        }
        if (res.hasGradP) {
            const std::string n = postfields::gradPName(pres);
            auto v = std::make_shared<const std::vector<glm::vec3>>(std::move(res.gradP));
            snap->vectors[n] = v;
        }
        // — Pretty, ready-to-read output (console + UI label with wordWrap) —
        auto fmtRange = [](float a, float b){
            return QString::asprintf("[% .3f , % .3f]  span % .3f", a, b, b-a);
        };
        QStringList lines;
        lines << QString("✓ Post-processing complete");
        lines << QString("Method: %1").arg(method);
        lines << QString("Mesh: %1").arg(meshInfo);
        lines << QString("Velocity= %2").arg(QString::fromStdString(vel));
        lines << QString("Pressure= %3").arg(QString::fromStdString(pres));
        if (!snap->vectors.empty()){
            QStringList vNames;
            for(auto &kv: snap->vectors) vNames << QString("%1 [%2 vec3]").arg(QString::fromStdString(kv.first)).arg(kv.second->size());
            lines << QString("  Vectors (%1): %2").arg(snap->vectors.size()).arg(vNames.join(", "));
        } else {
            lines << QString("  Vectors: —");
        }
        if (!snap->scalars.empty()){
            lines << QString("  Scalars (%1):").arg(snap->scalars.size());
            for(auto &kv: snap->scalars){
                auto it = snap->scalarRanges.find(kv.first);
                float mn = it!=snap->scalarRanges.end()? it->second.first : 0, mx = it!=snap->scalarRanges.end()? it->second.second : 1;
                lines << QString("    • %1  %2").arg(QString::fromStdString(kv.first), fmtRange(mn,mx));
            }
        } else {
            lines << QString("  Scalars: —");
        }
        out.snap = snap;
        out.ok = true;
        out.status = lines.join("\n").toStdString();
        return out;
    });
    m_postWatcher.setFuture(fut);
}

void RenderSettings::onPostFieldsReady() {
    if (!m_postTaskToken || m_postTaskToken->load() != m_postGen) return;
    auto res = m_postWatcher.result();
    if (!res.ok || !res.snap || res.snap->empty()) {
        // Blank + error overlay policy per grilling: do not keep stale snapshot
        m_postSnapshot.reset();
        m_state.computed.reset();
        m_isoController.setSnapshot(nullptr);
        // Pretty error
        QString err = QString::fromStdString(res.error.empty() ? "Extraction failed" : res.error);
        // Make multiline readable: split on " | " if old format
        err.replace(" | ", "\n  ");
        err.replace(" method=", "\n  Method: ");
        m_postStatus = QString("✗ Post-processing failed\n  %1").arg(err).toStdString();
        setStatus(QString::fromStdString(m_postStatus));
        std::cout << m_postStatus << "\n" << std::flush;
        markStateDirty();
        emit meshDataUpdated();
        emit statusMessageChanged();
        return;
    }
    auto snap = res.snap;
    m_postSnapshot = snap;
    m_state.computed = snap;
    m_isoController.setSnapshot(snap);
    if (!snap->scalars.empty()) m_state.meshHasScalars = true;
    if (!snap->vectors.empty()) m_state.meshHasVectors = true;
    m_postStatus = res.status;
    setStatus(QString::fromStdString(m_postStatus));
    std::cout << m_postStatus << "\n" << std::flush;
    markStateDirty();
    emit meshDataUpdated();
    emit statusMessageChanged();
}


void RenderSettings::applyPostStatus(const std::string& status) {
    // GUI thread only: the render-prep worker reports through CfdFrameSlot.
    if (m_postStatus == status) return;
    m_postStatus = status;
    setStatus(QString::fromStdString(status));
}

postfields::SnapshotRequest RenderSettings::postSnapshotRequest() const {
    postfields::SnapshotRequest req;
    req.velocitySource = m_postVelocitySource;
    req.pressureSource = m_postPressureSource;
    req.wantVorticity = m_postWantVorticity;
    req.wantHelicity = m_postWantHelicity;
    req.wantQ = m_postWantQ;
    req.wantGradP = m_postWantGradP;
    req.autoReextract = m_postAutoReextract;
    return req;
}