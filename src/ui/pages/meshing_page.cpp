#include "ui/pages/meshing_page.h"

#include "cfd/mesher_service.h"
#include "meshgen/flow.h"
#include "meshgen/surface_repair.h"
#include "ui/panel_helpers.h"
#include "ui_meshing_page.h"
#include "ui/uikit.h"
#include "render/settings/render_settings.h"

#include <algorithm>
#include <optional>
#include <initializer_list>
#include <iostream>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleValidator>
#include <QFormLayout>
#include <QFileInfo>
#include <QIntValidator>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>

namespace sidebar {

namespace {

// Status goes to Solver Output: std::cout is teed there by SolverOutputSink.
void logMesherStatus(const QString& text) {
    if (!text.isEmpty())
        std::cout << "[Meshing] " << text.toStdString() << std::endl;
}

// Build the mesher's triangle soup from the viewer's parsed mesh, so the STL
// file is parsed exactly once (by the viewer) and the mesher reuses the same
// triangles instead of reading the file a second time.
meshgen::SurfaceMesh surfaceFromRenderMesh(const RenderMesh& mesh) {
    meshgen::SurfaceMesh s;
    const auto& v = mesh.vertices;
    s.verts.reserve(v.size() / 3);
    for (size_t i = 0; i + 2 < v.size(); i += 3)
        s.verts.push_back({v[i], v[i + 1], v[i + 2]});
    s.tris.reserve(mesh.indices.size() / 3);
    for (size_t i = 0; i + 2 < mesh.indices.size(); i += 3)
        s.tris.push_back({mesh.indices[i], mesh.indices[i + 1], mesh.indices[i + 2]});
    return s;
}

// Numeric controls are line edits (not spin boxes) so a stray scroll
// wheel cannot change a solver value. Validators bound the range;
// editingFinished clamps and reformats. The line edits are marked numeric;
// the sidebar typography pass applies the mono face.
void configLine(QLineEdit* le, double lo, double hi, double val, int dec) {
    auto* v = new QDoubleValidator(lo, hi, dec, le);
    v->setNotation(QDoubleValidator::ScientificNotation);
    le->setValidator(v);
    le->setText(QString::number(val, 'f', dec));
    uikit::markNumeric(le);
    le->setAlignment(Qt::AlignRight);
    QObject::connect(le, &QLineEdit::editingFinished, le, [le, lo, hi, dec]() {
        bool ok = false;
        double d = le->text().toDouble(&ok);
        if (!ok) d = lo;
        le->setText(QString::number(std::clamp(d, lo, hi), 'f', dec));
    });
}
void configIntLine(QLineEdit* le, int lo, int hi, int val) {
    le->setValidator(new QIntValidator(lo, hi, le));
    le->setText(QString::number(val));
    uikit::markNumeric(le);
    le->setAlignment(Qt::AlignRight);
    QObject::connect(le, &QLineEdit::editingFinished, le, [le, lo, hi]() {
        bool ok = false;
        int d = le->text().toInt(&ok);
        if (!ok) d = lo;
        le->setText(QString::number(std::clamp(d, lo, hi)));
    });
}

double doubleVal(const QLineEdit* le, double fallback) {
    if (!le) return fallback;
    bool ok = false;
    const double d = le->text().toDouble(&ok);
    if (!ok) return fallback;
    if (const auto* v = qobject_cast<const QDoubleValidator*>(le->validator()))
        return std::clamp(d, v->bottom(), v->top());
    return d;
}

int intVal(const QLineEdit* le, int fallback) {
    if (!le) return fallback;
    bool ok = false;
    const int d = le->text().toInt(&ok);
    if (!ok) return fallback;
    if (const auto* v = qobject_cast<const QIntValidator*>(le->validator()))
        return std::clamp(d, v->bottom(), v->top());
    return d;
}

} // namespace

MeshingPage::MeshingPage(RenderSettings* settings, CfdController* controller,
                         QWidget* parent)
    : SidebarPage(settings, parent), m_ctrl(controller) {
    auto* page = new QWidget;
    Ui::MeshingPage ui;
    ui.setupUi(page);
    // No early fixLayoutOverflow here: setContent normalizes after the
    // validators and collapsible sections exist (line-edit caps key off
    // the validator being present).

    m_mesherHMin = ui.mesherHMin;
    m_mesherGenerate = ui.mesherGenerate;
    m_mesherVolumeMesh = ui.mesherVolumeMesh;

    auto named = [](QWidget* w, const char* obj) { w->setObjectName(QString::fromUtf8(obj)); };
    named(m_mesherHMin, "mesherHMin");
    named(m_mesherGenerate, "mesherGenerate");

    // Base Size: a free numeric field (validated), not a capped spin box -
    // models can span meters or hundreds of kilometers. Scientific notation
    // (1e5) is accepted for large scales.
    auto* baseValidator = new QDoubleValidator(0.0, 1e12, 6, m_mesherHMin);
    baseValidator->setNotation(QDoubleValidator::ScientificNotation);
    m_mesherHMin->setValidator(baseValidator);
    uikit::markNumeric(m_mesherHMin);
    m_mesherHMin->setAlignment(Qt::AlignRight);
    m_mesherHMin->setPlaceholderText(tr("0 = auto"));
    m_mesherHMin->setToolTip(
        tr("Base Size: the reference size every surface-size control is a "
           "percentage of. 0 = auto: about 100 cells across the model. "
           "Scientific notation (1e5) is accepted for very large models."));

    // All numeric controls are QLineEdit (see configLine above).

    // Surface Curvature
    m_remesh.curvatureRefinement = ui.remeshCurvatureOn;
    // Curvature refinement is on by default: the pre-.ui page exposed a
    // 10-degree curvature angle directly and always passed it. 32 pts/circle
    // (theta = 360/N = 11.25 degrees) is the measured match for the reference
    // remesher's triangle count on Cylinder.stl at Base Size 1 (1988 vs 1992);
    // 36 (10 degrees) gives 2420 triangles but a higher worst 2r/R.
    if (m_remesh.curvatureRefinement) m_remesh.curvatureRefinement->setChecked(true);
    m_remesh.curvaturePtsPerCircle = ui.remeshPtsPerCircle;
    configLine(m_remesh.curvaturePtsPerCircle, 3, 360, 32, 0);
    m_remesh.maxCurvaturePtsPerCircle = ui.remeshMaxPtsPerCircle;
    configLine(m_remesh.maxCurvaturePtsPerCircle, 0, 360, 0, 0);
    m_remesh.curvatureDeviation = ui.remeshCurvatureDeviation;
    m_remesh.maxChordalError = ui.remeshCurvatureDeviationDist;
    configLine(m_remesh.maxChordalError, 0.0, 1e6, 0.01, 4);

    // Surface Proximity
    m_remesh.proximityRefinement = ui.remeshProximityOn;
    m_remesh.proximityPointsInGap = ui.remeshPointsInGap;
    configLine(m_remesh.proximityPointsInGap, 1, 50, 3, 0);
    m_remesh.proximitySearchFloorPct = ui.remeshSearchFloor;
    configLine(m_remesh.proximitySearchFloorPct, 0.0, 100.0, 0.0, 1);
    m_remesh.proximitySearchCeilingPct = ui.remeshSearchCeiling;
    configLine(m_remesh.proximitySearchCeilingPct, 0.0, 100.0, 10.0, 1);
    m_remesh.proximitySearchDirection = ui.remeshSearchDirection;
    m_remesh.proximitySearchDirection->setCurrentIndex(2);

    // Sizing
    m_remesh.targetSurfaceSizePctSpin = ui.mesherTargetPct;
    configLine(m_remesh.targetSurfaceSizePctSpin, 1.0, 1000.0, 100.0, 1);
    m_remesh.minSurfaceSizeFraction = ui.remeshMinSizeFraction;
    configLine(m_remesh.minSurfaceSizeFraction, 0, 100, 10, 0);
    m_remesh.maxSizePct = ui.remeshMaxSizePct;
    configLine(m_remesh.maxSizePct, 100.0, 1000000.0, 1000.0, 0);
    m_remesh.prisms = ui.remeshPrisms;
    m_remesh.prismLayers = ui.remeshPrismLayers;
    configIntLine(m_remesh.prismLayers, 1, 255, 3);
    m_remesh.prismExpansion = ui.remeshPrismExpansion;
    configLine(m_remesh.prismExpansion, 1.0, 2.0, 1.2, 2);
    m_remesh.prismThickness = ui.remeshPrismThickness;
    configLine(m_remesh.prismThickness, 1.0, 1000.0, 40.0, 1);
    m_remesh.prismMinThickness = ui.remeshPrismMinThickness;
    configLine(m_remesh.prismMinThickness, 0.0, 100.0, 10.0, 1);
    m_remesh.prismGapFill = ui.remeshPrismGapFill;
    configLine(m_remesh.prismGapFill, 1.0, 100.0, 30.0, 1);
    m_remesh.prismMaxLayerEdge = ui.remeshPrismMaxLayerEdge;
    configLine(m_remesh.prismMaxLayerEdge, 0.0, 100.0, 0.0, 2);
    if (m_remesh.prisms)
        connect(m_remesh.prisms, &QCheckBox::toggled, this, [this] { syncMesherControls(); });
    if (m_mesherVolumeMesh)
        connect(m_mesherVolumeMesh, &QCheckBox::toggled, this, [this] { syncMesherControls(); });
    m_remesh.surfaceGrowthRate = ui.remeshSurfaceGrowth;
    configLine(m_remesh.surfaceGrowthRate, 1.0, 2.0, 1.3, 2);
    m_remesh.volumeGrowthRate = ui.remeshVolumeGrowth;
    configLine(m_remesh.volumeGrowthRate, 1.0, 2.0, 1.2, 2);
    m_remesh.minFaceQuality = ui.remeshMinFaceQuality;
    configLine(m_remesh.minFaceQuality, 0.0, 0.5, 0.05, 3);

    // Uniform field widths / label alignment are owned by the shared sidebar
    // normalization (fixLayoutOverflow + configureResponsiveForm in setContent),
    // matching the CFD page. Do not re-implement a per-page label column here.

    // What each control does, in plain terms.
    m_remesh.curvatureRefinement->setToolTip(tr("Refine edges where the surface curves."));
    m_remesh.curvaturePtsPerCircle->setToolTip(
        tr("# Pts/circle: triangles around a full circle at the tightest curvature. "
           "Higher = finer on curved surfaces."));
    m_remesh.maxCurvaturePtsPerCircle->setToolTip(
        tr("Upper bound on the curvature refinement. 0 = no upper bound."));
    m_remesh.curvatureDeviation->setToolTip(
        tr("Also limit edge length by the deviation between the mesh and the true surface."));
    m_remesh.maxChordalError->setToolTip(
        tr("Maximum distance allowed between the meshed surface and the true surface."));
    m_remesh.proximityRefinement->setToolTip(
        tr("Refine where two surface sheets come close to each other."));
    m_remesh.proximityPointsInGap->setToolTip(
        tr("Number of cells wanted across the narrowest gap."));
    m_remesh.proximitySearchFloorPct->setToolTip(
        tr("Ignore gaps smaller than this (percent of Base Size)."));
    m_remesh.proximitySearchCeilingPct->setToolTip(
        tr("Ignore gaps larger than this (percent of Base Size)."));
    m_remesh.proximitySearchDirection->setToolTip(
        tr("Which side of the surface to search: inside, outside, or both."));
    m_remesh.targetSurfaceSizePctSpin->setToolTip(
        tr("Target edge length as a percentage of Base Size."));
    m_remesh.minSurfaceSizeFraction->setToolTip(
        tr("Smallest edge length as a percentage of Base Size. 0 or 100 = no floor."));
    m_remesh.surfaceGrowthRate->setToolTip(
        tr("How fast cells may grow away from refined regions on the surface. 1 = no growth."));
    m_remesh.volumeGrowthRate->setToolTip(
        tr("How fast volume cells may grow away from the surface. 1 = no growth."));
    m_remesh.minFaceQuality->setToolTip(
        tr("Surface remesh face quality (2r/R). 0 = report only. "
           "Volume-mesh quality is reported/warned, not gated."));
    m_remesh.prismLayers->setToolTip(
        tr("Maximum prism layers per wall patch. Terraced stacks may use fewer layers "
           "where the wall is tighter."));
    m_remesh.prismThickness->setToolTip(
        tr("Total prism stack thickness as a percentage of Base Size."));
    m_remesh.prismMinThickness->setToolTip(
        tr("Retract a prism stack thinner than this share of the total stack thickness "
           "instead of leaving a sliver. 0 = off."));
    m_remesh.prismGapFill->setToolTip(
        tr("Largest share of a narrow gap (as a percentage of the gap) the prism stack may fill."));
    m_remesh.prismMaxLayerEdge->setToolTip(
        tr("Cap on the total prism height as a multiple of the shortest wall edge. "
           "0 = no cap."));

    // Dependent fields follow their checkbox (and the busy state).
    for (QCheckBox* cb : {m_remesh.curvatureRefinement, m_remesh.curvatureDeviation,
                          m_remesh.proximityRefinement})
        if (cb) connect(cb, &QCheckBox::toggled, this, [this] { syncMesherControls(); });

    // No collapsible cards on this page: sections stay plain labelled
    // groups (headers styled by uikit::applyTypography in setContent). The
    // collapsible conversion also swallowed trailing items (the Generate
    // button) into the last section's body.

    // One shared label column across every form, so all line-edit columns
    // start and end at the same x on every section.
    int sharedLabelWidth = 0;
    for (QLabel* lbl : page->findChildren<QLabel*>())
        if (lbl->objectName().endsWith(QStringLiteral("Label")))
            sharedLabelWidth = std::max(sharedLabelWidth, lbl->sizeHint().width());
    // Headroom: hints are measured before panel styling sets the param font.
    sharedLabelWidth += 8;
    for (QLabel* lbl : page->findChildren<QLabel*>())
        if (lbl->objectName().endsWith(QStringLiteral("Label")))
            lbl->setMinimumWidth(sharedLabelWidth);

    // Extra height goes after the last section (the Generate button), not
    // distributed between sections.
    if (auto* rootLayout = qobject_cast<QVBoxLayout*>(page->layout())) {
        for (QWidget* sec : {static_cast<QWidget*>(ui.sizingSection),
                             static_cast<QWidget*>(ui.curvatureSection),
                             static_cast<QWidget*>(ui.proximitySection),
                             static_cast<QWidget*>(ui.volumePrismsSection),
                             static_cast<QWidget*>(ui.mesherGenerate)})
            if (sec) sec->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
        rootLayout->addStretch();
    }

    if (m_ctrl) {
        connect(m_ctrl, &CfdController::meshGenerationFinished, this, [this](bool ok) {
            if (!ok)
                logMesherStatus(tr("Generation Failed: %1").arg(m_ctrl->lastError()));
            if (ok && m_ctrl->meshResult().mesh3) {
                QString text = tr("Mesh Generated — %1 Cells")
                                   .arg(static_cast<qlonglong>(m_ctrl->meshResult().mesh3->nCells()));
                const QString report = m_ctrl->lastMesherReport();
                if (!report.isEmpty()) text += QStringLiteral(" (%1)").arg(report);
                logMesherStatus(text);
            }
            syncMesherControls();
        });
        // Re-gate the mesher controls whenever the mesh/run lifecycle changes;
        // the STL source itself is tracked separately via stlSourceChanged.
        connect(m_ctrl, &CfdController::meshLoaded, this, [this] { syncMesherControls(); });
        // The STL source is owned by the controller (File > Open Mesh / a
        // generation from it); re-parse it whenever it changes so the page
        // never meshes a stale file while another mesh is current.
        connect(m_ctrl, &CfdController::stlSourceChanged, this,
                [this] { refreshMesherStlStatus(); });
        connect(m_ctrl, &CfdController::progress, this, [this](int, double, double) {
            syncMesherControls();
        });
        connect(m_ctrl, &CfdController::finished, this, [this](const QString&) {
            syncMesherControls();
        });
        connect(m_ctrl, &CfdController::failed, this, [this](const QString&) {
            syncMesherControls();
        });
    }

    // Prefer the viewer's parse when it shows the STL (one read for the normal
    // open path); otherwise the page reads the controller-owned source once.
    if (S())
        connect(S(), &RenderSettings::meshLoadStateChanged, this,
                [this] { refreshMesherStlStatus(); });

    connect(m_mesherGenerate, &QPushButton::clicked, this, [this]() {
        if (m_ctrl && m_ctrl->generateFromStl(collectMesherRequest())) syncMesherControls();
    });
    refreshMesherStlStatus();

    setContent(page, true);
}

void MeshingPage::refreshMesherStlStatus() {
    m_mesherWatertight = false;
    const QString path = m_ctrl ? m_ctrl->stlSourcePath() : QString();
    if (path.isEmpty()) {
        m_mesherSurface = {};
        m_mesherSurfacePath.clear();
        if (m_lastStlStatusText != tr("Not loaded")) {
            m_lastStlStatusText = tr("Not loaded");
            logMesherStatus(tr("No STL loaded — use File > Open Mesh"));
        }
        syncMesherControls();
        return;
    }
    // Prefer the viewer's parse when it shows this STL (one read for the normal
    // open path). Otherwise reuse the cached parse, or read the controller-owned
    // source once and cache it. The source is authoritative and is never dropped
    // just because the viewer shows a generated mesh.
    const RenderMesh* rm = S() ? S()->getLoadedMesh() : nullptr;
    const bool viewerStl = S() && S()->getHasMeshLoaded()
                          && S()->getMeshFormat() == "STL";
    const QString viewerName = S() ? S()->getCurrentMeshNameQStr() : QString();
    const QString sourceName = QFileInfo(path).fileName();
    const bool viewerMatches = viewerStl && rm
                            && viewerName.compare(sourceName, Qt::CaseInsensitive) == 0;
    const bool cached = m_mesherSurfacePath == path && !m_mesherSurface.tris.empty();
    if (cached) {
        // Source already parsed. The viewer may now show a generated mesh
        // (surface remesh) while this is still the mesh to remesh; reuse the
        // cache instead of re-reading the STL on every viewer change.
    } else if (viewerMatches) {
        m_mesherSurface = surfaceFromRenderMesh(*rm);
        m_mesherSurfacePath = path;
    } else if (S() && S()->isLoading()) {
        syncMesherControls();
        return;
    } else {
        // The controller's STL source is authoritative and must not be dropped
        // because the viewer shows a generated mesh: a surface remesh puts the
        // remeshed surface in the viewer (volume meshes keep the STL), and the
        // source is still the mesh to remesh. Parse it here only when the
        // viewer is not showing it and the surface is not already cached.
        std::string error;
        auto surf = cfd::surfaceFromStl(path.toStdString(), error);
        if (!error.empty()) {
            const QString errText = tr("Error: %1").arg(QString::fromStdString(error));
            if (m_lastStlStatusText != errText) {
                m_lastStlStatusText = errText;
                logMesherStatus(QString::fromStdString(error));
            }
            syncMesherControls();
            return;
        }
        if (surf.tris.empty()) {
            if (m_lastStlStatusText != tr("The STL contains no triangles.")) {
                m_lastStlStatusText = tr("The STL contains no triangles.");
                logMesherStatus(m_lastStlStatusText);
            }
            syncMesherControls();
            return;
        }
        m_mesherSurface = std::move(surf);
        m_mesherSurfacePath = path;
    }
    const auto repair = meshgen::repairSurface(m_mesherSurface);
    const auto rep = meshgen::watertightReport(m_mesherSurface);
    m_mesherWatertight = rep.watertight && repair.selfIntersectingPairs == 0;
    {
        QString text;
        if (repair.changed)
            text = tr("Repaired: %1 — %2 Triangles")
                       .arg(QString::fromStdString(repair.summary))
                       .arg(rep.tris);
        else
            text = tr("Watertight — %1 Triangles").arg(rep.tris);
        if (repair.selfIntersectingPairs > 0)
            text = tr("Self-Intersects: %1 Triangle Pairs")
                       .arg(static_cast<qlonglong>(repair.selfIntersectingPairs));
        else if (!rep.watertight) {
            text = tr("Not Watertight: %1 Open Edges, %2 Non-Manifold, %3 Degenerate")
                       .arg(rep.openEdges)
                       .arg(rep.nonManifoldEdges)
                       .arg(rep.degenerate);
            if (rep.nonManifoldVerts > 0)
                text += tr(", %1 Non-Manifold Vertices").arg(rep.nonManifoldVerts);
        }
        // refresh runs on multiple signals for one load; log only changes.
        if (m_lastStlStatusText != text) {
            m_lastStlStatusText = text;
            logMesherStatus(text);
        }
    }
    syncMesherControls();
}

void MeshingPage::syncMesherControls() {
    const bool generating = m_ctrl && m_ctrl->isGenerating();
    const bool running = m_ctrl && m_ctrl->isRunning();
    const bool idle = !generating && !running;
    if (m_mesherGenerate)
        m_mesherGenerate->setEnabled(m_mesherWatertight && !generating && !running);
    auto setEnabled = [](std::initializer_list<QWidget*> widgets, bool on) {
        for (QWidget* w : widgets)
            if (w) w->setEnabled(on);
    };
    setEnabled({m_remesh.curvatureRefinement, m_remesh.curvatureDeviation,
                m_remesh.proximityRefinement, m_remesh.surfaceGrowthRate,
                m_remesh.volumeGrowthRate,
                m_remesh.minSurfaceSizeFraction, m_remesh.targetSurfaceSizePctSpin,
                m_remesh.maxSizePct, m_remesh.minFaceQuality}, idle);
    // Prism settings are shown only while prisms can actually be built
    // (Volume mesh + Prisms checked); hidden rows take no space at all.
    // While generating they stay visible but disabled.
    const bool showPrisms = m_remesh.prisms && m_remesh.prisms->isChecked()
                        && m_mesherVolumeMesh && m_mesherVolumeMesh->isChecked();
    if (auto* prismForm = findChild<QFormLayout*>(QStringLiteral("prismForm")))
        for (int row = 0; row < prismForm->rowCount(); ++row)
            prismForm->setRowVisible(row, showPrisms);
    setEnabled({m_remesh.prismLayers, m_remesh.prismExpansion, m_remesh.prismThickness,
                m_remesh.prismMinThickness, m_remesh.prismGapFill, m_remesh.prismMaxLayerEdge},
               showPrisms && idle);
    const bool curvature =
        idle && m_remesh.curvatureRefinement && m_remesh.curvatureRefinement->isChecked();
    const bool deviation =
        idle && m_remesh.curvatureDeviation && m_remesh.curvatureDeviation->isChecked();
    const bool proximity =
        idle && m_remesh.proximityRefinement && m_remesh.proximityRefinement->isChecked();
    setEnabled({m_remesh.curvaturePtsPerCircle, m_remesh.maxCurvaturePtsPerCircle}, curvature);
    setEnabled({m_remesh.maxChordalError}, deviation);
    setEnabled({m_remesh.proximityPointsInGap, m_remesh.proximitySearchFloorPct,
                m_remesh.proximitySearchCeilingPct, m_remesh.proximitySearchDirection},
               proximity);
}

cfd::MesherRequest MeshingPage::collectMesherRequest() const {
    // Line edits parse/fall back and clamp to their validator range
    // (file-local helpers above).
    cfd::MesherRequest req;
    const QString stlPath = m_ctrl ? m_ctrl->stlSourcePath() : QString();
    req.stlPath = stlPath.toStdString();
    // The watertight check already parsed this STL: hand it over so Generate
    // does not read, weld and log the same file a second time.
    if (!m_mesherSurface.tris.empty() && m_mesherSurfacePath == stlPath)
        req.preloadedSurface = m_mesherSurface;
    // Generate always produces a remesh preview unless a volume mesh is
    // requested; the volume path uses prisms by default (or the octree
    // background when selected).
    req.remeshPreview = true;
    req.volumeMesh = m_mesherVolumeMesh && m_mesherVolumeMesh->isChecked();
    req.remesh.curvaturePtsPerCircle =
        (m_remesh.curvatureRefinement && m_remesh.curvatureRefinement->isChecked())
            ? doubleVal(m_remesh.curvaturePtsPerCircle, 32.0)
            : 0.0;
    req.remesh.curvatureAngleDeg = 0.0; // # Pts/circle drives curvature
    req.remesh.maxCurvaturePtsPerCircle =
        doubleVal(m_remesh.maxCurvaturePtsPerCircle, 0.0);
    req.remesh.maxChordalError =
        (m_remesh.curvatureDeviation && m_remesh.curvatureDeviation->isChecked())
            ? doubleVal(m_remesh.maxChordalError, 0.01)
            : 0.0;
    req.remesh.proximityRefinement =
        m_remesh.proximityRefinement && m_remesh.proximityRefinement->isChecked();
    req.remesh.proximityPointsInGap =
        doubleVal(m_remesh.proximityPointsInGap, 3.0);
    req.remesh.proximitySearchFloorPct =
        doubleVal(m_remesh.proximitySearchFloorPct, 0.0);
    req.remesh.proximitySearchCeilingPct =
        doubleVal(m_remesh.proximitySearchCeilingPct, 10.0);
    req.remesh.proximitySearchDirection =
        m_remesh.proximitySearchDirection ? m_remesh.proximitySearchDirection->currentIndex() : 2;
    req.remesh.surfaceGrowthRate =
        doubleVal(m_remesh.surfaceGrowthRate, 1.3);
    req.remesh.volumeGrowthRate =
        doubleVal(m_remesh.volumeGrowthRate, 1.2);
    req.remesh.minSurfaceSizeFraction =
        doubleVal(m_remesh.minSurfaceSizeFraction, 10.0);
    req.remesh.targetSurfaceSizePct =
        doubleVal(m_remesh.targetSurfaceSizePctSpin, 100.0);
    req.remesh.maxSizePct = doubleVal(m_remesh.maxSizePct, 1000.0);
    req.remesh.prismLayers = m_remesh.prisms ? m_remesh.prisms->isChecked() : true;
    req.remesh.prismLayerCount = intVal(m_remesh.prismLayers, 3);
    req.remesh.prismExpansion = doubleVal(m_remesh.prismExpansion, 1.2);
    req.remesh.prismThicknessPct =
        doubleVal(m_remesh.prismThickness, 40.0);
    req.remesh.prismMinThicknessPct =
        doubleVal(m_remesh.prismMinThickness, 10.0);
    req.remesh.prismGapFillPct =
        doubleVal(m_remesh.prismGapFill, 30.0);
    req.remesh.prismMaxLayerEdge =
        doubleVal(m_remesh.prismMaxLayerEdge, 0.0);
    req.remesh.minFaceQuality =
        doubleVal(m_remesh.minFaceQuality, 0.05);
    req.hMin = doubleVal(m_mesherHMin, 0.0);
    return req;
}

} // namespace sidebar


