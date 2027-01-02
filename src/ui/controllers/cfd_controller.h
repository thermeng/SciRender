#pragma once
#include <QObject>
#include <QString>
#include <QByteArray>
#include <mutex>
#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <thread>
#include <chrono>

#include "io/mesh_loader.h"
#include "cfd/cfd_types.h"
#include "cfd/cfd_mesh_adapter.h"
#include "cfd/mesher_service.h"
#include "cfd/cfd_session.h"
#include "cfd/reports.h"
#include "cfd/solution_state.h"
#include "cfd/transient_frame.h"
#include "core/post_fields.h"

class QTemporaryDir;
template<typename T> class QFutureWatcher;

// One immutable frame as published by the render-prep worker.
//
// The mesh, its computed post-field snapshot and the extraction status are
// bundled so the GUI can never observe a mesh paired with the PREVIOUS frame's
// snapshot (which is what happens when they are published as separate atomics),
// and so the worker never has to write into RenderSettings to report status.
struct CfdFrameSlot {
    std::shared_ptr<const RenderMesh> mesh;
    std::shared_ptr<const postfields::ComputedSnapshot> computed;
    std::string postStatus;      // empty on success
    bool postExtracted = false;  // false when auto re-extract carried the old snapshot
    int step = 0;
    double time = 0.0;
    uint64_t gen = 0;
};

// One monitor/residual sample captured during a run.
struct MonitorPoint {
    int iteration = 0;
    double time = 0.0;
    double continuity = 0.0;
    double momU = 0.0, momV = 0.0, momW = 0.0;
    double k = 0.0, omega = 0.0;
    double maxYPlus = 0.0;
    bool hasTurbulence = false;
    double energy = 0.0;
    bool hasEnergy = false;
    int dim = 0;
};

// One boundary-report value. Report series are sparse (non-finite values are
// skipped), so each value carries its own iteration/time instead of sharing a
// row like MonitorPoint does. Persisted with the case.
struct ReportHistoryPoint {
    QString series;
    int iteration = 0;
    double time = 0.0;
    double value = 0.0;
};

class CfdController : public QObject {
    Q_OBJECT
public:
    explicit CfdController(QObject* parent=nullptr);
    ~CfdController();

    // File operations. All of them refuse while a solve is in flight (a Save
    // is allowed once a pause has settled at a step boundary).
    bool loadMesh(const QString& path);
    // Load and validate an STL as the Meshing page's source (not as the
    // solver mesh): the page regenerates a volume/surface mesh from it.
    bool loadStlSource(const QString& path);
    // Drop the STL source (e.g. when a non-STL mesh is opened). The Meshing
    // page stays unavailable until an STL is loaded again.
    void clearStlSource();
    // Generates a mesh from an STL via the mesher service on a worker
    // thread. Refuses while a solve or another generation is running.
    bool generateFromStl(const cfd::MesherRequest& req);
    bool saveCase(const QString& path);
    bool loadCase(const QString& path);
    void exportVtu(const QString& path);
    // Writes the current 3D mesh as CGNS (generated or loaded).
    void exportCgns(const QString& path);

