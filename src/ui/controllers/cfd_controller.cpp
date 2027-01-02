#include "ui/controllers/cfd_controller.h"

#include "cfd/case_codec.h"
#include "cfd/convergence_policy.h"
#include "cfd/cfd_mesh_adapter.h"
#include "cfd/cgns_writer.h"
#include "cfd/cfd_session.h"
#include "cfd/solution_state.h"
#include "cfd/transient_frame.h"

#include "mesh/Mesh.h"

#include <QtConcurrent/QtConcurrentRun>
#include <QFutureWatcher>
#include <QDir>
#include <QFileInfo>
#include <QDataStream>
#include <QFile>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QRegularExpression>
#include <QStringList>

#include <memory>
#include <algorithm>
#include <fstream>
#include <iostream>
#include <limits>

#include <omp.h>
#include <Eigen/Core>

using namespace cfd;

namespace {

constexpr qint64 kMaxMeshBytes = 1024LL * 1024 * 1024; // 1 GiB
constexpr qint64 kMaxSettingsBytes = 16LL * 1024 * 1024;
constexpr qint32 kScfdVersion = 12;
constexpr qint32 kScfdVersionReadMin = 5; // v5 files are read through a shim
// Sanity cap for the report-history block: a corrupt count must not reserve
// gigabytes before the stream runs out.
constexpr qint64 kMaxReportHistoryPoints = 20'000'000;

// The Meshing page only meshes STLs; a source with any other suffix must not
// leave a stale STL path behind when a different mesh is loaded.
bool isStlPath(const QString& path) {
    return QFileInfo(path).suffix().compare(QStringLiteral("stl"), Qt::CaseInsensitive) == 0;
}

struct PvdEntry {
    std::string time;
    std::string file;
};

// Resolve a possibly-relative PVD path against the case (or mesh) directory so
// output lands next to the case instead of in the process CWD or %TEMP%.
QString resolvePvdPath(const QString& raw, const QString& baseDir) {
    if (raw.isEmpty()) return QDir(baseDir).filePath("transient.pvd");
    QFileInfo fi(raw);
    if (fi.isAbsolute()) return raw;
    return QDir(baseDir).filePath(raw);
}

// The embedded mesh is written to a temp file whose extension selects the
// parser. A display name is not guaranteed to carry a usable suffix (e.g. a
// legacy file saved without one), so fall back to sniffing the payload instead
// of feeding the loader a random extension.
QString meshExtension(const QString& displayName, const QByteArray& bytes) {
    static const QStringList kKnown{"msh", "vtk", "vtu", "vts", "vtr", "vti",
                                    "vtm", "stl", "obj", "cgns", "h5"};
    const QString suffix = QFileInfo(displayName).suffix().toLower();
    if (!suffix.isEmpty() && kKnown.contains(suffix)) return suffix;

    const QByteArray head = bytes.left(512);
    if (head.startsWith("<?xml")) {
        if (head.contains("type=\"RectilinearGrid\"")) return "vtr";
        if (head.contains("type=\"ImageData\"")) return "vti";
        if (head.contains("type=\"StructuredGrid\"")) return "vts";
        return "vtu";
    }
    if (head.startsWith("# vtk DataFile")) return "vtk";
    if (head.startsWith("$MeshFormat")) return "msh";
    if (head.startsWith("@(#)ADF")) return "cgns"; // ADF-format CGNS (legacy header)
    if (head.startsWith("solid ") || head.startsWith("facet")) return "stl";
    return "msh"; // .msh / Gmsh binary / anything else the loader can sniff
}

std::vector<PvdEntry> readExistingPvd(const QString& path) {
    std::vector<PvdEntry> entries;
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly)) return entries;
    const QString text = QString::fromUtf8(f.readAll());
    QRegularExpression re(R"re(<DataSet\s+timestep="([^"]*)"\s+file="([^"]*)")re");
    auto it = re.globalMatch(text);
    while (it.hasNext()) {
        const auto m = it.next();
        entries.push_back({m.captured(1).toStdString(), m.captured(2).toStdString()});
    }
    return entries;
}

void writePvd(const std::string& path, const std::vector<PvdEntry>& entries) {
    std::ofstream out(path, std::ios::trunc);
    if (!out) return;
    out << "<?xml version=\"1.0\"?>\n";
    out << "<VTKFile type=\"Collection\" version=\"0.1\">\n";
    out << "  <Collection>\n";
    for (const auto& e : entries) {
        out << "    <DataSet timestep=\"" << e.time << "\" file=\"" << e.file << "\"/>\n";
    }
    out << "  </Collection>\n";
    out << "</VTKFile>\n";
}

} // namespace

CfdController::CfdController(QObject* parent) : QObject(parent) {
    connect(this, &CfdController::residualsUpdated, this,
            [this](int, double, int, double, double, double, double, double, double, double, bool) {
                sampleReportsLive();
            });
}

CfdController::~CfdController() {
    m_cancel.store(true);
    if (m_session) m_session->requestCancel();
    // A QtConcurrent solve lambda captures `this`; it must be finished before
    // the members it reads go away.
    if (m_solveWatcher) {
        m_solveWatcher->disconnect(this);
        if (m_solveWatcher->isRunning()) m_solveWatcher->waitForFinished();
        m_solveWatcher = nullptr;
    }
    if (m_genWatcher) {
        m_genWatcher->disconnect(this);
        if (m_genWatcher->isRunning()) m_genWatcher->waitForFinished();
        m_genWatcher = nullptr;
        m_generating.store(false);
    }
    stopWorkers();
}

// --- Lifecycle helpers ----------------------------------------------------

void CfdController::stopWorkers() {
    m_renderPrepRunning.store(false);
    m_diskWriterRunning.store(false);
    if (m_renderPrepThread.joinable()) m_renderPrepThread.join();
    if (m_diskWriterThread.joinable()) m_diskWriterThread.join();
}

void CfdController::resetSolutionState() {
    // Bump the generation first: any in-flight worker that still holds the old
    // generator must not publish into the new state.
    ++m_gen;
    stopWorkers();
    // Don't clear the session while a solve is running: session->clear()
    // deletes solver state on the GUI thread, racing with session->solve()
    // on the background thread.  The solve completion handler will clear
    // the session safely once the solve thread has exited.
    if (!m_running.load(std::memory_order_acquire) && m_session) m_session->clear();
    m_state.clear();
    m_lastTime.store(0.0);
    m_latestStep.store(nullptr);
    m_latestFrameSlot.store(nullptr);
}

void CfdController::unload() { unloadInternal(true); }

void CfdController::unloadInternal(bool notifySource) {
    m_cancel.store(true);
    if (m_session) m_session->requestCancel();
    // Disconnect and wait for any in-flight solve before touching anything else:
    // the watcher callback (which may fire synchronously) assumes the solve
    // thread has exited before calling session->clear() or emit finished().
    if (m_solveWatcher) {
        m_solveWatcher->disconnect(this);
        if (m_solveWatcher->isRunning()) m_solveWatcher->waitForFinished();
        m_solveWatcher = nullptr;
    }
    if (m_genWatcher) {
        // Detach without waiting: the generation worker touches no
        // controller state except queued progress (token-guarded), and
        // disconnecting here makes its result stale by construction.
        // The destructor still waits before teardown.
        m_genWatcher->disconnect(this);
        m_genWatcher->deleteLater();
        m_genWatcher = nullptr;
        m_generating.store(false);
    }
    m_meshIsGenerated = false;
    m_running.store(false);
    m_cancel.store(false);
    resetSolutionState();
    m_session.reset();
    m_mesh = cfd::MeshLoadResult{};
    m_settings = cfd::CaseSettings{};
    m_patchBCs.clear();
    m_meshPath.clear();
    m_meshName.clear();
    if (notifySource)
        setStlSource(QString());
    else
        m_stlSourcePath.clear();
    m_embeddedMesh.clear();
    m_casePath.clear();
    m_caseDir.clear();
    m_tempDir.reset();
    m_lastError.clear();
    m_monitorHistory.clear();
    m_postExtractor = nullptr;
    m_latestStep.store(nullptr);
    m_latestFrameSlot.store(nullptr);
}

