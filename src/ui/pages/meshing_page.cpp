#include "ui/pages/meshing_page.h"

#include "cfd/mesher_service.h"
#include "meshgen/flow.h"
#include "meshgen/surface_repair.h"
#include "ui/panel_helpers.h"
#include "ui_meshing_page.h"
#include "ui/uikit.h"
#include "ui/render_settings.h"

#include <algorithm>
#include <optional>
#include <initializer_list>
#include <iostream>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleValidator>
#include <QFormLayout>
#include <QGridLayout>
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

namespace {

meshgen::FlowDir flowFromIndex(int i) {
    switch (i) {
        case 0: return meshgen::FlowDir::PosX;
        case 1: return meshgen::FlowDir::NegX;
        case 2: return meshgen::FlowDir::PosY;
        case 3: return meshgen::FlowDir::NegY;
        case 4: return meshgen::FlowDir::PosZ;
        case 5: return meshgen::FlowDir::NegZ;
        default: return meshgen::FlowDir::PosX; // invalid/missing -> safe default
    }
}

cfd::DomainPreset presetFromIndex(int i) {
    switch (i) {
        case 0: return cfd::DomainPreset::Compact;
        case 2: return cfd::DomainPreset::Large;
        default: return cfd::DomainPreset::Standard;
    }
}

QString fmt3(const std::array<double, 3>& v) {
    return QStringLiteral("(%1, %2, %3)").arg(v[0], 0, 'g', 6).arg(v[1], 0, 'g', 6).arg(v[2], 0, 'g', 6);
}

QString flowUiName(meshgen::FlowDir f) {
    switch (f) {
        case meshgen::FlowDir::PosX: return QStringLiteral("+X");
        case meshgen::FlowDir::NegX: return QStringLiteral("-X");
        case meshgen::FlowDir::PosY: return QStringLiteral("+Y");
        case meshgen::FlowDir::NegY: return QStringLiteral("-Y");
        case meshgen::FlowDir::PosZ: return QStringLiteral("+Z");
        case meshgen::FlowDir::NegZ: return QStringLiteral("-Z");
    }
    return QStringLiteral("+X");
}

QString presetUiName(cfd::DomainPreset p) {
    switch (p) {
        case cfd::DomainPreset::Compact: return QStringLiteral("Compact");
        case cfd::DomainPreset::Large: return QStringLiteral("Large");
        case cfd::DomainPreset::Standard:
        default: return QStringLiteral("Standard");
    }
}

void setCustomLine(QLineEdit* le, double v) {
    if (le) le->setText(QString::number(v, 'g', 10));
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
    m_mesherVolumeMesher = ui.mesherVolumeMesher;
    if (m_mesherVolumeMesher) {
        m_mesherVolumeMesher->addItem(tr("Prism-front"));
        m_mesherVolumeMesher->addItem(tr("Octree"));
        m_mesherVolumeMesher->setCurrentIndex(0); // Prism-front: current default
        connect(m_mesherVolumeMesher, QOverload<int>::of(&QComboBox::currentIndexChanged),
                this, [this](int) { syncMesherControls(); });
    }
    m_mesherFillMode = ui.mesherFillMode;
    if (m_mesherFillMode) {
        m_mesherFillMode->addItem(tr("Tetrahedral"));
        m_mesherFillMode->addItem(tr("Polyhedra"));
        m_mesherFillMode->setCurrentIndex(0); // Tetrahedral: current default
    }

    // FD-P0-3: Domain section (editable Mode / flow / preset, read-only
    // resolved box/seed). Defaults (Auto, +X, Standard) reproduce the old
    // hidden auto box.
    domainMode = ui.domainMode;
    domainFlow = ui.domainFlow;
    domainPreset = ui.domainPreset;
    domainCustomSection = ui.domainCustomSection;
    domainCustomMinX = new QLineEdit;
    domainCustomMaxX = new QLineEdit;
    domainCustomMinY = new QLineEdit;
    domainCustomMaxY = new QLineEdit;
    domainCustomMinZ = new QLineEdit;
    domainCustomMaxZ = new QLineEdit;
    {
        auto* grid = uikit::boundsGrid(ui.domainCustomBounds, domainCustomMinX,
                                       domainCustomMaxX, domainCustomMinY,
                                       domainCustomMaxY, domainCustomMinZ,
                                       domainCustomMaxZ);
        auto* hostLay = new QVBoxLayout(ui.domainCustomBounds);
        hostLay->setContentsMargins(0, 0, 0, 0);
        hostLay->addWidget(grid);
    }
    // Optional names for the six domain-box faces. They flow into the volume
    // mesh boundary groups and are used by the Boundary Conditions page.
    {
        auto* namesWidget = new QWidget;
        namesWidget->setObjectName(QStringLiteral("domainPatchNamesWidget"));
        auto* grid = new QGridLayout(namesWidget);
        grid->setContentsMargins(0, 0, 0, 0);
        grid->setSpacing(6);
        const QString labels[6] = {tr("X min"), tr("X max"), tr("Y min"),
                                   tr("Y max"), tr("Z min"), tr("Z max")};
        const auto defaults = cfd::defaultBoxPatchNames(
            flowFromIndex(domainFlow->currentIndex()));
        for (int d = 0; d < 3; ++d) {
            for (int sd = 0; sd < 2; ++sd) {
                const int i = d * 2 + sd;
                auto* lbl = new QLabel(labels[i], namesWidget);
                auto* le = new QLineEdit(namesWidget);
                le->setText(QString::fromStdString(defaults[static_cast<std::size_t>(i)]));
                le->setToolTip(tr("Boundary patch name for this domain-box face"));
                grid->addWidget(lbl, d, sd * 2);
                grid->addWidget(le, d, sd * 2 + 1);
                domainPatchNames[i] = le;
                connect(le, &QLineEdit::editingFinished, this, [this] { refreshDomainPreview(); });
                connect(le, &QLineEdit::textEdited, this, [this](const QString&) {
                    m_patchNamesEdited = true;
                });
            }
        }
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
        if (auto* dl = qobject_cast<QVBoxLayout*>(ui.domainSection->layout()))
            dl->addWidget(namesWidget);
    }
    domainShowInViewport = ui.domainShowInViewport;
    domainMode->addItem(tr("Auto"));
    domainMode->addItem(tr("Custom"));
    domainFlow->addItem(tr("+X"));
    domainFlow->addItem(tr("-X"));
    domainFlow->addItem(tr("+Y"));
    domainFlow->addItem(tr("-Y"));
    domainFlow->addItem(tr("+Z"));
    domainFlow->addItem(tr("-Z"));
    domainPreset->addItem(tr("Compact"));
    domainPreset->addItem(tr("Standard"));
    domainPreset->addItem(tr("Large"));
    domainMode->setCurrentIndex(0);   // Auto
    domainFlow->setCurrentIndex(0);   // +X
    domainPreset->setCurrentIndex(1); // Standard
    const auto onDomainChanged = [this]() {
        // Show the custom bounds editor only in Custom mode. prefillCustomFromAuto()
        // only fills the fields when they are all empty, so switching presets
        // while editing never clobbers manual values.
        const bool custom = domainMode && domainMode->currentIndex() == 1;
        if (domainCustomSection) domainCustomSection->setVisible(custom);
        if (custom) prefillCustomFromAuto();
        refreshDomainPreview();
    };
    connect(domainMode, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDomainChanged);
    connect(domainFlow, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this, onDomainChanged](int) {
        if (!m_patchNamesEdited) {
            const auto defaults = cfd::defaultBoxPatchNames(
                flowFromIndex(domainFlow->currentIndex()));
            for (int i = 0; i < 6; ++i)
                if (domainPatchNames[i])
                    domainPatchNames[i]->setText(
                        QString::fromStdString(defaults[static_cast<std::size_t>(i)]));
        }
        onDomainChanged();
    });
    connect(domainPreset, QOverload<int>::of(&QComboBox::currentIndexChanged), this, onDomainChanged);
    for (QLineEdit* le : {domainCustomMinX, domainCustomMaxX, domainCustomMinY,
                         domainCustomMaxY, domainCustomMinZ, domainCustomMaxZ})
        if (le) connect(le, &QLineEdit::editingFinished, this, [this] { refreshDomainPreview(); });
    if (domainCustomSection) domainCustomSection->setVisible(false);
    if (domainShowInViewport)
        connect(domainShowInViewport, &QCheckBox::toggled, this, [this](bool on) {
            applyDomainVisibility(on);
        });
    // FD-P0-4: keep the checkbox in sync when the viewport's context menu toggles
    // the same RenderSettings flag (block signals so this cannot re-enter).
    if (S() && domainShowInViewport)
        connect(S(), &RenderSettings::domainBoxVisibleChanged, this, [this](bool on) {
            if (!domainShowInViewport) return;
            domainShowInViewport->blockSignals(true);
            domainShowInViewport->setChecked(on);
            domainShowInViewport->blockSignals(false);
            // Keep the pushed preview in sync when the viewport menu flips
            // the toggle (the page checkbox is the UI source for the box).
            if (m_domainValid) refreshDomainPreview();
        });
    refreshDomainPreview();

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
    configLine(m_remesh.maxCurvaturePtsPerCircle, 0, 360, 200, 0);
    m_remesh.curvatureDeviation = ui.remeshCurvatureDeviation;
    // The deviation field is a % of Base Size (MW-P1-1), resolved absolute at
    // meshing time; the widget member keeps its historical name.
    m_remesh.maxChordalError = ui.remeshCurvatureDeviationDist;
    configLine(m_remesh.maxChordalError, 0.0, 1000.0, 1.0, 2);
    m_remesh.maxChordalError->setToolTip(
        tr("Chordal deviation limit as % of Base Size (0 = off). Resolved to "
           "an absolute distance when meshing, so the same value means the "
           "same refinement intent at any model scale."));