    const cfd::MeshLoadResult& meshResult() const { return m_mesh; }
    // True when the controller owns a runnable solver mesh/session (a loaded
    // CFD mesh or a generated volume mesh). A remesh preview leaves no
    // session, so the CFD page correctly stays unavailable for it.
    // True when the installed mesh came from STL volume generation (not a
    // file load). The CFD page uses this to keep the source STL in the viewer.
    bool isGeneratedMesh() const { return m_meshIsGenerated; }
    // True when the current mesh came from generateFromStl() (volume or
    // preview). The CFD page keeps the source STL in the viewer in that case.
    bool isGeneratedFromStl() const { return m_meshFromStlGeneration; }
    bool hasSession() const { return m_session != nullptr; }
    // Remeshed preview surface (empty until a remesh preview has generated).
    const meshgen::SurfaceMesh& previewSurface() const { return m_previewSurface; }
    // Meshes retained for the View selector (input STL is held by MainWindow).
    std::shared_ptr<const RenderMesh> remeshedSurfaceMesh() const {
        return m_remeshedSurfaceMesh;
    }
    std::shared_ptr<const RenderMesh> volumeMesh() const { return m_volumeMesh; }
    bool hasRemeshedSurface() const { return m_remeshedSurfaceMesh != nullptr; }
    bool hasVolumeMesh() const { return m_volumeMesh != nullptr; }
    void clearGeneratedViewMeshes() {
        m_remeshedSurfaceMesh.reset();
        m_volumeMesh.reset();
    }
    const cfd::CaseSettings& settings() const { return m_settings; }
    void setSettings(const cfd::CaseSettings& s) { m_settings = s; }
    // Targeted setter for the live-update cadence so the toolbar can change it
    // without touching any other field.
    void setResultUpdatePolicy(cfd::CaseSettings::ResultUpdateMode mode, int steps,
                               double seconds) {
        m_settings.resultUpdateMode = mode;
        if (steps > 0) m_settings.visualizationInterval = steps;
        m_settings.resultUpdateTimeInterval = seconds;
    }
    // Validated accessor/mutator for stopping criteria. Returns false (and
    // emits failed()) when the criteria fail validation or cannot be applied
    // to a live paused run.
    const cfd::StoppingCriteria& stoppingCriteria() const { return m_settings.stopping; }
    bool setStoppingCriteria(const cfd::StoppingCriteria& s, bool applyToActiveRun = false);
    void setPatchBCs(const std::vector<cfd::PatchBC>& bcs) { m_patchBCs = bcs; }
    const std::vector<cfd::PatchBC>& patchBCs() const { return m_patchBCs; }
    // Display name of the loaded mesh (the embedded name for a .scfd file,
    // never the temporary extraction path).
    QString meshName() const { return m_meshName; }
    // The STL the Meshing page can regenerate from: set when an STL is loaded
    // or a mesh is generated from one, cleared when a non-STL mesh is loaded
    // or the controller is unloaded. The page reads this so a stale file can
    // never be meshed while another mesh is current.
    QString stlSourcePath() const { return m_stlSourcePath; }
    QString lastMesherReport() const { return m_lastMesherReport; }
    // Human-readable volume-mesh summary for status display (empty when the
    // last generation produced none; the page falls back to the report).
    QString lastMesherSummary() const { return m_lastMesherSummary; }
    // FD-P0-4: the domain resolved by the last generation, so the viewport
    // can outline the resolved domain box (not just the mesh bounds).
    const cfd::DomainResolution& lastResolvedDomain() const { return m_lastDomain; }
    QString casePath() const { return m_casePath; }
    QString lastError() const { return m_lastError; }

    // Starts a solve. Returns false (and emits failed()) when the request was
    // refused, e.g. while another run is active or a restored time already
    // reached the configured end time.
    // continueFromState keeps the residual history and resumes the iteration
    // counter; stepOnce parks the solver after one iteration/time step.
    bool run(bool continueFromState = false, bool stepOnce = false);
    void cancel();
    void pause();
    void resume();
    void step();
    // Clears the solver fields but keeps the loaded mesh/session, so the same
    // case can be initialized and re-run. Used by Initialize().
    void resetSolutionState();
    // Releases the mesh, session and .scfd metadata as well, returning the
    // controller to its post-construction state. Used by loadMesh(), loadCase(),
    // File > Clear and the destructor.
    void unload();