void CfdController::setError(const QString& msg) {
    m_lastError = msg;
    emit failed(msg);
}

bool CfdController::setStoppingCriteria(const cfd::StoppingCriteria& s,
                                        bool applyToActiveRun) {
    auto report = cfd::validateStoppingCriteria(s);
    if (!report.ok) {
        QStringList parts;
        for (const auto& e : report.errors)
            parts << QString::fromStdString(e.field + ": " + e.message);
        setError("Stopping criteria invalid: " + parts.join("; "));
        return false;
    }
    m_settings.stopping = s;

    if (applyToActiveRun && m_running.load() && m_session &&
        isPaused() && isPausedSettled()) {
        const bool dim3 = (m_session->dim() == 3);
        const bool turbulence = m_settings.turbulence;
        const bool transient = m_settings.transient.enabled;
        auto policy = cfd::resolveStoppingPolicy(s, dim3, turbulence, transient,
                                                 m_settings.energy);
        if (!policy) {
            setError("Stopping criteria invalid: no applicable equation gated "
                     "and no fixed iteration budget.");
            return false;
        }
        if (!m_session->updateStoppingPolicy(*policy)) {
            setError("Stopping criteria: could not apply to the active solver.");
            return false;
        }
    }
    return true;
}

void CfdController::captureLiveState() {
    if (!m_session) return;
    cfd::SolutionSnapshot live = m_session->capture();
    if (live.hasFields()) m_state = std::move(live);
    m_lastTime.store(m_state.transientValid ? m_state.time : 0.0);
}

bool CfdController::loadMesh(const QString& path) {
    m_lastError.clear();
    if (m_running.load()) {
        setError("Stop the current run before loading a mesh.");
        return false;
    }
    auto res = cfd::loadMesh(path.toStdString());
    if (!res.error.empty() || (!res.mesh2 && !res.mesh3)) {
        setError(QString::fromStdString(res.error.empty() ? "Unsupported mesh" : res.error));
        return false;
    }

    return installMeshResult(std::move(res), QFileInfo(path).fileName(), path,
                              isStlPath(path), false);
}

bool CfdController::loadStlSource(const QString& path) {
    m_lastError.clear();
    if (m_running.load()) {
        setError("Stop the current run before loading an STL.");
        return false;
    }
    if (m_generating.load()) {
        setError("Mesh generation is already in progress.");
        return false;
    }
    if (!QFileInfo::exists(path)) {
        setError("STL file not found: " + path);
        return false;
    }
    // The viewer owns the actual STL parse (one load). We only remember the
    // path; the Meshing page builds its surface from the viewer's loaded mesh.
    setStlSource(path);
    return true;
}

void CfdController::clearStlSource() { setStlSource(QString()); }

bool CfdController::generateFromStl(const cfd::MesherRequest& req) {
    m_lastError.clear();
    if (m_running.load()) {
        setError("Stop the current run before generating a mesh.");
        return false;
    }
    if (m_generating.load()) {
        setError("Mesh generation is already in progress.");
        return false;
    }
    const uint64_t gen = m_gen.load();
    m_generating.store(true);
    m_lastMesherReport.clear();
    m_lastMesherSummary.clear();
    // Fingerprint of everything the remesh depends on; a stored
    // preview surface is reused only on an exact match.
    auto appendRemeshKey = [&](QStringList& key) {
        const auto& r = req.remesh;
        key << QString::number(r.iterations)
            << QString::number(r.splitFactor, 'g', 17)
            << QString::number(r.collapseFactor, 'g', 17)
            << QString::number(r.minAngleDeg, 'g', 17)
            << QString::number(r.minAngleFloorDeg, 'g', 17)
            << QString::number(r.featureAngleDeg, 'g', 17)
            << QString::number(r.maxAreaDrift, 'g', 17)
            << QString::number(r.volumeGrowthRate, 'g', 17)
            << QString::number(r.targetSurfaceSizePct, 'g', 17)
            << QString::number(r.maxSizePct, 'g', 17)
            << (r.lfsScale ? QString::number(*r.lfsScale, 'g', 17)
                           : QStringLiteral("auto"))
            << QString::number(r.curvatureAngleDeg, 'g', 17)
            << QString::number(r.maxChordalError, 'g', 17)
            << QString::number(r.maxChordalErrorPct, 'g', 17)
            << QString::number(r.gradationRate, 'g', 17)
            << QString::number(r.minSurfaceSizeFraction, 'g', 17)
            << QString::number(r.useGrading ? 1 : 0)
            << QString::number(r.useQualityCleanup ? 1 : 0)
            << QString::number(r.gradingPasses)
            << QString::number(r.cleanupPasses)
            << QString::number(r.coarsenFactor, 'g', 17)
            << QString::number(r.minFaceQuality, 'g', 17)
            << (r.strictMinFaceQuality ? QStringLiteral("strict") : QStringLiteral("warn"));
    };
    QStringList previewKeyParts = {
        QString::fromStdString(req.stlPath), QString::number(req.hMin)};
    appendRemeshKey(previewKeyParts);
    const QString previewKey = previewKeyParts.join('|');
    cfd::MesherRequest reqRun = req;
    auto* w = new QFutureWatcher<cfd::MesherOutcome>(this);
    m_genWatcher = w;
    const QString sourcePath = QString::fromStdString(req.stlPath);
    connect(w, &QFutureWatcher<cfd::MesherOutcome>::finished, this,
            [this, w, gen, sourcePath, previewKey]() {
        auto out = w->result();
        m_lastDomain = out.domain; // FD-P0-4: keep the resolved domain for the viewport
        if (m_genWatcher == w) m_genWatcher = nullptr;
        w->deleteLater();
        m_generating.store(false);
        if (gen != m_gen) return; // stale: superseded by load/unload/reset
        if (out.mode != MesherMode::Volume && !out.previewSurface.tris.empty()) {
            // Remesh preview: display-only surface, no solver session.
            // Stored verbatim: the next volume generation with the
            // same settings reuses exactly this surface.
            unloadInternal(false);
            m_previewSurface = out.previewSurface;
            m_previewKey = previewKey;
            m_mesh = std::move(out.result);
            m_session = nullptr;
            m_meshIsGenerated = false;
            m_meshFromStlGeneration = true;
            m_remeshedSurfaceMesh = m_mesh.renderMesh
                ? m_mesh.renderMesh
                : surfaceMeshToRenderMesh(out.previewSurface);
            m_volumeMesh.reset(); // a surface remesh supersedes any old volume
            m_meshPath = sourcePath;
            m_meshName = QStringLiteral("Generated from ") + QFileInfo(sourcePath).fileName();
            m_embeddedMesh.clear();
            m_casePath.clear();
            m_caseDir = QFileInfo(sourcePath).absolutePath();
            m_tempDir.reset();
            m_patchBCs.clear();
            for (const auto& patch : m_mesh.patches) {
                cfd::PatchBC pbc;
                pbc.patchName = patch.name;
                pbc.type = cfd::BCType::WallNoSlip;
                m_patchBCs.push_back(pbc);
            }
            m_lastMesherReport = QString::fromStdString(out.report);
            m_lastMesherSummary = QString::fromStdString(out.summary);
            setStlSource(sourcePath);
            emit meshLoaded();
            emit meshGenerationFinished(true);
            return;
        }
        if (!out.result.error.empty() || (!out.result.mesh2 && !out.result.mesh3)) {
            setError(QString::fromStdString(
                out.result.error.empty() ? std::string("Mesh generation failed")
                                         : out.result.error));
            emit meshGenerationFinished(false);
            return;
        }
        const QString displayName =
            QStringLiteral("Generated from ") + QFileInfo(sourcePath).fileName();
        m_volumeMesh = out.result.mesh3 ? out.result.renderMesh : nullptr;
        m_remeshedSurfaceMesh = !out.previewSurface.tris.empty()
            ? surfaceMeshToRenderMesh(out.previewSurface)
            : (out.result.mesh3 ? nullptr : out.result.renderMesh);
        const bool ok = installMeshResult(std::move(out.result), displayName, sourcePath,
                                          true, true);
        if (ok) {
            m_meshIsGenerated = true;
            m_lastMesherReport = QString::fromStdString(out.report);
            m_lastMesherSummary = QString::fromStdString(out.summary);
        } else {
            m_volumeMesh.reset();
            m_remeshedSurfaceMesh.reset();
        }
        emit meshGenerationFinished(ok);
    });
    auto fut = QtConcurrent::run([this, gen, reqRun]() {
        cfd::MesherProgress prog = [this, gen](int pct, const char* stage) {
            const QString stageName = stage ? QString::fromUtf8(stage) : QString();
            QMetaObject::invokeMethod(
                this,
                [this, gen, pct, stageName]() {
                    if (gen == m_gen) emit meshGenerationProgress(pct, stageName);
                },
                Qt::QueuedConnection);
        };
        try {
            return generateMeshFromStl(reqRun, prog);
        } catch (const std::exception& ex) {
            cfd::MesherOutcome out;
            out.result.error = std::string("Mesh generation failed: ") + ex.what();
            return out;
        } catch (...) {
            cfd::MesherOutcome out;
            out.result.error = "Mesh generation failed: unknown error";
            return out;
        }
    });
    w->setFuture(fut);
    emit meshGenerationStarted();
    return true;
}