    // Surface Proximity
    m_remesh.proximityRefinement = ui.remeshProximityOn;
    m_remesh.proximityPointsInGap = ui.remeshPointsInGap;
    configLine(m_remesh.proximityPointsInGap, 1, 50, 2, 0);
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
    configLine(m_remesh.maxSizePct, 100.0, 1000000.0, 200.0, 0);
    m_remesh.gradationRate = ui.remeshSizeGradation;
    configLine(m_remesh.gradationRate, 0.0, 2.0, 1.3, 2);
    m_remesh.volumeGrowthRate = ui.remeshVolumeGrowth;
    configLine(m_remesh.volumeGrowthRate, 1.0, 2.0, 1.2, 2);
    m_remesh.minFaceQuality = ui.remeshMinFaceQuality;
    configLine(m_remesh.minFaceQuality, 0.0, 0.5, 0.05, 2);
    m_remesh.prisms = ui.remeshPrisms;
    m_remesh.prismLayers = ui.remeshPrismLayers;
    configIntLine(m_remesh.prismLayers, 1, 255, 3);
    m_remesh.prismExpansion = ui.remeshPrismExpansion;
    configLine(m_remesh.prismExpansion, 1.0, 2.0, 1.2, 2);
    m_remesh.prismThickness = ui.remeshPrismThickness;
    configLine(m_remesh.prismThickness, 1.0, 1000.0, 40.0, 1);
    m_remesh.prismFirstLayer = ui.remeshPrismFirstLayer;
    configLine(m_remesh.prismFirstLayer, 0.0, 1000.0, 0.0, 2);
    m_remesh.prismFirstAspect = ui.remeshPrismFirstAspect;
    configLine(m_remesh.prismFirstAspect, 0.0, 1000.0, 0.0, 2);
    m_remesh.prismMinThickness = ui.remeshPrismMinThickness;
    configLine(m_remesh.prismMinThickness, 0.0, 100.0, 10.0, 1);
    m_remesh.prismGapFill = ui.remeshPrismGapFill;
    configLine(m_remesh.prismGapFill, 1.0, 100.0, 30.0, 1);
    m_remesh.prismMaxLayerEdge = ui.remeshPrismMaxLayerEdge;
    configLine(m_remesh.prismMaxLayerEdge, 0.0, 100.0, 0.0, 2);
    if (m_remesh.prisms)
        connect(m_remesh.prisms, &QCheckBox::toggled, this, [this](bool) {
            // Remember the user's choice; it is only applied when a volume
            // mesh exists (the checkbox is disabled otherwise).
            m_primsWant = m_remesh.prisms && m_remesh.prisms->isChecked();
            syncMesherControls();
        });
    if (m_mesherVolumeMesh) {
        connect(m_mesherVolumeMesh, &QCheckBox::toggled, this, [this](bool on) {
            if (m_remesh.prisms) {
                const bool want = on ? m_primsWant : false;
                m_remesh.prisms->blockSignals(true);
                m_remesh.prisms->setChecked(want);
                m_remesh.prisms->setEnabled(on);
                m_remesh.prisms->blockSignals(false);
            }
            updateGenerateLabel();
            syncMesherControls();
        });
    }
    // Initial state: Prisms require a volume mesh (and default on with it).
    if (m_remesh.prisms && m_mesherVolumeMesh) {
        const bool volumeOn = m_mesherVolumeMesh->isChecked();
        m_remesh.prisms->setEnabled(volumeOn);
        m_remesh.prisms->setChecked(volumeOn && m_primsWant);
    }
    // Refinement toggles drive their option visibility/enable state live:
    // when a refinement is off its option rows are hidden, not grayed out.
    connect(m_remesh.curvatureRefinement, &QCheckBox::toggled,
            this, &MeshingPage::syncMesherControls);
    connect(m_remesh.proximityRefinement, &QCheckBox::toggled,
            this, &MeshingPage::syncMesherControls);
    connect(m_remesh.curvatureDeviation, &QCheckBox::toggled,
            this, &MeshingPage::syncMesherControls);
    syncMesherControls();
    updateGenerateLabel();

