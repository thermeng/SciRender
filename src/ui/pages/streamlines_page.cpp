#include "streamlines_page.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSlider>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <functional>

#include "ui_streamlines_page.h"
#include "core/mesh_loader.h"
#include "render/settings/render_settings.h"
#include "ui/panel_helpers.h"
#include "ui/plane_geometry_fields.h"

namespace sidebar {
namespace {

const RenderMesh* loadedMesh(RenderSettings* s) {
    auto* r = s ? s->backend() : nullptr;
    return r ? r->lastUploadedMeshForPlot() : nullptr;
}

// Current mesh bbox in world units; false when no mesh is loaded.
bool meshBounds(RenderSettings* s, glm::vec3& bmin, glm::vec3& bmax) {
    const RenderMesh* mesh = loadedMesh(s);
    if (!mesh) return false;
    bmin = {mesh->bounds.minX, mesh->bounds.minY, mesh->bounds.minZ};
    bmax = {mesh->bounds.maxX, mesh->bounds.maxY, mesh->bounds.maxZ};
    return true;
}

// Replace the one-size-fits-all particle defaults with values derived from
// the current seed set and domain scale. Sliders remain available as overrides.
void autoTuneParticles(RenderSettings* s) {
    const auto* mesh = loadedMesh(s);
    const double extent = (mesh && mesh->bounds.extent > 0.0) ? mesh->bounds.extent : 1.0;
    const int seeds = s->getSeedMode() == streamline::SeedMode::Plane
                    ? s->getSeedPlaneCountU() * s->getSeedPlaneCountV()
                    : s->getSeedCount();
    s->setParticleCount(std::clamp(seeds * 4, 40, 300));
    s->setParticleSpeed(std::clamp(static_cast<float>(extent / 4.0), 0.1f, 10.0f));
    s->setParticleSize(4.0f);
}

} // namespace

StreamlinesPage::StreamlinesPage(RenderSettings* settings, QWidget* parent)
    : SidebarPage(settings, parent) {
    buildContent();
    // Page-level connections live here, once. buildContent() is re-run by
    // Reset; connecting inside it would stack duplicate handlers on every
    // reset (each re-clearing the field combo on mesh updates).
    auto* s = S();
    // Animation gate: structural controls lock while particles play.
    connect(s, &RenderSettings::viewChanged, this, [this](QFlags<ChangeFlag>) {
        updateAnimationGate();
        syncSeedControls();
    });
    // Streamlines integrate node vectors; cell-only vectors cannot seed an
    // integration, and a 2D mesh has no volume to trace through.
    connect(s, &RenderSettings::meshLoadStateChanged, this, [this, s]() {
        const bool hasVectors = s->hasMeshVectors();
        if (m_showCb) {
            m_showCb->setEnabled(hasVectors);
            if (!hasVectors) m_showCb->setChecked(false);
        }
        autoTuneParticles(s);
    });
    connect(s, &RenderSettings::meshDataUpdated, this, [this, s]() {
        if (m_streamlineCombo) {
            m_streamlineCombo->blockSignals(true);
            m_streamlineCombo->clear();
            m_streamlineCombo->addItems(s->getAvailableVectors());
            m_streamlineCombo->setCurrentText(s->getStreamlineVectorField());
            m_streamlineCombo->blockSignals(false);
        }
        if (m_streamlineDirectionCombo) {
            m_streamlineDirectionCombo->blockSignals(true);
            m_streamlineDirectionCombo->setCurrentText(s->getStreamlineDirection());
            m_streamlineDirectionCombo->blockSignals(false);
        }
    });
}

void StreamlinesPage::buildContent() {
    m_structuralControls.clear();
    m_animBanner = nullptr;
    m_planeSeedGroup = nullptr;
    m_seedModeCombo = nullptr;
    m_seedPresetCombo = nullptr;
    m_seedOriginEdit = nullptr;
    m_seedNormalEdit = nullptr;
    m_seedPlanePosSlider = nullptr;
    m_seedPlanePosValue = nullptr;
    m_seedGridU = nullptr;
    m_seedGridV = nullptr;
    m_seedCountSpin = nullptr;
    m_showSeedsCb = nullptr;
    m_showPlaneManipCb = nullptr;
    auto* content = new QWidget;
    Ui::StreamlinesPage slUi;
    slUi.setupUi(content);
    sb::fixLayoutOverflow(content);

    auto* s = S();

    m_showCb = slUi.showCb;
    m_showCb->setChecked(s->getShowStreamlines());
    connect(m_showCb, &QCheckBox::toggled, s, &RenderSettings::setShowStreamlines);
    connect(m_showCb, &QCheckBox::toggled, slUi.optionsGroup, &QWidget::setEnabled);
    slUi.optionsGroup->setEnabled(s->getShowStreamlines());

    auto* tabs = slUi.slTabs;

    // ---------------------------------------------------------------- Flow
    auto* flowTab = new QWidget;
    auto* flowLay = new QVBoxLayout(flowTab);
    flowLay->setContentsMargins(4, 4, 4, 4);
    flowLay->setSpacing(4);

    auto* flowHeader = new QLabel(tr("Flow Field"));
    flowHeader->setObjectName("flowHeader");
    flowLay->addWidget(flowHeader);

    m_streamlineCombo = new QComboBox;
    m_streamlineCombo->addItems(s->getAvailableVectors());
    m_streamlineCombo->setCurrentText(s->getStreamlineVectorField());
    uikit::sidebarControl(m_streamlineCombo);
    connect(m_streamlineCombo, &QComboBox::activated, s, [this, s](int) {
        s->setStreamlineVectorField(m_streamlineCombo->currentText());
    });
    sb::addCtlRow(flowLay, "vectorFieldLabel", tr("Field"), m_streamlineCombo, 1);

    auto* directionCombo = new QComboBox;
    directionCombo->addItems({"Forward", "Backward", "Both"});
    directionCombo->setCurrentText(s->getStreamlineDirection());
    uikit::sidebarControl(directionCombo);
    m_streamlineDirectionCombo = directionCombo;
    connect(directionCombo, &QComboBox::activated, s, [this, directionCombo, s](int) {
        s->setStreamlineDirection(directionCombo->currentText());
    });
    sb::addCtlRow(flowLay, "directionLabel", tr("Direction"), directionCombo, 1);

    auto* arrowsCb = new QCheckBox(tr("Show Direction Arrows"));
    arrowsCb->setChecked(s->getShowStreamlineArrows());
    connect(arrowsCb, &QCheckBox::toggled, s, &RenderSettings::setShowStreamlineArrows);
    flowLay->addWidget(arrowsCb);

    auto* arrowHeader = new QLabel(tr("Direction Arrows"));
    arrowHeader->setObjectName("arrowHeader");
    flowLay->addWidget(arrowHeader);

    auto* arrowSpacingSpin = uikit::sidebarNumeric(new QDoubleSpinBox);
    arrowSpacingSpin->setToolTip("Distance between arrows as a fraction of the dataset extent");
    arrowSpacingSpin->setRange(0.02, 0.50);
    arrowSpacingSpin->setDecimals(2);
    arrowSpacingSpin->setSingleStep(0.01);
    arrowSpacingSpin->setValue(s->getStreamlineArrowSpacingFrac());
    connect(arrowSpacingSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged),
            s, &RenderSettings::setStreamlineArrowSpacingFrac);
    sb::addCtlRow(flowLay, "arrowSpacingLabel", tr("Spacing"), arrowSpacingSpin, 1);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        flowLay->addLayout(form);
        sb::sliderRow(form, "arrowSizeLabel", tr("Size"),
                      s->getStreamlineArrowSize(), 0.01, 0.2, 2,
                      [s](double v) { s->setStreamlineArrowSize(v); });
    }

    flowLay->addStretch();
    m_structuralControls.push_back(flowTab);
    tabs->addTab(flowTab, tr("Flow"));

    // --------------------------------------------------------------- Seeds
    auto* seedsTab = new QWidget;
    auto* seedsLay = new QVBoxLayout(seedsTab);
    seedsLay->setContentsMargins(4, 4, 4, 4);
    seedsLay->setSpacing(4);

    auto* seedHeader = new QLabel(tr("Seed Placement"));
    seedHeader->setObjectName("seedPlacementHeader");
    seedsLay->addWidget(seedHeader);

    m_seedModeCombo = new QComboBox;
    m_seedModeCombo->addItems({"Volume", "Surface", "Plane"});
    m_seedModeCombo->setCurrentIndex(s->getSeedMode() == streamline::SeedMode::Plane ? 2
                                  : s->getSeedMode() == streamline::SeedMode::Surface ? 1 : 0);
    uikit::sidebarControl(m_seedModeCombo);
    connect(m_seedModeCombo, &QComboBox::activated, s, [this, s](int idx) {
        s->setSeedMode(idx == 2 ? streamline::SeedMode::Plane
                     : idx == 1 ? streamline::SeedMode::Surface
                                : streamline::SeedMode::Volume);
        if (idx == 2 && !s->getShowSeeds()) s->setShowSeeds(true);
        syncSeedControls();
    });
    sb::addCtlRow(seedsLay, "seedModeLabel", tr("Mode"), m_seedModeCombo, 1);

    m_seedCountSpin = uikit::sidebarNumeric(new QSpinBox);
    m_seedCountSpin->setRange(1, 5000);
    m_seedCountSpin->setValue(s->getSeedCount());
    m_seedCountSpin->setKeyboardTracking(false);
    m_seedCountSpin->setToolTip("Number of seeds for Volume and Surface modes");
    connect(m_seedCountSpin, QOverload<int>::of(&QSpinBox::valueChanged),
            s, &RenderSettings::setSeedCount);
    sb::addCtlRow(seedsLay, "seedCountLabel", tr("Seed Count"), m_seedCountSpin, 1);

    // Plane seeding: orientation preset, exact origin/normal, and a derived
    // position slider. All three edit the same canonical PlaneGeometry.
    m_planeSeedGroup = new QWidget;
    auto* planeLay = new QVBoxLayout(m_planeSeedGroup);
    planeLay->setContentsMargins(0, 0, 0, 0);
    planeLay->setSpacing(4);

    m_seedPresetCombo = new QComboBox;
    m_seedPresetCombo->addItems({"X", "Y", "Z", "Custom"});
    m_seedPresetCombo->setCurrentIndex(sb::presetForNormal(s->getSeedPlaneNormal()));
    uikit::sidebarControl(m_seedPresetCombo);
    connect(m_seedPresetCombo, &QComboBox::activated, s, [this, s](int idx) {
        if (idx < 0 || idx > 2) return;
        s->setSeedPlane({s->getSeedPlaneOrigin(), sb::presetNormal(idx)});
        syncSeedControls();
    });
    sb::addCtlRow(planeLay, "seedPlanePresetLabel", tr("Orientation"), m_seedPresetCombo, 1);

    m_seedOriginEdit = new QLineEdit;
    m_seedOriginEdit->setPlaceholderText("[x, y, z]");
    m_seedOriginEdit->setText(sb::formatVec3(s->getSeedPlaneOrigin()));
    sb::addCtlRow(planeLay, "seedPlaneOriginLabel", tr("Origin"), m_seedOriginEdit, 1);

    m_seedNormalEdit = new QLineEdit;
    m_seedNormalEdit->setPlaceholderText("[x, y, z]");
    m_seedNormalEdit->setText(sb::formatVec3(s->getSeedPlaneNormal()));
    sb::addCtlRow(planeLay, "seedPlaneNormalLabel", tr("Normal"), m_seedNormalEdit, 1);

    auto applyPlaneFields = [this, s]() {
        glm::vec3 origin, normal;
        if (!sb::parseVec3(m_seedOriginEdit->text(), origin)) return;
        if (!sb::parseVec3(m_seedNormalEdit->text(), normal)) return;
        s->setSeedPlane({origin, normal});
        syncSeedControls();
    };
    connect(m_seedOriginEdit, &QLineEdit::editingFinished, this, applyPlaneFields);
    connect(m_seedNormalEdit, &QLineEdit::editingFinished, this, applyPlaneFields);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        planeLay->addLayout(form);
        auto posRow = sb::sliderRow(form, "planePosLabel", tr("Plane Position"), 0.5, 0.0, 1.0, 3,
            [s](double v) {
                glm::vec3 bmin, bmax;
                if (!meshBounds(s, bmin, bmax)) return;
                s->setSeedPlane({plane_geometry::originAtOffset(s->getSeedPlaneNormal(), bmin, bmax,
                                                               static_cast<float>(v)),
                                 s->getSeedPlaneNormal()});
            });
        m_seedPlanePosSlider = posRow.slider;
        m_seedPlanePosValue = posRow.valueLabel;
    }

    m_seedGridU = uikit::sidebarNumeric(new QSpinBox);
    m_seedGridU->setRange(1, 200);
    m_seedGridU->setValue(s->getSeedPlaneCountU());
    m_seedGridU->setToolTip("Seeds across the plane (U axis)");
    connect(m_seedGridU, &QSpinBox::valueChanged, s, &RenderSettings::setSeedPlaneCountU);
    sb::addCtlRow(planeLay, "seedsULabel", tr("Grid U"), m_seedGridU, 1);

    m_seedGridV = uikit::sidebarNumeric(new QSpinBox);
    m_seedGridV->setRange(1, 200);
    m_seedGridV->setValue(s->getSeedPlaneCountV());
    m_seedGridV->setToolTip("Seeds across the plane (V axis)");
    connect(m_seedGridV, &QSpinBox::valueChanged, s, &RenderSettings::setSeedPlaneCountV);
    sb::addCtlRow(planeLay, "seedsVLabel", tr("Grid V"), m_seedGridV, 1);

    m_showPlaneManipCb = new QCheckBox(tr("Show plane handles"));
    m_showPlaneManipCb->setToolTip("Hide the plane manipulator once the seed setup is final");
    m_showPlaneManipCb->setChecked(s->getShowSeedPlaneManipulator());
    connect(m_showPlaneManipCb, &QCheckBox::toggled, s, &RenderSettings::setShowSeedPlaneManipulator);
    planeLay->addWidget(m_showPlaneManipCb);

    seedsLay->addWidget(m_planeSeedGroup);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        seedsLay->addLayout(form);
        sb::sliderRow(form, "jitterLabel", tr("Jitter"),
                      s->getSeedJitter(), 0.0, 1.0, 2,
                      [s](double v) { s->setSeedJitter(v); });
    }

    auto* markerHeader = new QLabel(tr("Seed Markers"));
    markerHeader->setObjectName("seedMarkersHeader");
    seedsLay->addWidget(markerHeader);

    m_showSeedsCb = new QCheckBox(tr("Show seeds"));
    m_showSeedsCb->setChecked(s->getShowSeeds());
    connect(m_showSeedsCb, &QCheckBox::toggled, s, &RenderSettings::setShowSeeds);
    seedsLay->addWidget(m_showSeedsCb);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        seedsLay->addLayout(form);
        sb::sliderRow(form, "seedSizeLabel", tr("Size"),
                      s->getSeedPointSize(), 1.0, 20.0, 1,
                      [s](double v) { s->setSeedPointSize(v); });
    }

    auto* seedBtn = sb::createSwatchButton(tr("Seed Color"), s->getSeedPointColorQml(), nullptr);
    connect(seedBtn, &QPushButton::clicked, this, [seedBtn, s]() {
        // Dialog parented to the button: it dies with the content tree on
        // Reset, so no dangling capture and no stale member pointer.
        auto* dlg = new QColorDialog(s->getSeedPointColorQml(), seedBtn);
        connect(dlg, &QColorDialog::colorSelected, s, &RenderSettings::setSeedPointColorQml);
        connect(dlg, &QColorDialog::colorSelected, seedBtn, [seedBtn](const QColor& c) {
            QPixmap pix(14, 14); pix.fill(c); seedBtn->setIcon(pix);
        });
        dlg->open();
    });
    seedsLay->addWidget(seedBtn);
    seedsLay->addStretch();
    updateSeedRows();
    syncSeedControls();
    m_structuralControls.push_back(seedsTab);
    tabs->addTab(seedsTab, tr("Seeds"));

    // ---------------------------------------------------------------- Look
    auto* lookTab = new QWidget;
    auto* lookLay = new QVBoxLayout(lookTab);
    lookLay->setSpacing(4);
    lookLay->setContentsMargins(4, 4, 4, 4);

    auto* lookHeader = new QLabel(tr("Appearance"));
    lookHeader->setObjectName("appearanceHeader");
    lookLay->addWidget(lookHeader);

    auto* streamlineBtn = sb::createSwatchButton(tr("Line color"), s->getStreamlineColorQml(), nullptr);
    connect(streamlineBtn, &QPushButton::clicked, this, [streamlineBtn, s]() {
        auto* dlg = new QColorDialog(s->getStreamlineColorQml(), streamlineBtn);
        connect(dlg, &QColorDialog::colorSelected, s, &RenderSettings::setStreamlineColorQml);
        connect(dlg, &QColorDialog::colorSelected, streamlineBtn, [streamlineBtn](const QColor& c) {
            QPixmap pix(14, 14); pix.fill(c); streamlineBtn->setIcon(pix);
        });
        dlg->open();
    });
    lookLay->addWidget(streamlineBtn);

    auto* slColorModeCombo = new QComboBox;
    slColorModeCombo->setObjectName("streamlineColorModeCombo");
    slColorModeCombo->addItems({"Solid Color", "Magnitude", "X Component", "Y Component", "Z Component"});
    slColorModeCombo->setCurrentIndex(s->getStreamlineColorMode());
    uikit::sidebarControl(slColorModeCombo);
    connect(slColorModeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            s, &RenderSettings::setStreamlineColorMode);
    sb::addCtlRow(lookLay, "slColorByLabel", tr("Color By"), slColorModeCombo, 1);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        lookLay->addLayout(form);
        sb::sliderRow(form, "opacityLabel", tr("Opacity"),
                      s->getStreamlineOpacity(), 0.0, 1.0, 2,
                      [s](double v) { s->setStreamlineOpacity(v); });
    }

    auto* styleCombo = new QComboBox;
    styleCombo->addItems({"Line", "Tube", "Ribbon"});
    styleCombo->setCurrentIndex(s->getStreamlineStyle());
    uikit::sidebarControl(styleCombo);
    connect(styleCombo, &QComboBox::activated, s, [s](int idx) {
        s->setStreamlineStyle(idx);
        if (idx == 0) { // Line
            s->setStreamlineRibbonWidth(0.0001);
            s->setStreamlineTaperFactor(0.0);
            s->setStreamlineArrowSize(0.01);
        } else if (idx == 1) { // Tube
            s->setStreamlineRibbonWidth(0.001);
            s->setStreamlineTaperFactor(0.0);
            s->setStreamlineArrowSize(0.02);
        } else { // Ribbon
            s->setStreamlineRibbonWidth(0.002);
            s->setStreamlineTaperFactor(0.3);
            s->setStreamlineArrowSize(0.03);
        }
    });
    sb::addCtlRow(lookLay, "streamlineStyleLabel", tr("Style"), styleCombo, 1);
    m_structuralControls.push_back(styleCombo);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        lookLay->addLayout(form);
        sb::sliderRow(form, "ribbonWidthLabel", tr("Ribbon Width"),
                      s->getStreamlineRibbonWidth(), 0.0001, 0.01, 4,
                      [s](double v) { s->setStreamlineRibbonWidth(v); });
        sb::sliderRow(form, "taperFactorLabel", tr("Taper Factor"),
                      s->getStreamlineTaperFactor(), 0.0, 0.8, 2,
                      [s](double v) { s->setStreamlineTaperFactor(v); });
    }

    auto* rangeHeader = new QLabel(tr("Color Range"));
    rangeHeader->setObjectName("colorRangeHeader");
    lookLay->addWidget(rangeHeader);
    auto* autoFitBtn = new QPushButton(tr("Auto-fit Ranges"));
    connect(autoFitBtn, &QPushButton::clicked, s, [s]() {
        s->resetStreamlineMagRangeOverride();
    });
    lookLay->addWidget(autoFitBtn);
    lookLay->addStretch();
    tabs->addTab(lookTab, tr("Look"));

    // ------------------------------------------------------------- Animate
    // Below the tabs so the tab bar stays arrow-free. The controls stay hidden
    // until particles are enabled - they are tuning, not defaults.
    auto* optionsLay = qobject_cast<QVBoxLayout*>(slUi.optionsGroup->layout());

    auto* particlesCb = new QCheckBox(tr("Show Particles"));
    particlesCb->setChecked(s->getShowParticles());
    connect(particlesCb, &QCheckBox::toggled, s, &RenderSettings::setShowParticles);
    optionsLay->addWidget(particlesCb);

    // Auto-tuning writes settings on mesh load; keep the sliders in sync.
    auto syncParticleSlider = [this, s](QSlider* slider, QLabel* label, int decimals,
                                        std::function<double()> value) {
        connect(s, &RenderSettings::viewChanged, slider, [s, slider, label, decimals, value](QFlags<ChangeFlag>) {
            const double v = value();
            slider->blockSignals(true);
            slider->setValue(static_cast<int>(std::lround(v * 1000.0)));
            slider->blockSignals(false);
            label->setText(QString::number(v, 'f', decimals));
        });
    };

    auto* particlesBox = new QWidget;
    auto* particlesLay = new QVBoxLayout(particlesBox);
    particlesLay->setContentsMargins(0, 0, 0, 0);
    particlesLay->setSpacing(4);

    {
        auto* form = new QFormLayout;
        form->setContentsMargins(0, 0, 0, 0);
        form->setSpacing(6);
        particlesLay->addLayout(form);

        auto countRow = sb::sliderRow(form, "particleCountLabel", tr("Particle Count"),
            s->getParticleCount(), 10.0, 1000.0, 0,
            [s](double v) { s->setParticleCount(static_cast<int>(v)); }, 1.0);
        syncParticleSlider(countRow.slider, countRow.valueLabel, 0,
                           [s] { return static_cast<double>(s->getParticleCount()); });

        auto speedRow = sb::sliderRow(form, "particleSpeedLabel", tr("Particle Speed"),
            s->getParticleSpeed(), 0.1, 10.0, 2,
            [s](double v) { s->setParticleSpeed(v); });
        syncParticleSlider(speedRow.slider, speedRow.valueLabel, 2,
                           [s] { return static_cast<double>(s->getParticleSpeed()); });

        auto sizeRow = sb::sliderRow(form, "particleSizeLabel", tr("Particle Size"),
            s->getParticleSize(), 1.0, 20.0, 1,
            [s](double v) { s->setParticleSize(v); }, 0.1);
        syncParticleSlider(sizeRow.slider, sizeRow.valueLabel, 1,
                           [s] { return static_cast<double>(s->getParticleSize()); });
    }

    auto* particleAdditiveCb = new QCheckBox(tr("Additive Glow"));
    particleAdditiveCb->setChecked(s->getParticleAdditive());
    connect(particleAdditiveCb, &QCheckBox::toggled, s, &RenderSettings::setParticleAdditive);
    particlesLay->addWidget(particleAdditiveCb);

    optionsLay->addWidget(particlesBox);
    connect(particlesCb, &QCheckBox::toggled, particlesBox, &QWidget::setVisible);
    particlesBox->setVisible(s->getShowParticles());

    tabs->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Maximum);

    // Animation banner: explains why structural controls are locked.
    m_animBanner = new QLabel(tr("Particles playing - pause particles to change integration settings."));
    m_animBanner->setWordWrap(true);
    m_animBanner->setStyleSheet("color: palette(mid); font-style: italic;");
    optionsLay->addWidget(m_animBanner);
    optionsLay->addStretch();

    // Actions live below everything else: they are page-level, not part of
    // any tab, and their position must not move when tabs/toggles change.
    auto* integrateBtn = new QPushButton(tr("Integrate"));
    connect(integrateBtn, &QPushButton::clicked, this, [this, s]() {
        s->backend()->markStreamlineDirty();
        emit viewportUpdateRequested();
    });
    auto* resetBtn = new QPushButton(tr("Reset to Defaults"));
    connect(resetBtn, &QPushButton::clicked, s, [this, s]() {
        // Quiesce the animation first: particles index into the live paths,
        // and the reset below replaces them. Toggling showParticles off
        // also stops MainWindow's particle timer (viewChanged handler).
        const bool wasAnimating = s->getShowParticles() && s->getShowStreamlines();
        if (wasAnimating) s->setShowParticles(false);
        s->resetStreamlineDefaults(); // also quiesces + restores a valid field
        // QScrollArea::setWidget() deletes the previous widget immediately.
        // Take it first: this button is inside that tree and is still emitting
        // clicked, so it must only be deleted once the event loop returns.
        QWidget* old = nullptr;
        if (auto* scroll = findChild<QScrollArea*>()) old = scroll->takeWidget();
        buildContent();
        if (old) old->deleteLater();
        if (wasAnimating) s->setShowParticles(true); // resume on the new paths
    });
    auto* actions = new QHBoxLayout;
    actions->addWidget(integrateBtn);
    actions->addWidget(resetBtn);
    slUi.verticalLayout->addLayout(actions);

    setContent(content);
    updateAnimationGate();
}