void CfdController::setStlSource(const QString& path) {
    if (m_stlSourcePath == path) return;
    if (!m_stlSourcePath.isEmpty()) {
        // A different input STL invalidates any previously generated views.
        m_remeshedSurfaceMesh.reset();
        m_volumeMesh.reset();
    }
    m_stlSourcePath = path;
    emit stlSourceChanged();
}

bool CfdController::installMeshResult(cfd::MeshLoadResult&& res, const QString& displayName,
                                      const QString& sourcePath, bool stlSource,
                                      bool generatedFromStl) {
    // The install replaces the previous mesh; the STL source is set from the
    // loaded/generated file below, so the teardown must not emit a spurious
    // "cleared" that the page would re-parse before the new source arrives.
    // Set the generation flag before installing/emitting meshLoaded(): the
    // CFD page reads it to decide whether to keep the source STL in the viewer.
    m_meshFromStlGeneration = generatedFromStl;
    unloadInternal(false);
    m_mesh = std::move(res);
    m_session = cfd::makeSession(m_mesh);
    if (!m_session) {
        m_mesh = cfd::MeshLoadResult{};
        setStlSource(QString());
        setError("Unsupported mesh.");
        return false;
    }
    m_meshPath = sourcePath;
    m_meshName = displayName;
    m_embeddedMesh.clear();
    m_casePath.clear();
    m_caseDir = QFileInfo(sourcePath).absolutePath();
    m_tempDir.reset();

    m_patchBCs.clear();
    for (const auto& patch : m_mesh.patches) {
        cfd::PatchBC pbc;
        pbc.patchName = patch.name;
        pbc.type = cfd::BCType::WallNoSlip;
        m_patchBCs.push_back(pbc);
    }

    setStlSource(stlSource ? sourcePath : QString());

    emit meshLoaded();
    return true;
}