    if (m_ctrl) {
        connect(m_ctrl, &CfdController::meshGenerationFinished, this, [this](bool ok) {
            if (!ok)
                logMesherStatus(tr("Generation Failed: %1").arg(m_ctrl->lastError()));
            if (ok && m_ctrl && m_ctrl->lastResolvedDomain().valid) {
                const auto& d = m_ctrl->lastResolvedDomain();
                logMesherStatus(tr("Resolved domain: min %1 max %2 seed %3 (flow %4)")
                                    .arg(fmt3(d.min), fmt3(d.max), fmt3(d.seed),
                                         QString(cfd::flowName(d.flow))));
            }
            if (ok && m_ctrl->meshResult().mesh3) {
                const QString text = tr("Mesh Generated — %1 Cells")
                                         .arg(static_cast<qlonglong>(m_ctrl->meshResult().mesh3->nCells()));
                const QString summary = m_ctrl->lastMesherSummary();
                if (!summary.isEmpty()) {
                    // Pretty multi-line summary, one [Meshing] line per row,
                    // instead of the single-line machine token dump.
                    logMesherStatus(text);
                    for (const auto& line : summary.split(QLatin1Char('\n')))
                        if (!line.isEmpty()) logMesherStatus(line);
                } else {
                    QString fallback = text;
                    const QString report = m_ctrl->lastMesherReport();
                    if (!report.isEmpty()) fallback += QStringLiteral(" (%1)").arg(report);
                    logMesherStatus(fallback);
                }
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
        if (!m_domainValid) {
            // Never silently fall back to Auto for an invalid Custom box:
            // stay explicit and tell the user what to fix.
            logMesherStatus(tr("Cannot generate: fix the domain bounds in the Domain section."));
            return;
        }
        if (m_ctrl && m_ctrl->generateFromStl(collectMesherRequest())) syncMesherControls();
    });
    refreshMesherStlStatus();

    // Match CfdCasePage: keep the sections packed to the top of the scroll
    // widget so collapsing refinement/prism options leaves no dead space.
    if (auto* vbox = qobject_cast<QVBoxLayout*>(page->layout()))
        vbox->addStretch();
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
    // FD-P0-3/4: the STL (or its repair) changed -> re-resolve and refresh the
    // viewport box/preflight.
    refreshDomainPreview();
}

void MeshingPage::syncMesherControls() {
    const bool generating = m_ctrl && m_ctrl->isGenerating();
    const bool running = m_ctrl && m_ctrl->isRunning();
    const bool idle = !generating && !running;
    if (m_mesherGenerate)
        m_mesherGenerate->setEnabled(m_mesherWatertight && !generating && !running && m_domainValid);
    auto setEnabled = [](std::initializer_list<QWidget*> widgets, bool on) {
        for (QWidget* w : widgets)
            if (w) w->setEnabled(on);
    };
    // Volume Growth and the Domain section only apply to a volume mesh.
    const bool volumeOn = m_mesherVolumeMesh && m_mesherVolumeMesh->isChecked();
    setEnabled({m_remesh.curvatureRefinement, m_remesh.curvatureDeviation,
                m_remesh.proximityRefinement, m_remesh.gradationRate,
                m_remesh.minSurfaceSizeFraction, m_remesh.targetSurfaceSizePctSpin,
                m_remesh.maxSizePct, m_remesh.minFaceQuality}, idle);
    if (auto* lbl = findChild<QWidget*>(QStringLiteral("remeshVolumeGrowthLabel")))
        lbl->setVisible(volumeOn);
    if (m_remesh.volumeGrowthRate) {
        m_remesh.volumeGrowthRate->setVisible(volumeOn);
        m_remesh.volumeGrowthRate->setEnabled(volumeOn && idle);
    }
    // Volume-mesher backend selector: only meaningful for a volume mesh.
    if (auto* lbl = findChild<QWidget*>(QStringLiteral("mesherVolumeMesherLabel")))
        lbl->setVisible(volumeOn);
    if (m_mesherVolumeMesher) {
        m_mesherVolumeMesher->setVisible(volumeOn);
        m_mesherVolumeMesher->setEnabled(volumeOn && idle);
    }
    // Fill Mode only applies to the prism-front backend.
    const bool prismFrontSel = !m_mesherVolumeMesher || m_mesherVolumeMesher->currentIndex() == 0;
    const bool showFill = volumeOn && prismFrontSel;
    if (auto* lbl = findChild<QWidget*>(QStringLiteral("mesherFillModeLabel")))
        lbl->setVisible(showFill);
    if (m_mesherFillMode) {
        m_mesherFillMode->setVisible(showFill);
        m_mesherFillMode->setEnabled(showFill && idle);
    }
    for (const char* name : {"domainHeader", "domainSection"})
        if (auto* w = findChild<QWidget*>(QString::fromUtf8(name)))
            w->setVisible(volumeOn);
    // Prism settings are shown only while prisms can actually be built
    // (Volume mesh + Prisms checked); hidden rows take no space at all.
    // While generating they stay visible but disabled.
    const bool showPrisms = m_remesh.prisms && m_remesh.prisms->isChecked()
                        && m_mesherVolumeMesh && m_mesherVolumeMesh->isChecked();
    if (auto* opts = findChild<QWidget*>(QStringLiteral("prismOptions")))
        opts->setVisible(showPrisms);
    setEnabled({m_remesh.prismLayers, m_remesh.prismExpansion, m_remesh.prismThickness,
                m_remesh.prismFirstLayer, m_remesh.prismFirstAspect,
                m_remesh.prismMinThickness, m_remesh.prismGapFill, m_remesh.prismMaxLayerEdge},
               showPrisms && idle);
    const bool curvatureOn =
        m_remesh.curvatureRefinement && m_remesh.curvatureRefinement->isChecked();
    const bool deviationOn =
        m_remesh.curvatureDeviation && m_remesh.curvatureDeviation->isChecked();
    const bool proximityOn =
        m_remesh.proximityRefinement && m_remesh.proximityRefinement->isChecked();
    // Off -> hidden rows (not disabled); on -> visible/enabled while idle.
    // Hide the whole option container when its gate is off: the checkbox
    // stays as the toggle and the section collapses with no leftover space.
    if (auto* opts = findChild<QWidget*>(QStringLiteral("curvatureOptions")))
        opts->setVisible(curvatureOn);
    if (auto* opts = findChild<QWidget*>(QStringLiteral("deviationOptions")))
        opts->setVisible(curvatureOn && deviationOn);
    if (auto* opts = findChild<QWidget*>(QStringLiteral("proximityOptions")))
        opts->setVisible(proximityOn);
    setEnabled({m_remesh.curvaturePtsPerCircle, m_remesh.maxCurvaturePtsPerCircle},
               curvatureOn && idle);
    setEnabled({m_remesh.maxChordalError}, curvatureOn && deviationOn && idle);
    setEnabled({m_remesh.proximityPointsInGap, m_remesh.proximitySearchFloorPct,
                m_remesh.proximitySearchCeilingPct, m_remesh.proximitySearchDirection},
               proximityOn && idle);
}

void MeshingPage::refreshDomainPreview() {
    if (!domainMode || !domainFlow || !domainPreset) return;
    if (m_mesherSurface.tris.empty()) {
        m_domainValid = false;
        if (S()) S()->clearDomainPreview();
        syncMesherControls();
        return;
    }
    cfd::DomainSettings ds;
    ds.mode = (domainMode->currentIndex() == 1) ? cfd::DomainMode::Custom
                                               : cfd::DomainMode::Auto;
    ds.flow = flowFromIndex(domainFlow->currentIndex());
    ds.preset = presetFromIndex(domainPreset->currentIndex());
    if (ds.mode == cfd::DomainMode::Custom) {
        bool ok = false, okMax = false;
        ds.hasCustomBounds = true;
        ds.customMin = {domainCustomMinX->text().toDouble(&ok),
                        domainCustomMinY->text().toDouble(&ok),
                        domainCustomMinZ->text().toDouble(&ok)};
        // Re-parse max with its own flag so a bad min doesn't poison the max.
        ds.customMax = {domainCustomMaxX->text().toDouble(&okMax),
                        domainCustomMaxY->text().toDouble(&okMax),
                        domainCustomMaxZ->text().toDouble(&okMax)};
        if (!ok || !okMax) {
            // Not a number: the resolver refuses the Custom box with an
            // actionable error; never substitute Auto here.
            ds.hasCustomBounds = false;
        }
    }
    const auto [mn, mx] = cfd::surfaceBounds(m_mesherSurface);
    const cfd::DomainResolution r = cfd::resolveDomain(mn, mx, ds);
    if (!r.valid) {
        m_domainValid = false;
        // No persistent preflight panel: log the actionable error once per
        // change, and hide the viewport box until the domain is valid.
        if (S()) S()->clearDomainPreview();
        syncMesherControls();
        const QString err = QString::fromStdString(cfd::joinErrors(r.errors));
        if (err != m_lastDomainError) {
            m_lastDomainError = err;
            logMesherStatus(tr("Invalid domain: %1").arg(err));
        }
        return;
    }
    m_lastDomainError.clear();
    m_domainValid = true;
    // Push the exact box Generate will use to the viewport (FD-P0-4).
    if (S()) {
        const bool show = domainShowInViewport && domainShowInViewport->isChecked();
        S()->setDomainPreview(r.min, r.max, r.flow, show);
    }
    syncMesherControls();
}


void MeshingPage::prefillCustomFromAuto() {
    auto allEmpty = true;
    for (QLineEdit* le : {domainCustomMinX, domainCustomMaxX, domainCustomMinY,
                         domainCustomMaxY, domainCustomMinZ, domainCustomMaxZ})
        if (le && !le->text().isEmpty()) allEmpty = false;
    if (!allEmpty) return;
    if (m_mesherSurface.tris.empty()) return;
    const auto [mn, mx] = cfd::surfaceBounds(m_mesherSurface);
    cfd::DomainSettings autoDs; // defaults: Auto, +X, Standard 3/6/3
    const auto r = cfd::resolveDomain(mn, mx, autoDs);
    if (!r.valid) return;
    setCustomLine(domainCustomMinX, r.min[0]);
    setCustomLine(domainCustomMaxX, r.max[0]);
    setCustomLine(domainCustomMinY, r.min[1]);
    setCustomLine(domainCustomMaxY, r.max[1]);
    setCustomLine(domainCustomMinZ, r.min[2]);
    setCustomLine(domainCustomMaxZ, r.max[2]);
}

void MeshingPage::applyDomainVisibility(bool show) {
    if (S()) S()->setShowDomainBox(show);
}


void MeshingPage::updateGenerateLabel() {
    if (!m_mesherGenerate) return;
    const bool volume = m_mesherVolumeMesh && m_mesherVolumeMesh->isChecked();
    m_mesherGenerate->setText(volume ? tr("Generate Volume Mesh")
                                    : tr("Generate Surface Preview"));
    m_mesherGenerate->setToolTip(volume
        ? tr("Build a volume mesh of the fluid domain.")
        : tr("Build a surface remesh preview (no volume mesh)."));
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
    req.volumeMesher =
        (m_mesherVolumeMesher && m_mesherVolumeMesher->currentIndex() == 1)
            ? cfd::VolumeMesher::Octree
            : cfd::VolumeMesher::PrismFront;
    req.coreFill = (m_mesherFillMode && m_mesherFillMode->currentIndex() == 1)
                       ? meshgen::CoreFillMode::Polyhedra
                       : meshgen::CoreFillMode::Tetrahedral;
    req.remesh.curvaturePtsPerCircle =
        (m_remesh.curvatureRefinement && m_remesh.curvatureRefinement->isChecked())
            ? doubleVal(m_remesh.curvaturePtsPerCircle, 32.0)
            : 0.0;
    req.remesh.curvatureAngleDeg = 0.0; // # Pts/circle drives curvature
    req.remesh.maxCurvaturePtsPerCircle =
        doubleVal(m_remesh.maxCurvaturePtsPerCircle, 0.0);
    req.remesh.maxChordalErrorPct =
        (m_remesh.curvatureDeviation && m_remesh.curvatureDeviation->isChecked())
            ? doubleVal(m_remesh.maxChordalError, 1.0)
            : 0.0;
    req.remesh.maxChordalError = 0.0; // UI drives the % path; absolute is a legacy override
    req.remesh.proximityRefinement =
        m_remesh.proximityRefinement && m_remesh.proximityRefinement->isChecked();
    req.remesh.proximityPointsInGap =
        doubleVal(m_remesh.proximityPointsInGap, 2.0);
    req.remesh.proximitySearchFloorPct =
        doubleVal(m_remesh.proximitySearchFloorPct, 0.0);
    req.remesh.proximitySearchCeilingPct =
        doubleVal(m_remesh.proximitySearchCeilingPct, 10.0);
    req.remesh.proximitySearchDirection =
        m_remesh.proximitySearchDirection ? m_remesh.proximitySearchDirection->currentIndex() : 2;
    req.remesh.gradationRate =
        doubleVal(m_remesh.gradationRate, 1.3);
    req.remesh.volumeGrowthRate =
        doubleVal(m_remesh.volumeGrowthRate, 1.2);
    req.remesh.minSurfaceSizeFraction =
        doubleVal(m_remesh.minSurfaceSizeFraction, 10.0);
    req.remesh.targetSurfaceSizePct =
        doubleVal(m_remesh.targetSurfaceSizePctSpin, 100.0);
    req.remesh.maxSizePct = doubleVal(m_remesh.maxSizePct, 200.0);
    req.remesh.prismLayers = m_remesh.prisms ? m_remesh.prisms->isChecked() : true;
    req.remesh.prismLayerCount = intVal(m_remesh.prismLayers, 3);
    req.remesh.prismExpansion = doubleVal(m_remesh.prismExpansion, 1.2);
    req.remesh.prismThicknessPct =
        doubleVal(m_remesh.prismThickness, 40.0);
    req.remesh.prismFirstLayerPct =
        doubleVal(m_remesh.prismFirstLayer, 0.0);
    req.remesh.prismFirstAspectRatio =
        doubleVal(m_remesh.prismFirstAspect, 0.0);
    req.remesh.prismMinThicknessPct =
        doubleVal(m_remesh.prismMinThickness, 10.0);
    req.remesh.prismGapFillPct =
        doubleVal(m_remesh.prismGapFill, 30.0);
    req.remesh.prismMaxLayerEdge =
        doubleVal(m_remesh.prismMaxLayerEdge, 0.0);
    req.remesh.minFaceQuality =
        doubleVal(m_remesh.minFaceQuality, 0.05);
    req.hMin = doubleVal(m_mesherHMin, 0.0);
    // FD-P0-3: forward the editable domain (Mode / flow / preset / custom
    // bounds) to the mesher; defaults reproduce the old hidden auto box.
    cfd::DomainSettings ds;
    ds.mode = (domainMode && domainMode->currentIndex() == 1) ? cfd::DomainMode::Custom
                                                             : cfd::DomainMode::Auto;
    ds.flow = flowFromIndex(domainFlow ? domainFlow->currentIndex() : 0);
    ds.preset = presetFromIndex(domainPreset ? domainPreset->currentIndex() : 1);
    if (ds.mode == cfd::DomainMode::Custom) {
        bool ok = false, okMax = false;
        ds.hasCustomBounds = true;
        ds.customMin = {domainCustomMinX->text().toDouble(&ok),
                        domainCustomMinY->text().toDouble(&ok),
                        domainCustomMinZ->text().toDouble(&ok)};
        ds.customMax = {domainCustomMaxX->text().toDouble(&okMax),
                        domainCustomMaxY->text().toDouble(&okMax),
                        domainCustomMaxZ->text().toDouble(&okMax)};
        if (!ok || !okMax) {
            // Never fall back to Auto: hand the mesher an incomplete Custom
            // domain so it refuses with the actionable bounds error. The UI
            // blocks Generate in this state (m_domainValid) anyway.
            ds.hasCustomBounds = false;
        }
    }
    for (int i = 0; i < 6; ++i)
        if (domainPatchNames[i])
            ds.patchNames[static_cast<std::size_t>(i)] =
                domainPatchNames[i]->text().trimmed().toStdString();
    req.domain = ds;
    return req;
}

} // namespace sidebar