    bool isRunning() const { return m_running.load(std::memory_order_acquire); }
    bool isGenerating() const { return m_generating.load(std::memory_order_acquire); }
    // Copy under the monitor lock: samples are pushed by the solve thread, so
    // the GUI must never iterate the live vector.
    std::vector<MonitorPoint> monitorHistorySnapshot() const {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        return m_monitorHistory;
    }
    // Size without copying the history (diagnostics / long-run probes).
    std::size_t monitorHistorySize() const {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        return m_monitorHistory.size();
    }
    std::size_t monitorHistoryCapacity() const {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        return m_monitorHistory.capacity();
    }
    void clearMonitorHistory() {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        m_monitorHistory.clear();
    }
    // Boundary-report history, kept for the case file and replayed into the
    // report monitor on load.
    std::vector<ReportHistoryPoint> reportHistorySnapshot() const {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        return m_reportHistory;
    }
    void appendReportHistory(const ReportHistoryPoint& pt) {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        m_reportHistory.push_back(pt);
    }
    void clearReportHistory() {
        {
            std::lock_guard<std::mutex> lock(m_monitorMutex);
            m_reportHistory.clear();
        }
        m_lastReportStep = -1;
        emit reportHistoryCleared();
    }
    // Live report recording, owned here (not by the lazy Reports page) so
    // sampling runs whether or not that page has been built yet.
    void setReportRecording(bool on);
    bool reportRecording() const { return m_recordReports; }
    void recordReportSamples(const std::vector<cfd::ReportSample>& samples);
    // Report definitions, saved with the case so a reloaded report can keep
    // recording the same series.
    std::vector<cfd::ReportSpec> reportSpecs() const {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        return m_reportSpecs;
    }
    void setReportSpecs(const std::vector<cfd::ReportSpec>& specs) {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        m_reportSpecs = specs;
    }
    bool isPaused() const;
    // True when the solver is parked at an iteration/time-step boundary, i.e.
    // the in-memory state is a consistent restart point.
    bool isPausedSettled() const;
    bool isCancelled() const { return m_cancel.load(); }
    int currentStep() const;
    double currentTime() const;

    // Zero the velocity/pressure fields and return the freshly initialized
    // result mesh so the user can confirm a clean start before re-running.
    // "Initialize" is the explicit reset in the Run-continues-from-state
    // model. Returns nullptr when no mesh is loaded or a run is active.
    std::shared_ptr<const RenderMesh> initialize(double ux = 0.0, double uy = 0.0, double p = 0.0,
                                                 double k = 1e-3, double omega = 1.0);
    // Dimension-aware form used by the 3D UI path (supplies uz as well).
    std::shared_ptr<const RenderMesh> initialize(const cfd::InitConditions& ic);
    std::shared_ptr<const RenderMesh> resultMesh() const;
    // Best available solution state: the newest published frame, else the
    // last captured state (paused/finished run).
    cfd::SolutionSnapshot currentSolution() const;
    // Boundary reports over the loaded mesh and current solution.
    std::vector<cfd::ReportSample> evaluateReports(const std::vector<cfd::ReportSpec>& specs) const;
    // Frame bus (Phase 2): latest immutable frame produced off the UI thread.
    // The slot is the single publish point — mesh, snapshot and status always
    // belong to the same time step.
    std::shared_ptr<const CfdFrameSlot> latestFrameSlot() const { return m_latestFrameSlot.load(); }
    std::shared_ptr<const RenderMesh> latestFrame() const {
        auto slot = m_latestFrameSlot.load();
        return slot ? slot->mesh : nullptr;
    }
    std::shared_ptr<const postfields::ComputedSnapshot> latestComputed() const {
        auto slot = m_latestFrameSlot.load();
        return slot ? slot->computed : nullptr;
    }
    int latestStep() const {
        auto slot = m_latestFrameSlot.load();
        return slot ? slot->step : 0;
    }
    double latestTime() const {
        auto slot = m_latestFrameSlot.load();
        return slot ? slot->time : 0.0;
    }
    // The extractor runs on the render-prep worker: it must be pure and must not
    // touch RenderSettings (see postfields::extractSnapshot).
    void setPostExtractor(std::function<postfields::SnapshotResult(const RenderMesh&)> fn) {
        m_postExtractor = std::move(fn);
    }

signals:
    void meshLoaded();
    // The STL source used by the Meshing page changed (loaded, replaced or
    // cleared); the page re-parses it and updates its gating.
    void stlSourceChanged();
    void caseLoaded();
    void meshGenerationProgress(int percent, const QString& stage);
    void meshGenerationStarted();
    void meshGenerationFinished(bool ok);
    void progress(int iteration, double continuity, double momentum);
    void reportSamplesRecorded(const std::vector<cfd::ReportSample>& samples);
    void reportRecordingChanged(bool on);
    void reportHistoryCleared();
    void residualsUpdated(int iteration, double time, int dim, double continuity,
                         double momU, double momV, double momW,
                         double k, double omega, double maxYPlus, bool hasTurbulence,
                         double energy, bool hasEnergy);
    void monitorHistoryLoaded(const std::vector<MonitorPoint>& history);
    void pauseRequested();
    void resumed();
    void stepRequested();
    // The solution was re-initialized: histories that describe the old
    // solution are gone and every monitor should clear.
    void solutionInitialized();
    // Frames are NOT emitted from the worker: it publishes into latestFrameSlot()
    // and the page polls it on a timer. That keeps the whole GUI-side field
    // pipeline (RenderSettings + renderer) on the GUI thread.
    void finished(const QString& summary);
    void failed(const QString& error);

private:
    // Lifecycle helpers (GUI thread only).
    void stopWorkers();
    void setError(const QString& msg);
    // Shared install path for loadMesh()/generateFromStl() (GUI thread).
    bool installMeshResult(cfd::MeshLoadResult&& res, const QString& displayName,
                           const QString& sourcePath, bool stlSource, bool generatedFromStl);
    // Sets (or clears, when empty) the STL source and emits stlSourceChanged
    // when it actually changes.
    void setStlSource(const QString& path);
    // Full teardown used by File > Clear/loadCase: also clears the STL source.
    void unloadInternal(bool notifySource);
    // Copies the live solver state into m_state so Save and a subsequent Run
    // both see the state a paused/just-finished run wrote.
    void captureLiveState();