bool CfdController::run(bool continueFromState, bool stepOnce) {
    if (!continueFromState) clearMonitorHistory();
    m_lastError.clear();
    if (m_running.load()) {
        setError("A solve is already running.");
        return false;
    }
    if (m_generating.load()) {
        setError("Stop mesh generation before running a solve.");
        return false;
    }
    if (!m_session || !m_mesh.renderMesh) {
        setError("No mesh loaded.");
        return false;
    }

    // Join the previous run's helper threads, then keep its final state (the
    // session still owns it) before starting a new solver.
    stopWorkers();
    captureLiveState();

    // Pre-v10 case files carry no residual normalization state: synthesize
    // the last scaled values from the restored monitor history so the
    // continued run keeps the same residual scaling instead of snapping
    // to 1.0. (k/omega history points are raw residuals, not scaled —
    // leave those targets unset.)
    if (continueFromState && !m_state.hasLastResid) {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        if (!m_monitorHistory.empty()) {
            const MonitorPoint& last = m_monitorHistory.back();
            m_state.hasLastResid = true;
            m_state.lastCont = last.continuity;
            m_state.lastMomU = last.momU;
            m_state.lastMomV = last.momV;
            m_state.lastMomW = last.momW;
        }
    }

    m_cancel.store(false);
    m_latestStep.store(nullptr);
    m_latestFrameSlot.store(nullptr);

    const uint64_t gen = ++m_gen;

    auto settings = m_settings;
    auto base = m_mesh.renderMesh;
    auto patchBCs = m_patchBCs;
    auto* session = m_session.get();

    int prevIteration = 0;
    double prevCont = 0.0, prevMom = 0.0;
    if (continueFromState && session) {
        prevIteration = session->lastIterations();
        prevCont = session->finalNormalizedContinuityResidual();
        const auto moms = session->finalMomentumResiduals();
        prevMom = std::max(moms[0], std::max(moms[1], moms[2]));
        // A Continue asks for the configured budget *again*, not a new total.
        if (!settings.transient.enabled)
            settings.stopping.steady.maxIterations += prevIteration;
    }

    // Honor the user's thread-count choice (0 = OpenMP/Eigen default).
    const int requestedThreads = settings.numThreads;
    const int threadCount = requestedThreads > 0 ? requestedThreads : omp_get_max_threads();
    if (threadCount > 0) {
        omp_set_num_threads(threadCount);
        Eigen::setNbThreads(threadCount);
    }

    // Resolve a relative PVD path against the case/mesh directory.
    const QString baseDir = !m_caseDir.isEmpty()
        ? m_caseDir
        : QFileInfo(m_meshPath).absolutePath();
    if (!settings.transient.pvdFile.empty()) {
        settings.transient.pvdFile =
            resolvePvdPath(QString::fromStdString(settings.transient.pvdFile), baseDir)
                .toStdString();
    }

    cfd::RunHooks hooks;
    hooks.iteration = [this, gen](int iter, double cont, double mom) {
        if (gen != m_gen) return;
        if (m_cancel.load()) return;
        emit progress(iter, cont, mom);
        if (m_session) {
            auto moms = m_session->finalMomentumResiduals();
            int dim = m_session->dim();
            bool hasTurb = m_session->hasTurbulence();
            double k = m_session->finalKResidual();
            double omega = m_session->finalOmegaResidual();
            double yPlus = m_session->maxYPlus();
            bool hasEnergy = m_session->hasEnergy();
            double energy = m_session->finalEnergyResidual();
            {
                std::lock_guard<std::mutex> lock(m_monitorMutex);
                MonitorPoint pt;
                pt.iteration = iter;
                pt.time = currentTime();
                pt.continuity = cont;
                pt.momU = moms[0]; pt.momV = moms[1]; pt.momW = moms[2];
                pt.k = k; pt.omega = omega;
                pt.maxYPlus = yPlus;
                pt.hasTurbulence = hasTurb;
                pt.energy = energy;
                pt.hasEnergy = hasEnergy;
                pt.dim = dim;
                m_monitorHistory.push_back(pt);
            }
            emit residualsUpdated(iter, currentTime(), dim, cont,
                                  moms[0], moms[1], moms[2],
                                  k, omega, yPlus, hasTurb, energy, hasEnergy);
        }
    };
    // Frame bus (Phase 2): the solver publishes a self-contained snapshot each
    // time step (transient) or iteration (steady); the render-prep thread builds
    // the mesh off the UI thread. The render cadence is controlled by
    // settings.visualizationInterval in the render-prep loop below, and is
    // independent of the disk writer's writeInterval.
    hooks.frame = [this, gen](const cfd::SolutionSnapshot& snapshot) {
        if (gen != m_gen) return;
        if (m_cancel.load()) return;
        m_lastTime.store(snapshot.time);
        auto step = std::make_shared<TransientStep>();
        step->step = snapshot.step;
        step->time = snapshot.time;
        step->state = std::make_shared<const cfd::SolutionSnapshot>(snapshot);
        step->gen = gen;
        m_latestStep.store(std::shared_ptr<const TransientStep>(step));
    };

    std::string startError;
    if (!session->startRun(settings, patchBCs, m_state, hooks, startError,
                           prevIteration, prevCont, prevMom)) {
        setError(QString::fromStdString(startError.empty()
                     ? "The run could not be started." : startError));
        return false;
    }

    // Park after one iteration/step: the worker has not been launched yet, so
    // the solver will observe this before its first boundary.
    if (stepOnce) session->requestStep();

    m_lastTime.store(settings.transient.enabled && m_state.transientValid
                         ? m_state.time : 0.0);

    // Publish frames for both transient (per time step) and steady (per
    // iteration) runs, gated by the Result Update Policy. Disk output
    // (writeInterval / .pvd) is independent of this cadence.
    m_renderPrepRunning.store(true);
    m_renderPrepThread = std::thread([this, gen, session, base, settings, patchBCs]() {
        std::shared_ptr<const TransientStep> last;
        const int vizInterval = settings.visualizationInterval > 0
            ? settings.visualizationInterval : 1;
        const bool wantSteps =
            settings.resultUpdateMode == cfd::CaseSettings::ResultUpdateMode::EveryNSteps;
        const bool wantTime =
            settings.resultUpdateMode == cfd::CaseSettings::ResultUpdateMode::EveryNTime;
        const double timeInterval = settings.resultUpdateTimeInterval;
        // -inf so the very first published frame always goes through.
        double lastPublishedTime = -std::numeric_limits<double>::infinity();
        while (m_renderPrepRunning.load() && gen == m_gen && !m_cancel.load()) {
            auto step = m_latestStep.load();
            if (!step || step == last || step->gen != gen) {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                continue;
            }
            if (m_cancel.load() || gen != m_gen) break;
            const bool stepDue = wantSteps && step->step % vizInterval == 0;
            const bool timeDue = wantTime &&
                step->time - lastPublishedTime >= timeInterval;
            if (!stepDue && !timeDue) {
                last = step;
                continue;
            }
            auto rm = session->buildResult(base, *step->state, settings, patchBCs);
            if (m_cancel.load() || gen != m_gen) break;
            if (rm) {
                // Publish mesh + post-field snapshot + status as ONE immutable
                // slot: the GUI then always sees a consistent time step, and
                // nothing here touches RenderSettings.
                auto slot = std::make_shared<CfdFrameSlot>();
                slot->mesh = rm;
                slot->step = step->step;
                slot->time = step->time;
                slot->gen = gen;
                if (m_postExtractor) {
                    auto res = m_postExtractor(*rm);
                    if (res.keepExisting) {
                        auto prev = m_latestFrameSlot.load();
                        slot->computed = prev ? prev->computed : nullptr;
                    } else {
                        slot->computed = res.ok ? res.snapshot : nullptr;
                        slot->postStatus = std::move(res.status);
                        slot->postExtracted = true;
                    }
                }
                m_latestFrameSlot.store(std::move(slot));
                if (timeDue) lastPublishedTime = step->time;
            }
            last = step;
        }
    });
    if (settings.transient.enabled && settings.transient.writeInterval > 0) {
        m_diskWriterRunning.store(true);

        // One PVD path for the whole run; default next to the case/mesh. Carry
        // forward the entries of an existing .pvd so a continued run appends
        // instead of overwriting the earlier frames.
        const QString pvdPath = resolvePvdPath(
            QString::fromStdString(settings.transient.pvdFile), baseDir);
        QString baseName = pvdPath;
        if (baseName.endsWith(".pvd", Qt::CaseInsensitive))
            baseName.chop(4);
        const std::vector<PvdEntry> existing = readExistingPvd(pvdPath);
        const int wi = settings.transient.writeInterval;

        m_diskWriterThread = std::thread([this, gen, session, baseName, pvdPath,
                                          existing, wi]() {
            std::vector<PvdEntry> entries = existing;
            int lastSeen = -1;
            const std::string ext = session->outputExtension();
            while (m_diskWriterRunning.load() && gen == m_gen && !m_cancel.load()) {
                auto step = m_latestStep.load();
                if (!step || step->gen != gen) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                const int stepIndex = step->step;
                if (stepIndex == lastSeen) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(1));
                    continue;
                }
                lastSeen = stepIndex;
                if (stepIndex % wi != 0) continue;

                const std::string fname =
                    (baseName + "_" + QString::number(stepIndex)).toStdString() + ext;
                session->exportVtu(fname, *step->state);
                entries.push_back({std::to_string(step->time), fname});
                writePvd(pvdPath.toStdString(), entries);
                std::cout << "  [transient] VTK written to: " << fname << " (pvd updated)\n";

                if (step->state->hasTurbulence()) {
                    std::string turbFile = baseName.toStdString() + "_turb_"
                        + std::to_string(stepIndex) + ext;
                    session->exportTurbulence(turbFile, *step->state);
                }
            }
        });
    }

    auto* w = new QFutureWatcher<void>(this);
    m_solveWatcher = w;
    connect(w, &QFutureWatcher<void>::finished, this,
            [this, w, gen, session, settings]() {
        if (m_solveWatcher == w) m_solveWatcher = nullptr;
        w->deleteLater();
        m_renderPrepRunning.store(false);
        if (m_renderPrepThread.joinable()) m_renderPrepThread.join();
        m_diskWriterRunning.store(false);
        if (m_diskWriterThread.joinable()) m_diskWriterThread.join();
        m_running.store(false);
        if (gen != m_gen) {
            // The solve was interrupted by a reset/clear while running.
            // session->clear() was intentionally skipped in resetSolutionState()
            // to avoid a data race with the still-running solve().  The solve
            // thread has now fully exited, so it is safe to clean up here, and
            // we emit finished() so CfdCasePage can restore its UI state.
            if (m_session) m_session->clear();
            emit finished("Interrupted");
            return;
        }

        // The solve is no longer writing: snapshot the final state so Save and
        // a subsequent Run both see it.
        captureLiveState();
        m_lastTime.store(session->currentTime());

        const cfd::SessionStatus st = session->status();
        if (st == cfd::SessionStatus::Cancelled) {
            emit finished("Cancelled");
            return;
        }
        if (st == cfd::SessionStatus::Aborted) {
            emit finished("Solve aborted: the residual diverged or went non-finite");
            return;
        }
        if (settings.transient.enabled) {
            if (st == cfd::SessionStatus::Completed) {
                emit finished(QString("Transient run complete (t = %1 s, step %2)")
                                  .arg(session->currentTime(), 0, 'g', 8)
                                  .arg(session->currentStep()));
            } else {
                emit finished(QString("Transient run stopped before the end time (t = %1 s)")
                                  .arg(session->currentTime(), 0, 'g', 8));
            }
            return;
        }
        // Steady: report the VERDICT, not just "the run ended". The residuals
        // quoted are the SCALED values the tolerance was applied to. The old
        // message printed the raw continuity (which the gate never used) and
        // omitted momentum entirely, so a stalled run whose momentum residual
        // was still > tolerance looked converged.
        const double cont = session->finalNormalizedContinuityResidual();
        const auto moms = session->finalMomentumResiduals();
        const double mom = std::max(moms[0], std::max(moms[1], moms[2]));
        const int iters = session->lastIterations();
        switch (st) {
        case cfd::SessionStatus::Converged:
            emit finished(QString("Converged in %1 iterations (scaled continuity %2, momentum %3)")
                              .arg(iters).arg(cont, 0, 'g', 4).arg(mom, 0, 'g', 4));
            break;
        case cfd::SessionStatus::NotConverged:
            emit finished(QString("NOT converged: iteration limit (%1) reached (scaled continuity %2, momentum %3)")
                              .arg(iters).arg(cont, 0, 'g', 4).arg(mom, 0, 'g', 4));
            break;
        default:
            emit finished("Solve finished");
            break;
        }
    });

    auto fut = QtConcurrent::run([this, gen, session, threadCount]() {
        // omp_set_num_threads() sets the ICV of the *calling* thread only, so
        // applying it above (on the controller thread) never reached the
        // OpenMP regions inside session->solve(). Re-apply it here, on the
        // worker that actually runs the solver, or the Threads setting is
        // silently ignored and amgcl/Eigen use the runtime default.
        if (threadCount > 0) {
            omp_set_num_threads(threadCount);
            Eigen::setNbThreads(threadCount);
        }
        if (gen != m_gen) return;
        session->solve();
    });
    m_running.store(true);
    w->setFuture(fut);
    return true;
}