bool StreamlinesPage::canManipulate() const {
    auto* s = S();
    return s->getShowStreamlines() && s->hasMeshVectors() &&
           s->getSeedMode() == streamline::SeedMode::Plane &&
           s->getShowSeedPlaneManipulator();
}

PlaneGeometry StreamlinesPage::plane() const {
    return {S()->getSeedPlaneOrigin(), S()->getSeedPlaneNormal()};
}

void StreamlinesPage::setDraftPlane(const PlaneGeometry& plane) {
    S()->setSeedPlane(plane);
}

void StreamlinesPage::commitPlane() {
    S()->backend()->markStreamlineDirty();
    emit viewportUpdateRequested();
}

void StreamlinesPage::updateSeedRows() {
    auto* s = S();
    const bool plane = s->getSeedMode() == streamline::SeedMode::Plane;
    if (m_planeSeedGroup) m_planeSeedGroup->setVisible(plane);
    if (m_seedCountSpin) m_seedCountSpin->setEnabled(!plane);
}

void StreamlinesPage::syncSeedControls() {
    auto* s = S();
    if (!s) return;
    const streamline::SeedMode mode = s->getSeedMode();
    if (m_seedModeCombo) {
        QSignalBlocker b(m_seedModeCombo);
        m_seedModeCombo->setCurrentIndex(mode == streamline::SeedMode::Plane ? 2
                                        : mode == streamline::SeedMode::Surface ? 1 : 0);
    }
    if (m_seedCountSpin) {
        QSignalBlocker b(m_seedCountSpin);
        m_seedCountSpin->setValue(s->getSeedCount());
    }
    if (m_seedGridU) {
        QSignalBlocker b(m_seedGridU);
        m_seedGridU->setValue(s->getSeedPlaneCountU());
    }
    if (m_seedGridV) {
        QSignalBlocker b(m_seedGridV);
        m_seedGridV->setValue(s->getSeedPlaneCountV());
    }
    if (m_seedPresetCombo) {
        QSignalBlocker b(m_seedPresetCombo);
        m_seedPresetCombo->setCurrentIndex(sb::presetForNormal(s->getSeedPlaneNormal()));
    }
    if (m_seedOriginEdit && !m_seedOriginEdit->hasFocus()) {
        QSignalBlocker b(m_seedOriginEdit);
        m_seedOriginEdit->setText(sb::formatVec3(s->getSeedPlaneOrigin()));
    }
    if (m_seedNormalEdit && !m_seedNormalEdit->hasFocus()) {
        QSignalBlocker b(m_seedNormalEdit);
        m_seedNormalEdit->setText(sb::formatVec3(s->getSeedPlaneNormal()));
    }
    if (m_seedPlanePosSlider) {
        glm::vec3 bmin, bmax;
        float t = 0.5f;
        if (meshBounds(s, bmin, bmax)) {
            t = plane_geometry::normalizedOffset(
                {s->getSeedPlaneOrigin(), s->getSeedPlaneNormal()}, bmin, bmax);
        }
        t = std::clamp(t, 0.0f, 1.0f);
        QSignalBlocker b(m_seedPlanePosSlider);
        m_seedPlanePosSlider->setValue(static_cast<int>(std::lround(t * 1000.0f)));
        if (m_seedPlanePosValue) m_seedPlanePosValue->setText(QString::number(t, 'f', 3));
    }
    if (m_showSeedsCb) {
        QSignalBlocker b(m_showSeedsCb);
        m_showSeedsCb->setChecked(s->getShowSeeds());
    }
    if (m_showPlaneManipCb) {
        QSignalBlocker b(m_showPlaneManipCb);
        m_showPlaneManipCb->setChecked(s->getShowSeedPlaneManipulator());
    }
    updateSeedRows();
}

void StreamlinesPage::updateAnimationGate() {
    auto* s = S();
    const bool animating = s->getShowParticles() && s->getShowStreamlines();
    for (auto* w : m_structuralControls)
        if (w) w->setEnabled(!animating);
    if (m_animBanner) m_animBanner->setVisible(animating);
}

} // namespace sidebar