    cfd::MeshLoadResult m_mesh;
    cfd::CaseSettings m_settings;
    // Dimension-dispatched solver ownership (2D or 3D).
    std::unique_ptr<cfd::ICfdSession> m_session;
    // Last known solution state (fields + transient clock + turbulence).
    cfd::SolutionSnapshot m_state;
    std::vector<cfd::PatchBC> m_patchBCs;
    std::atomic<bool> m_cancel{false};
    std::atomic<bool> m_running{false};
    std::atomic<double> m_lastTime{0.0}; // simulated time reached, for the summary
    QString m_meshPath;                  // temp/current mesh source
    QString m_stlSourcePath;            // STL available to the Meshing page
    QString m_meshName;                  // display name (never the temp path)
    QByteArray m_embeddedMesh;           // exact .scfd mesh bytes, if loaded
    QString m_casePath;                  // last loaded/saved .scfd
    QString m_caseDir;                   // dir used to resolve relative .pvd paths
    std::unique_ptr<QTemporaryDir> m_tempDir; // owns the extracted .scfd mesh
    QString m_lastError;
    QString m_lastMesherReport;
    QString m_lastMesherSummary;
    cfd::DomainResolution m_lastDomain; // FD-P0-4: last resolved domain box/seed
    bool m_meshIsGenerated = false; // current mesh came from the mesher (not a file)
    bool m_meshFromStlGeneration = false; // current mesh came from generateFromStl()
    // Last remesh-preview surface + settings key: the next volume
    // generation reuses it verbatim when settings are unchanged.
    meshgen::SurfaceMesh m_previewSurface;
    QString m_previewKey;
    std::shared_ptr<const RenderMesh> m_remeshedSurfaceMesh;
    std::shared_ptr<const RenderMesh> m_volumeMesh;

    QFutureWatcher<void>* m_solveWatcher = nullptr;
    QFutureWatcher<cfd::MesherOutcome>* m_genWatcher = nullptr;
    std::atomic<bool> m_generating{false};
    // Read from the solver and both worker threads; must be atomic.
    std::atomic<uint64_t> m_gen{0};
    // Frame bus (Phase 2)
    std::atomic<std::shared_ptr<const TransientStep>> m_latestStep;
    std::atomic<std::shared_ptr<const CfdFrameSlot>> m_latestFrameSlot;
    std::function<postfields::SnapshotResult(const RenderMesh&)> m_postExtractor;
    std::atomic<bool> m_renderPrepRunning{false};
    std::thread m_renderPrepThread;
    std::atomic<bool> m_diskWriterRunning{false};
    std::thread m_diskWriterThread;
    std::vector<MonitorPoint> m_monitorHistory;
    std::vector<ReportHistoryPoint> m_reportHistory;
    std::vector<cfd::ReportSpec> m_reportSpecs;
    bool m_recordReports = false;
    int m_lastReportStep = -1;
    void sampleReportsLive();
    mutable std::mutex m_monitorMutex;
};