std::shared_ptr<const RenderMesh> CfdController::initialize(double ux, double uy, double p,
                                                           double k, double omega) {
    m_monitorHistory.clear();
    cfd::InitConditions ic;
    ic.ux = ux;
    ic.uy = uy;
    ic.uz = 0.0;
    ic.pressure = p;
    ic.k = k;
    ic.omega = omega;
    return initialize(ic);
}

std::shared_ptr<const RenderMesh> CfdController::initialize(const cfd::InitConditions& ic) {
    m_monitorHistory.clear();
    if (m_running.load()) {
        setError("Stop the current run before initializing.");
        return nullptr;
    }
    if (!m_session || !m_mesh.renderMesh) {
        setError("No mesh loaded.");
        return nullptr;
    }
    stopWorkers();

    resetSolutionState();
    m_state = m_session->initialize(ic, m_settings);
    // The old report samples described the previous solution; the report
    // definitions stay so recording can continue on the new one.
    clearReportHistory();
    emit solutionInitialized();
    return m_session->buildResult(m_mesh.renderMesh, m_state, m_settings, m_patchBCs);
}

void CfdController::cancel() {
    // Runs on the GUI thread: only signal. Joining here would freeze the UI for
    // however long the current frame build / VTK write takes; the solve-future
    // continuation (and run()/initialize()/the destructor) own the joins.
    m_cancel.store(true);
    m_renderPrepRunning.store(false);
    m_diskWriterRunning.store(false);
    if (m_session) m_session->requestCancel();
}

void CfdController::pause() {
    if (m_session) m_session->requestPause();
    emit pauseRequested();
}

void CfdController::resume() {
    if (m_session) m_session->requestResume();
    emit resumed();
}

void CfdController::step() {
    if (m_session) m_session->requestStep();
    emit stepRequested();
}

bool CfdController::isPaused() const {
    return m_session && m_session->isPaused();
}

bool CfdController::isPausedSettled() const {
    return m_session && m_session->isPausedSettled();
}

int CfdController::currentStep() const {
    if (m_running.load() && !isPausedSettled()) return latestStep();
    if (m_session) return m_session->currentStep();
    return m_state.transientValid ? m_state.step : 0;
}

double CfdController::currentTime() const {
    if (m_running.load() && !isPausedSettled()) return latestTime();
    if (m_session) return m_session->currentTime();
    return m_state.transientValid ? m_state.time : 0.0;
}

void CfdController::exportVtu(const QString& path) {
    m_lastError.clear();
    if (!m_session || !m_mesh.renderMesh) {
        setError("No mesh loaded.");
        return;
    }
    if (m_running.load() && !(isPaused() && isPausedSettled())) {
        setError("Pause the run before exporting.");
        return;
    }
    captureLiveState();
    if (!m_state.hasFields()) {
        setError("No solution to export. Run the solver first.");
        return;
    }
    try {
        m_session->exportVtu(path.toStdString(), m_state);
    } catch (const std::exception& e) {
        setError(QString::fromStdString(e.what()));
    }
}

void CfdController::exportCgns(const QString& path) {
    m_lastError.clear();
    if (!m_mesh.mesh3) {
        setError("No 3D mesh loaded to export.");
        return;
    }
    std::string error;
    if (!writeCgnsMeshFile(path.toStdString(), *m_mesh.mesh3, error))
        setError(QString::fromStdString(error));
}

// --- Case I/O -------------------------------------------------------------

bool CfdController::saveCase(const QString& path) {
    m_lastError.clear();
    if (!m_session || !m_mesh.renderMesh) {
        setError("No mesh loaded.");
        return false;
    }
    // Generated meshes serialize to CGNS from memory below (the STL
    // source file must not be embedded as the mesh payload).
    if (m_running.load() && !(isPaused() && isPausedSettled())) {
        setError("Pause the run before saving. A Save is allowed once the solver has "
                 "stopped at a step boundary.");
        return false;
    }

    // A save while paused must capture the solver's current state, otherwise
    // the file would contain the state from the start of the run.
    captureLiveState();

    QByteArray meshBytes = m_embeddedMesh;
    QString meshName = m_meshName;
    if (m_meshIsGenerated) {
        std::string error;
        const std::string bytes =
            m_mesh.mesh3 ? serializeGeneratedMesh3(*m_mesh.mesh3, error) : std::string();
        if (bytes.empty()) {
            setError(QString::fromStdString(
                error.empty() ? std::string("Could not serialize generated mesh to CGNS.")
                              : error));
            return false;
        }
        meshBytes = QByteArray(bytes.data(), static_cast<qsizetype>(bytes.size()));
    } else if (meshBytes.isEmpty()) {
        if (m_meshPath.isEmpty()) {
            setError("The mesh has no source file to embed.");
            return false;
        }
        QFile meshFile(m_meshPath);
        if (!meshFile.open(QIODevice::ReadOnly)) {
            setError("Cannot read the mesh file.");
            return false;
        }
        meshBytes = meshFile.readAll();
        if (meshName.isEmpty()) meshName = QFileInfo(m_meshPath).fileName();
    }
    if (meshName.isEmpty()) meshName = "mesh";

    const QByteArray settingsBytes = cfd::serializeCaseSettings(m_settings, m_patchBCs);

    const int dim = m_session->dim();
    const std::size_t n = m_session->cells();
    const bool hasResult = m_state.hasFields() && m_state.dim == dim && m_state.cells == n;
    const bool hasTurb = hasResult && m_settings.turbulence && m_state.hasTurbulence();
    const bool hasEnergyState = hasResult && m_settings.energy && m_state.energy.matches(n);

    QSaveFile out(path);
    if (!out.open(QIODevice::WriteOnly)) {
        setError("Cannot open the case file for writing.");
        return false;
    }
    QDataStream ds(&out);
    ds.setByteOrder(QDataStream::LittleEndian);
    ds << QString("SCFD");
    ds << kScfdVersion;
    ds << meshName;
    ds << (qint32)dim;
    ds << (qint64)meshBytes.size();
    ds.writeRawData(meshBytes.constData(), meshBytes.size());
    ds << (qint64)settingsBytes.size();
    ds.writeRawData(settingsBytes.constData(), settingsBytes.size());
    ds << hasResult;
    if (hasResult) {
        ds << (qint64)n;
        for (int d = 0; d < dim; ++d)
            for (std::size_t i = 0; i < n; ++i) ds << m_state.velocity[d][i];
        for (std::size_t i = 0; i < n; ++i) ds << m_state.pressure[i];
        ds << hasTurb;
        if (hasTurb) {
            for (std::size_t i = 0; i < n; ++i) ds << m_state.turbulence.k[i];
            for (std::size_t i = 0; i < n; ++i) ds << m_state.turbulence.omega[i];
            for (std::size_t i = 0; i < n; ++i) ds << m_state.turbulence.nut[i];
        }
        ds << hasEnergyState;
        if (hasEnergyState) {
            for (std::size_t i = 0; i < n; ++i) ds << m_state.energy.temperature[i];
        }
    }

    // Only a transient case carries a transient clock. If the user switched the
    // mode after a transient run, do not persist a clock the settings deny.
    const bool hasTransientState = m_settings.transient.enabled && m_state.transientValid;
    ds << hasTransientState;
    if (hasTransientState) {
        ds << m_state.time;
        ds << m_state.dt;
        ds << m_state.dtPrev;
        ds << (qint32)m_state.step;
        const bool hasTurbHistory = m_state.hasTurbulenceHistory();
        ds << hasTurbHistory;
        if (hasTurbHistory) {
            for (std::size_t i = 0; i < n; ++i) ds << m_state.turbulence.kNM1[i];
            for (std::size_t i = 0; i < n; ++i) ds << m_state.turbulence.omegaNM1[i];
        }
        const bool hasEnergyHistory = m_state.hasEnergyHistory();
        ds << hasEnergyHistory;
        if (hasEnergyHistory) {
            for (std::size_t i = 0; i < n; ++i) ds << m_state.energy.temperatureNM1[i];
        }
        const bool hasVelocityHistory = m_state.hasVelocityHistorySized();
        ds << hasVelocityHistory;
        if (hasVelocityHistory) {
            for (int d = 0; d < dim; ++d)
                for (std::size_t i = 0; i < n; ++i) ds << m_state.velocityNM1[d][i];
        }
    }

    // Residual normalization state (v10+): refs + last scaled values, so a
    // continued run after restore keeps the same residual scaling.
    {
        const bool hasResidState = hasResult && (m_state.hasResidRefs || m_state.hasLastResid);
        ds << hasResidState;
        if (hasResidState) {
            ds << m_state.hasResidRefs;
            if (m_state.hasResidRefs) {
                ds << m_state.contResidRef;
                ds << m_state.momResidRef[0] << m_state.momResidRef[1] << m_state.momResidRef[2];
                ds << m_state.kResidRef << m_state.omegaResidRef << m_state.energyResidRef;
                ds << (qint64)m_state.contRefSamples << (qint64)m_state.momRefSamples
                   << (qint64)m_state.turbRefSamples << (qint64)m_state.energyRefSamples;
            }
            ds << m_state.hasLastResid;
            if (m_state.hasLastResid) {
                ds << m_state.lastCont << m_state.lastMomU << m_state.lastMomV << m_state.lastMomW;
                ds << m_state.lastK << m_state.lastOmega << m_state.lastEnergy;
            }
        }
    }

    // Monitor/residual history.
    {
        std::lock_guard<std::mutex> lock(m_monitorMutex);
        const bool hasMon = !m_monitorHistory.empty();
        ds << hasMon;
        if (hasMon) {
            ds << (qint64)m_monitorHistory.size();
            ds << (qint32)m_monitorHistory.front().dim;
            for (const auto& pt : m_monitorHistory) {
                ds << (qint32)pt.iteration;
                ds << pt.time;
                ds << pt.continuity;
                ds << pt.momU; ds << pt.momV; ds << pt.momW;
                ds << pt.k; ds << pt.omega;
                ds << pt.hasTurbulence;
                ds << pt.energy << pt.hasEnergy;
            }
        }
        // Report monitor history (v8+): sparse named values.
        const bool hasReports = !m_reportHistory.empty();
        ds << hasReports;
        if (hasReports) {
            ds << (qint64)m_reportHistory.size();
            for (const auto& pt : m_reportHistory) {
                ds << pt.series;
                ds << (qint32)pt.iteration;
                ds << pt.time;
                ds << pt.value;
            }
        }
        // Report definitions (v9+): the history alone cannot be continued.
        ds << (qint64)m_reportSpecs.size();
        for (const auto& spec : m_reportSpecs) {
            ds << QString::fromStdString(spec.name);
            ds << (qint32)spec.type;
            ds << QString::fromStdString(spec.field);
            ds << (qint32)spec.patches.size();
            for (const auto& patch : spec.patches) ds << QString::fromStdString(patch);
            ds << spec.rhoRef << spec.uRef << spec.aRef << spec.lRef;
            ds << spec.dragDir.x << spec.dragDir.y << spec.dragDir.z;
            ds << spec.liftDir.x << spec.liftDir.y << spec.liftDir.z;
            ds << spec.sideDir.x << spec.sideDir.y << spec.sideDir.z;
            ds << spec.momentCenter.x << spec.momentCenter.y << spec.momentCenter.z;
        }
    }

    if (ds.status() != QDataStream::Ok || !out.commit()) {
        setError("Failed to write the case file.");
        return false;
    }

    // Remember the embedded source so a later save does not lose it (and does
    // not fall back to a temporary extraction path).
    m_embeddedMesh = meshBytes;
    m_meshName = meshName;
    m_casePath = path;
    m_caseDir = QFileInfo(path).absolutePath();
    return true;
}

bool CfdController::loadCase(const QString& path) {
    m_lastError.clear();
    if (m_running.load()) {
        setError("Stop the current run before loading a case.");
        return false;
    }

    QFile in(path);
    if (!in.open(QIODevice::ReadOnly)) {
        setError("Cannot open the case file.");
        return false;
    }
    QDataStream ds(&in);
    ds.setByteOrder(QDataStream::LittleEndian);

    QString magic;
    qint32 version = 0;
    ds >> magic >> version;
    if (ds.status() != QDataStream::Ok || magic != "SCFD") {
        setError("Not a SciRender CFD case file.");
        return false;
    }
    if (version < kScfdVersionReadMin || version > kScfdVersion) {
        setError(QString("Unsupported case format version %1 (this build reads versions %2 to %3). "
                         "Load the mesh and re-create the case.")
                     .arg(version).arg(kScfdVersionReadMin).arg(kScfdVersion));
        return false;
    }

    QString meshName;
    ds >> meshName;

    // v6 adds an explicit dimension. A v5 file predates 3D support, so it is
    // read as a 2D case; the mesh check below rejects a v5 file whose embedded
    // mesh turns out to be 3D.
    int fileDim = 2;
    if (version >= 6) {
        qint32 dimValue = 0;
        ds >> dimValue;
        if (ds.status() != QDataStream::Ok || (dimValue != 2 && dimValue != 3)) {
            setError("Corrupt case file (invalid dimension).");
            return false;
        }
        fileDim = dimValue;
    }

    qint64 meshSz = 0;
    ds >> meshSz;
    if (ds.status() != QDataStream::Ok || meshSz <= 0 || meshSz > kMaxMeshBytes) {
        setError("Corrupt case file (invalid mesh payload).");
        return false;
    }
    QByteArray meshBytes;
    meshBytes.resize((int)meshSz);
    if (ds.readRawData(meshBytes.data(), meshSz) != meshSz) {
        setError("Corrupt case file (truncated mesh payload).");
        return false;
    }

    qint64 settingsSz = 0;
    ds >> settingsSz;
    if (ds.status() != QDataStream::Ok || settingsSz < 0 || settingsSz > kMaxSettingsBytes) {
        setError("Corrupt case file (invalid settings payload).");
        return false;
    }
    QByteArray settingsBytes;
    settingsBytes.resize((int)settingsSz);
    if (ds.readRawData(settingsBytes.data(), settingsSz) != settingsSz) {
        setError("Corrupt case file (truncated settings payload).");
        return false;
    }

    cfd::CaseSettings newSettings;
    std::vector<cfd::PatchBC> newBCs;
    if (!cfd::deserializeCaseSettings(settingsBytes, newSettings, newBCs)) {
        setError("Corrupt case file (invalid settings).");
        return false;
    }

    // Materialise the embedded mesh under a controller-owned temporary
    // directory. The .scfd bytes stay in m_embeddedMesh, so the display name is
    // never replaced by this random file name.
    auto tempDir = std::make_unique<QTemporaryDir>();
    if (!tempDir->isValid()) {
        setError("Cannot create a temporary directory for the embedded mesh.");
        return false;
    }
    QString ext = meshExtension(meshName, meshBytes);
    const QString tempPath = tempDir->filePath("mesh." + ext);
    {
        QFile mf(tempPath);
        if (!mf.open(QIODevice::WriteOnly) || mf.write(meshBytes) != meshBytes.size()) {
            setError("Cannot write the embedded mesh.");
            return false;
        }
    }
    cfd::MeshLoadResult newMesh = cfd::loadMesh(tempPath.toStdString());
    if (!newMesh.error.empty() || (!newMesh.mesh2 && !newMesh.mesh3) || !newMesh.renderMesh) {
        setError(QString::fromStdString(newMesh.error.empty()
                     ? "The embedded mesh could not be loaded." : newMesh.error));
        return false;
    }

    // The case dimension must match the embedded mesh. This also rejects a v5
    // file whose embedded mesh is 3D (v5 implied 2D).
    const int meshDim = newMesh.mesh3 ? 3 : 2;
    if (fileDim != meshDim) {
        setError(QString("The case is %1D but its embedded mesh is %2D.")
                     .arg(fileDim).arg(meshDim));
        return false;
    }
    const std::size_t nCells = newMesh.mesh3 ? newMesh.mesh3->nCells()
                                             : newMesh.mesh2->nCells();

    cfd::SolutionSnapshot state;
    state.dim = fileDim;
    state.cells = nCells;

    bool hasResult = false;
    ds >> hasResult;
    if (ds.status() != QDataStream::Ok) {
        setError("Corrupt case file (missing result block).");
        return false;
    }
    if (hasResult) {
        qint64 n = 0;
        ds >> n;
        if (ds.status() != QDataStream::Ok || n != (qint64)nCells) {
            setError(QString("The case fields do not match the mesh (%1 cells in the file, "
                             "%2 in the mesh).").arg(n).arg(nCells));
            return false;
        }
        state.velocity.assign(fileDim, std::vector<double>(nCells, 0.0));
        state.pressure.assign(nCells, 0.0);
        for (int d = 0; d < fileDim; ++d)
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.velocity[d][i] = v; }
        for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.pressure[i] = v; }

        bool hasTurb = false;
        ds >> hasTurb;
        if (ds.status() != QDataStream::Ok) {
            setError("Corrupt case file (truncated result block).");
            return false;
        }
        if (hasTurb) {
            state.turbulence.k.resize(nCells);
            state.turbulence.omega.resize(nCells);
            state.turbulence.nut.resize(nCells);
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.turbulence.k[i] = v; }
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.turbulence.omega[i] = v; }
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.turbulence.nut[i] = v; }
            if (ds.status() != QDataStream::Ok) {
                setError("Corrupt case file (truncated turbulence block).");
                return false;
            }
            state.turbulence.valid = newSettings.turbulence;
            if (!state.turbulence.valid) state.turbulence.clear();
        }
        if (version >= 11) {
            bool hasEnergyState = false;
            ds >> hasEnergyState;
            if (ds.status() != QDataStream::Ok) {
                setError("Corrupt case file (missing energy block).");
                return false;
            }
            if (hasEnergyState) {
                state.energy.temperature.resize(nCells);
                for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.energy.temperature[i] = v; }
                if (ds.status() != QDataStream::Ok) {
                    setError("Corrupt case file (truncated energy block).");
                    return false;
                }
                state.energy.valid = newSettings.energy;
                if (!state.energy.valid) state.energy.clear();
            }
        }
    }

    // Transient state.
    bool hasTransientState = false;
    ds >> hasTransientState;
    if (ds.status() != QDataStream::Ok) {
        setError("Corrupt case file (missing transient block).");
        return false;
    }
    if (hasTransientState) {
        qint32 step = 0;
        double t = 0.0, dt = 0.0, dtPrev = 0.0;
        ds >> t >> dt >> dtPrev >> step;
        bool hasTurbHistory = false;
        ds >> hasTurbHistory;
        if (hasTurbHistory) {
            state.turbulence.kNM1.resize(nCells);
            state.turbulence.omegaNM1.resize(nCells);
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.turbulence.kNM1[i] = v; }
            for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.turbulence.omegaNM1[i] = v; }
            state.turbulence.hasHistory = true;
        }
        if (version >= 11) {
            bool hasEnergyHistory = false;
            ds >> hasEnergyHistory;
            if (hasEnergyHistory) {
                state.energy.temperatureNM1.resize(nCells);
                for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.energy.temperatureNM1[i] = v; }
                state.energy.hasHistory = true;
            }
        }
        bool hasVelocityHistory = false;
        ds >> hasVelocityHistory;
        if (hasVelocityHistory) {
            state.velocityNM1.assign(fileDim, std::vector<double>(nCells, 0.0));
            for (int d = 0; d < fileDim; ++d)
                for (std::size_t i = 0; i < nCells; ++i) { double v; ds >> v; state.velocityNM1[d][i] = v; }
            state.hasVelocityHistory = true;
        }
        if (ds.status() != QDataStream::Ok) {
            setError("Corrupt case file (truncated transient state).");
            return false;
        }
        state.transientValid = hasResult;
        state.time = t;
        state.dt = dt;
        state.dtPrev = dtPrev;
        state.step = step;
    }
    // Residual normalization state (v10+; absent in older files, where the
    // solver seeds refs from the monitor history's last scaled values).
    if (version >= 10) {
        bool hasResidState = false;
        ds >> hasResidState;
        if (ds.status() != QDataStream::Ok) {
            setError("Corrupt case file (missing residual-state block).");
            return false;
        }
        if (hasResidState) {
            bool hasRefs = false;
            ds >> hasRefs;
            state.hasResidRefs = hasRefs;
            if (hasRefs) {
                qint64 cSamples = 0, mSamples = 0, tSamples = 0;
                ds >> state.contResidRef;
                ds >> state.momResidRef[0] >> state.momResidRef[1] >> state.momResidRef[2];
                ds >> state.kResidRef >> state.omegaResidRef;
                if (version >= 11) ds >> state.energyResidRef;
                ds >> cSamples >> mSamples >> tSamples;
                state.contRefSamples = (std::size_t)std::max<qint64>(0, cSamples);
                state.momRefSamples = (std::size_t)std::max<qint64>(0, mSamples);
                state.turbRefSamples = (std::size_t)std::max<qint64>(0, tSamples);
                if (version >= 11) {
                    qint64 eSamples = 0;
                    ds >> eSamples;
                    state.energyRefSamples = (std::size_t)std::max<qint64>(0, eSamples);
                }
            }
            bool hasLast = false;
            ds >> hasLast;
            state.hasLastResid = hasLast;
            if (hasLast) {
                ds >> state.lastCont >> state.lastMomU >> state.lastMomV >> state.lastMomW;
                ds >> state.lastK >> state.lastOmega;
                if (version >= 11) ds >> state.lastEnergy;
            }
            if (ds.status() != QDataStream::Ok) {
                setError("Corrupt case file (truncated residual-state block).");
                return false;
            }
        }
    }
    std::vector<MonitorPoint> loadedMonitorHistory;
    std::vector<ReportHistoryPoint> loadedReportHistory;
    std::vector<cfd::ReportSpec> loadedReportSpecs;
    if (version >= 7) {
        bool hasMonitorHistory = false;
        ds >> hasMonitorHistory;
        if (hasMonitorHistory) {
            qint64 nmon = 0;
            ds >> nmon;
            qint32 monDim = 0;
            ds >> monDim;
            if (ds.status() != QDataStream::Ok || nmon < 0) {
                setError("Corrupt case file (invalid monitor history).");
                return false;
            }
            loadedMonitorHistory.reserve((std::size_t)nmon);
            for (qint64 i = 0; i < nmon; ++i) {
                MonitorPoint pt;
                qint32 iter = 0;
                ds >> iter;
                pt.iteration = iter;
                ds >> pt.time >> pt.continuity >> pt.momU >> pt.momV >> pt.momW >> pt.k >> pt.omega;
                ds >> pt.hasTurbulence;
                if (version >= 11) ds >> pt.energy >> pt.hasEnergy;
                pt.dim = monDim;
                loadedMonitorHistory.push_back(pt);
                if (ds.status() != QDataStream::Ok) {
                    setError("Corrupt case file (truncated monitor history).");
                    return false;
                }
            }
        }
    }
    if (version >= 8) {
        bool hasReports = false;
        ds >> hasReports;
        if (hasReports) {
            qint64 nrep = 0;
            ds >> nrep;
            if (ds.status() != QDataStream::Ok || nrep < 0 || nrep > kMaxReportHistoryPoints) {
                setError("Corrupt case file (invalid report history).");
                return false;
            }
            loadedReportHistory.reserve((std::size_t)nrep);
            for (qint64 i = 0; i < nrep; ++i) {
                ReportHistoryPoint pt;
                qint32 iter = 0;
                ds >> pt.series >> iter >> pt.time >> pt.value;
                pt.iteration = iter;
                if (ds.status() != QDataStream::Ok) {
                    setError("Corrupt case file (truncated report history).");
                    return false;
                }
                loadedReportHistory.push_back(std::move(pt));
            }
        }
    }
    if (version >= 9) {
        qint64 nspec = 0;
        ds >> nspec;
        if (ds.status() != QDataStream::Ok || nspec < 0 || nspec > 10000) {
            setError("Corrupt case file (invalid report definitions).");
            return false;
        }
        loadedReportSpecs.reserve((std::size_t)nspec);
        for (qint64 i = 0; i < nspec; ++i) {
            cfd::ReportSpec spec;
            QString name;
            qint32 type = 0, nPatches = 0;
            ds >> name >> type;
            if (version >= 12) {
                QString fieldName;
                ds >> fieldName;
                spec.field = fieldName.toStdString();
            } else {
                // Pre-v12 files stored the field as an enum int.
                static const char* kLegacyFieldNames[] = {
                    "pressure", "velocity [X]", "velocity [Y]", "velocity [Z]",
                    "velocity [Magnitude]", "k", "omega", "nut"};
                qint32 field = 0;
                ds >> field;
                spec.field = kLegacyFieldNames[std::clamp(
                    field, 0, static_cast<qint32>(std::size(kLegacyFieldNames) - 1))];
            }
            ds >> nPatches;
            if (ds.status() != QDataStream::Ok || nPatches < 0 || nPatches > 100000) {
                setError("Corrupt case file (truncated report definitions).");
                return false;
            }
            spec.name = name.toStdString();
            // Clamp corrupt enum values into the valid ranges.
            spec.type = static_cast<cfd::ReportType>(
                std::clamp(type, 0, static_cast<qint32>(cfd::ReportType::VolumeFlow)));
            spec.patches.reserve((std::size_t)nPatches);
            for (qint32 j = 0; j < nPatches; ++j) {
                QString patch;
                ds >> patch;
                spec.patches.push_back(patch.toStdString());
            }
            ds >> spec.rhoRef >> spec.uRef >> spec.aRef >> spec.lRef;
            double x = 0.0, y = 0.0, z = 0.0;
            ds >> x >> y >> z; spec.dragDir = {x, y, z};
            ds >> x >> y >> z; spec.liftDir = {x, y, z};
            ds >> x >> y >> z; spec.sideDir = {x, y, z};
            ds >> x >> y >> z; spec.momentCenter = {x, y, z};
            // Migrate the pre-fix swapped defaults (lift=z, side=y): specs
            // saved with exactly those directions get the corrected frame.
            if (spec.dragDir == glm::dvec3(1.0, 0.0, 0.0)
                && spec.liftDir == glm::dvec3(0.0, 0.0, 1.0)
                && spec.sideDir == glm::dvec3(0.0, 1.0, 0.0)) {
                spec.liftDir = {0.0, 1.0, 0.0};
                spec.sideDir = {0.0, 0.0, 1.0};
            }
            if (ds.status() != QDataStream::Ok) {
                setError("Corrupt case file (truncated report definitions).");
                return false;
            }
            loadedReportSpecs.push_back(std::move(spec));
        }
    }

    if (!state.hasTurbulence()) {
        state.turbulence.clear();
    }

    // --- Commit (nothing above mutated the controller) --------------------
    unloadInternal(true);

    m_mesh = std::move(newMesh);
    m_session = cfd::makeSession(m_mesh);
    if (!m_session) {
        setError("The embedded mesh could not be loaded.");
        return false;
    }
    std::string stateError;
    if (!m_session->setState(state, stateError)) {
        setError(QString::fromStdString(stateError));
        return false;
    }
    m_state = state.hasFields() ? state : cfd::SolutionSnapshot{};

    m_meshPath = tempPath;
    m_meshName = meshName.isEmpty() ? QFileInfo(path).fileName() : meshName;
    m_embeddedMesh = meshBytes;
    m_casePath = path;
    m_caseDir = QFileInfo(path).absolutePath();
    m_tempDir = std::move(tempDir);

    m_settings = std::move(newSettings);
    m_patchBCs = std::move(newBCs);
    if (m_patchBCs.empty()) {
        for (const auto& patch : m_mesh.patches) {
            cfd::PatchBC pbc;
            pbc.patchName = patch.name;
            pbc.type = cfd::BCType::WallNoSlip;
            m_patchBCs.push_back(pbc);
        }
    }

    m_lastTime.store(m_state.transientValid ? m_state.time : 0.0);
    m_latestStep.store(nullptr);
    m_latestFrameSlot.store(nullptr);
    m_cancel.store(false);
    m_running.store(false);

    m_monitorHistory = std::move(loadedMonitorHistory);
    m_reportHistory = std::move(loadedReportHistory);
    m_reportSpecs = std::move(loadedReportSpecs);
    m_recordReports = !m_reportSpecs.empty() && !m_reportHistory.empty();
    m_lastReportStep = -1;

    emit caseLoaded();
    return true;
}

std::shared_ptr<const RenderMesh> CfdController::resultMesh() const {
    if (!m_session || !m_mesh.renderMesh) return nullptr;
    cfd::SolutionSnapshot state = m_session->capture();
    if (!state.hasFields()) return nullptr;
    return m_session->buildResult(m_mesh.renderMesh, state, m_settings, m_patchBCs);
}

cfd::SolutionSnapshot CfdController::currentSolution() const {
    const auto step = m_latestStep.load();
    if (step && step->state && step->state->hasFields()) return *step->state;
    return m_state;
}

void CfdController::setReportRecording(bool on) {
    if (m_recordReports == on) return;
    m_recordReports = on;
    m_lastReportStep = -1;
    emit reportRecordingChanged(on);
}

void CfdController::recordReportSamples(const std::vector<cfd::ReportSample>& samples) {
    for (const auto& sample : samples) {
        for (const auto& value : sample.values) {
            if (!std::isfinite(value.value)) continue;
            appendReportHistory({QString::fromStdString(sample.specName) + ": "
                                     + QString::fromStdString(value.label),
                                 sample.iteration, sample.time, value.value});
        }
    }
    emit reportSamplesRecorded(samples);
}

void CfdController::sampleReportsLive() {
    if (!m_recordReports) return;
    const auto specs = reportSpecs();
    if (specs.empty()) return;
    // One sample per published frame step: the frame bus already honours
    // the toolbar's update cadence, so a long run cannot flood the history.
    const auto slot = latestFrameSlot();
    const int step = slot ? slot->step : latestStep();
    if (step == m_lastReportStep) return;
    m_lastReportStep = step;
    auto samples = evaluateReports(specs);
    if (samples.empty()) return;
    recordReportSamples(samples);
}

std::vector<cfd::ReportSample> CfdController::evaluateReports(
    const std::vector<cfd::ReportSpec>& specs) const {
    const cfd::SolutionSnapshot state = currentSolution();
    if (specs.empty() || !state.hasFields()) return {};
    int iteration = 0;
    double time = 0.0;
    if (const auto step = m_latestStep.load()) {
        iteration = step->step;
        time = step->time;
    }
    if (m_mesh.mesh3)
        return cfd::evaluateReports(*m_mesh.mesh3, state, m_settings, specs, m_patchBCs, iteration, time);
    if (m_mesh.mesh2)
        return cfd::evaluateReports(*m_mesh.mesh2, state, m_settings, specs, m_patchBCs, iteration, time);
    return {};
}
