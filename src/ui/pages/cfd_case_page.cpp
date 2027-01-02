#include "ui/pages/cfd_case_page.h"

#include "cfd/cfd_types.h"
#include "cfd/mesh_quality.h"
#include "ui/render_settings.h"
#include "ui/cfd_bc_dialog.h"
#include "ui/cfd_initialize_dialog.h"
#include "ui/controllers/cfd_controller.h"
#include "ui/panel_helpers.h"
#include "ui/vector_input.h"
#include "ui/widgets/scientific_spin_box.h"
#include "ui_cfd_case_page.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDoubleSpinBox>
#include <QDoubleValidator>
#include <QLocale>
#include <cmath>
#include <initializer_list>
#include <iostream>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QGridLayout>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalBlocker>
#include <QToolButton>
#include <QWidgetAction>
#include <QSpinBox>
#include <QTimer>
#include <QVBoxLayout>

namespace sidebar {

namespace {

// Plain numeric fields need an explicit parse; invalid text falls back to the
// previous setting instead of poisoning a run.
double readNumeric(QLineEdit* edit, double fallback) {
    if (!edit) return fallback;
    bool ok = false;
    const double v = QLocale::c().toDouble(edit->text(), &ok);
    return (ok && std::isfinite(v)) ? v : fallback;
}

} // namespace

CfdCasePage::CfdCasePage(RenderSettings* settings, QWidget* parent)
    : SidebarPage(settings, parent) {
    auto* content = new QWidget;
    Ui::CfdCasePage cfdUi;
    cfdUi.setupUi(content);
    sb::fixLayoutOverflow(content);

    m_ctrl = new CfdController(this);
    connect(m_ctrl, &CfdController::meshLoaded, this, &CfdCasePage::onMeshLoaded);
    connect(m_ctrl, &CfdController::caseLoaded, this, &CfdCasePage::onCaseLoaded);


    connect(m_ctrl, &CfdController::progress, this, &CfdCasePage::onProgress);
    connect(m_ctrl, &CfdController::residualsUpdated, this, [this](int iter, double time, int dim, double cont,
                                                                   double momU, double momV, double momW,
                                                                   double k, double omega, double maxYPlus,
                                                                   bool hasTurb, double energy, bool hasEnergy) {
        emit residualSeriesUpdated(iter, time, dim, cont, momU, momV, momW, k, omega, maxYPlus, hasTurb,
                                   energy, hasEnergy);
        if (hasTurb && maxYPlus > 50.0) {
            log(QString("WARNING: max y+ = %1 â€” wall-adjacent cells are inside the log layer.\n"
                        "Refine the mesh near walls or enable wall functions for reliable turbulence results.")
                .arg(maxYPlus, 0, 'g', 3));
        }
    });
    connect(m_ctrl, &CfdController::finished, this, &CfdCasePage::onFinished);
    connect(m_ctrl, &CfdController::failed, this, &CfdCasePage::onFailed);

    // â”€â”€ Widgets â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€

    m_bcEditBtn = cfdUi.bcEditBtn;
    m_advancedBtn = cfdUi.advancedBtn;
    m_stoppingBtn = cfdUi.stoppingBtn;
    m_meshQualityBtn = cfdUi.meshQualityBtn;
    m_initBtn = cfdUi.initBtn;
    m_runBtn = cfdUi.runBtn;
    m_cancelBtn = cfdUi.cancelBtn;
    m_pauseBtn = cfdUi.pauseBtn;
    m_stepBtn = cfdUi.stepBtn;
    // Shared kit sizing for the run-control row buttons.
    for (auto* b : {m_runBtn, m_cancelBtn, m_pauseBtn, m_stepBtn}) {
        b->setFixedHeight(sb::kControlHeight);
        b->setMinimumWidth(0);
    }
    buildUpdateMenu();
    connect(this, &CfdCasePage::runningChanged, this, [this](bool running) {
        if (m_updateMenu) m_updateMenu->setEnabled(!running);
    });
    connect(this, &CfdCasePage::settingsChanged, this, [this]() { updateUpdatePolicyLabel(); });

    m_rho = cfdUi.rhoSpin;
    m_mu = cfdUi.muSpin;
    m_materialCombo = cfdUi.materialCombo;
    m_saveMaterialBtn = cfdUi.saveMaterialBtn;
    m_deleteMaterialBtn = cfdUi.deleteMaterialBtn;
    // Constrain density and viscosity to finite positive numbers.
    auto* posDoubleVal = new QDoubleValidator(1e-12, 1e12, 10, m_rho);
    posDoubleVal->setNotation(QDoubleValidator::StandardNotation);
    m_rho->setValidator(posDoubleVal);
    m_mu->setValidator(posDoubleVal);
    refreshMaterialCombo(QStringLiteral("Custom"));
    connect(m_materialCombo, &QComboBox::currentTextChanged,
            this, &CfdCasePage::onMaterialSelected);
    connect(m_saveMaterialBtn, &QPushButton::clicked, this, &CfdCasePage::onSaveMaterial);
    connect(m_deleteMaterialBtn, &QPushButton::clicked, this, &CfdCasePage::onDeleteMaterial);
    m_alphaU = cfdUi.alphaUSpin;
    m_alphaP = cfdUi.alphaPSpin;
    m_simplec = cfdUi.simplecCb;
    m_scheme = cfdUi.schemeCombo;
    m_gradientScheme = cfdUi.gradientSchemeCombo;
    // Rhie-Chow is always on for collocated grids (no UI toggle).
    m_laminarRadio = cfdUi.laminarRadio;
    m_turbulenceRadio = cfdUi.turbulenceRadio;
    m_energyCheck = cfdUi.energyCheck;
    m_cp = cfdUi.cpSpin;
    m_conductivity = cfdUi.conductivitySpin;
    m_buoyancyCheck = cfdUi.buoyancyCheck;
    m_gravityRow = cfdUi.gravityRow;
    m_gravityEdit = cfdUi.gravityEdit;
    m_beta = cfdUi.betaEdit;
    m_tRef = cfdUi.tRefEdit;

    m_alphaK = cfdUi.alphaKSpin;
    m_alphaW = cfdUi.alphaWSpin;
    m_wallTreatmentCombo = cfdUi.wallTreatmentCombo;
    m_wallTreatmentCombo->addItems({"Low-Re", "High-Re", "All y+"});
    connect(m_wallTreatmentCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { emit settingsChanged(); });

    // SST-only controls follow the turbulence radio.
    QWidget* wallTreatmentRow = cfdUi.wallTreatmentRow;
    auto* alphaForm = qobject_cast<QFormLayout*>(cfdUi.alphaURow->layout());
    auto syncTurbulence = [this, alphaForm, wallTreatmentRow]() {
        const bool on = m_turbulenceRadio && m_turbulenceRadio->isChecked();
        // alpha K/W live in rows 2/3 of the Solver form. Hide those rows
        // only: hiding alphaURow itself would also hide the combos below.
        if (alphaForm) {
            alphaForm->setRowVisible(2, on);   // alpha K
            alphaForm->setRowVisible(3, on);   // alpha W
        }
        if (wallTreatmentRow) wallTreatmentRow->setVisible(on);
    };
    syncTurbulence();
    connect(m_turbulenceRadio, &QRadioButton::toggled, this, [this, syncTurbulence](bool) {
        syncTurbulence();
        emit settingsChanged();
    });
    // Passive temperature gates the whole thermal/buoyancy block: cp, k,
    // the Boussinesq checkbox, gravity, Beta and T reference. Keep the
    // Boussinesq children enabled/disabled by their own checkbox.
    auto* materialForm = qobject_cast<QFormLayout*>(cfdUi.materialRow->layout());
    auto applyEnergyDependent = [this, materialForm]() {
        const bool energyOn = m_energyCheck && m_energyCheck->isChecked();
        if (materialForm) {
            // materialRow rows: 4 cp, 5 thermal k, 6 Beta, 7 T reference.
            for (int row = 4; row <= 7; ++row)
                materialForm->setRowVisible(row, energyOn);
        }
        syncBuoyancyControls();
    };
    connect(m_energyCheck, &QCheckBox::toggled, this, [this, applyEnergyDependent](bool) {
        applyEnergyDependent();
        emit settingsChanged();
    });
    applyEnergyDependent();
    // Turbulence freestream values are now edited in the Initialize dialog.

    // â”€â”€ Time mode (steady / transient) â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    m_steadyRadio = cfdUi.steadyRadio;
    m_transientRadio = cfdUi.transientRadio;
    m_transientOptions = cfdUi.transientOptions;
    m_timeSchemeCombo = cfdUi.timeSchemeCombo;
    m_dtSpin = cfdUi.dtSpin;
    m_tEndSpin = cfdUi.tEndSpin;
    m_adaptiveCflCb = cfdUi.adaptiveCflCb;
    m_cflEdit = cfdUi.cflEdit;
    m_minDtEdit = cfdUi.minDtEdit;
    m_maxDtEdit = cfdUi.maxDtEdit;
    m_writeIntervalSpin = cfdUi.writeIntervalSpin;
    m_outerCorrectorsSpin = cfdUi.outerCorrectorsSpin;
    m_pressureCorrectorsSpin = cfdUi.pressureCorrectorsSpin;
    m_pvdFileEdit = cfdUi.pvdFileEdit;
    m_pvdBrowseBtn = cfdUi.pvdBrowseBtn;

    // tEnd and maxOuterCorrectors now live exclusively in the Stopping
    // Criteria dialog (D1); hide their rows here so they are not edited in
    // two places. (Rows merged into shared section forms in Task 5/8;
    // hide by form row instead of by wrapper widget.)
    auto hideFormRow = [](QWidget* field) {
        if (!field || !field->parentWidget()) return;
        if (auto* form = qobject_cast<QFormLayout*>(field->parentWidget()->layout()))
            form->setRowVisible(field, false);
    };
    hideFormRow(m_tEndSpin);
    hideFormRow(m_outerCorrectorsSpin);

    // â”€â”€ Physics defaults â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    // Custom with the historical generic values; picking Air/Water fills in
    // the reference properties.
    m_rho->setText("1.0");
    m_mu->setText("0.01");
    // â”€â”€ Solver defaults â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    m_alphaU->setRange(0.01, 1.0); m_alphaU->setDecimals(2); m_alphaU->setValue(0.7);
    auto* thermalVal = new QDoubleValidator(0.0, 1e12, 10, m_cp);
    thermalVal->setNotation(QDoubleValidator::StandardNotation);
    m_cp->setValidator(thermalVal);
    m_cp->setText("1005");
    auto* condVal = new QDoubleValidator(0.0, 1e12, 10, m_conductivity);
    condVal->setNotation(QDoubleValidator::StandardNotation);
    m_conductivity->setValidator(condVal);
    m_conductivity->setText("0.026");
    // Boussinesq buoyancy controls (energy-gated).
    if (m_gravityEdit) {
        m_gravityEdit->setText(sb::formatVec3(glm::vec3(0.0f, -9.81f, 0.0f)));
        m_gravityEdit->setToolTip(tr("Gravity vector [x, y, z] in m/s\u00b2"));
        connect(m_gravityEdit, &QLineEdit::editingFinished, this, [this]() { emit settingsChanged(); });
    }
    auto* betaVal = new QDoubleValidator(0.0, 1e12, 10, this);
    betaVal->setNotation(QDoubleValidator::StandardNotation);
    if (m_beta) { m_beta->setValidator(betaVal); m_beta->setText("0"); }
    auto* tRefVal = new QDoubleValidator(0.0, 1e12, 10, this);
    tRefVal->setNotation(QDoubleValidator::StandardNotation);
    if (m_tRef) { m_tRef->setValidator(tRefVal); m_tRef->setText("300"); }
    if (m_buoyancyCheck) {
        connect(m_buoyancyCheck, &QCheckBox::toggled, this, [this](bool) {
            syncBuoyancyControls();
            emit settingsChanged();
        });
    }
    syncBuoyancyControls();
    m_alphaP->setRange(0.01, 1.0); m_alphaP->setDecimals(2); m_alphaP->setValue(0.3);
    // Convection/Gradient choices are defined in cfd_case_page.ui so the
    // combos are populated in the UI as well as at runtime.
    m_scheme->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    m_scheme->setMinimumContentsLength(8);
    m_gradientScheme->setCurrentIndex(0);
    // Rhie-Chow is always on (no toggle).

    // â”€â”€ Time mode defaults â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    m_timeSchemeCombo->addItems({"Backward Euler", "BDF2"});
    m_timeSchemeCombo->setCurrentIndex(0);
    m_dtSpin->setRange(1e-12, 1e3);   m_dtSpin->setDecimals(9);  m_dtSpin->setValue(1e-3);
    m_dtSpin->setSingleStep(1e-4);
    m_tEndSpin->setRange(1e-12, 1e6); m_tEndSpin->setDecimals(6); m_tEndSpin->setValue(1.0);
    auto setNumericField = [](QLineEdit* edit, double lo, double hi, const QString& text) {
        auto* validator = new QDoubleValidator(lo, hi, 12, edit);
        validator->setNotation(QDoubleValidator::ScientificNotation);
        edit->setValidator(validator);
        edit->setText(text);
    };
    setNumericField(m_cflEdit,    1e-3,  1e3, "0.5");
    setNumericField(m_minDtEdit,  1e-12, 1e3, "1e-6");
    setNumericField(m_maxDtEdit,  1e-12, 1e3, "0.01");
    m_writeIntervalSpin->setRange(0, 1000000); m_writeIntervalSpin->setValue(1);
    m_outerCorrectorsSpin->setRange(1, 50); m_outerCorrectorsSpin->setValue(3);
    m_pressureCorrectorsSpin->setRange(1, 10); m_pressureCorrectorsSpin->setValue(1);

    auto syncTime = [this]() { syncTimeDependencies(); };
    connect(m_steadyRadio, &QRadioButton::toggled, this, [this, syncTime](bool) {
        syncTime();
        emit settingsChanged();
    });
    connect(m_transientRadio, &QRadioButton::toggled, this, [this, syncTime](bool) {
        syncTime();
        emit settingsChanged();
    });
    connect(m_adaptiveCflCb, &QCheckBox::toggled, this, [this, syncTime](bool) {
        syncTime();
        emit settingsChanged();
    });
    for (QLineEdit* edit : {m_cflEdit, m_minDtEdit, m_maxDtEdit}) {
        connect(edit, &QLineEdit::textEdited, this, [this](const QString&) { emit settingsChanged(); });
    }
    connect(m_pvdBrowseBtn, &QPushButton::clicked, this, [this]() {
        QString f = QFileDialog::getSaveFileName(this, "PVD file", m_pvdFileEdit->text(), "PVD files (*.pvd)");
        if (!f.isEmpty()) m_pvdFileEdit->setText(f);
    });

    // â”€â”€ Frame streaming from transient runs â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    m_frameTimer = new QTimer(this);
    m_frameTimer->setInterval(16);
    connect(m_frameTimer, &QTimer::timeout, this, [this]() {
        if (!S() || !m_ctrl || !m_running) return;
        if (m_ctrl->isCancelled()) return;
        // One immutable slot per publish => mesh and snapshot always match.
        auto slot = m_ctrl->latestFrameSlot();
        if (!slot || !slot->mesh || slot->mesh == m_lastFrame) return;
        m_lastFrame = slot->mesh;
        // RenderSettings is GUI-thread state: the worker never writes it.
        S()->setComputedSnapshot(slot->computed);
        if (slot->postExtracted)
            S()->applyPostStatus(slot->postStatus);
        onTransientFrame(slot->mesh, slot->step, slot->time);
    });

    // Poll the solver's pause state so the Pause/Step buttons reflect what the
    // solver is actually doing (pause settles asynchronously at a boundary).
    m_stateTimer = new QTimer(this);
    m_stateTimer->setInterval(100);
    connect(m_stateTimer, &QTimer::timeout, this, [this]() {
        if (!m_running) { m_stateTimer->stop(); return; }
        const bool paused = m_ctrl->isPaused();
        const bool settled = m_ctrl->isPausedSettled();
        refreshRunControls();
        if (!paused) {
            m_pauseSettledLogged = false;
        } else if (settled && !m_pauseSettledLogged) {
            onPauseSettled();
        }
    });

    // Solver state changes are driven by explicit controller signals instead of a
    // polling timer. progress() refreshes the paused/settled state at each
    // iteration boundary.
    connect(m_ctrl, &CfdController::pauseRequested, this, [this]() {
        if (m_pauseBtn) m_pauseBtn->setText("Pausing...");
        if (m_stepBtn) m_stepBtn->setEnabled(false);
    });
    connect(m_ctrl, &CfdController::resumed, this, [this]() {
        if (m_pauseBtn) m_pauseBtn->setText("Pause");
        if (m_stepBtn) m_stepBtn->setEnabled(false);
        log("Resumed.");
    });
    // progress() -> onProgress() already refreshes pause/step button state.

    // â”€â”€ Advanced solver settings (dialog) â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    // Built up front and kept hidden. collectSettings() reads it before every
    // run, so it must exist from the start; creating it lazily and reparenting
    // it on first open would leave a parented widget with no layout floating
    // over the panel's top-left corner.
    m_advancedDlg = new CfdAdvancedDialog(this);
    m_advancedDlg->hide();
    connect(m_advancedBtn, &QPushButton::clicked, this, [this] {
        m_advancedDlg->snapshot(m_ctrl->settings());
        m_advancedDlg->exec();
    });
    connect(m_stoppingBtn, &QPushButton::clicked, this, &CfdCasePage::onStoppingCriteria);
    connect(m_meshQualityBtn, &QPushButton::clicked, this, [this] {
        if (!m_ctrl) return;
        const auto& mesh = m_ctrl->meshResult();
        if (mesh.mesh3)
            log(QString::fromStdString(cfd::analyzeMesh(*mesh.mesh3).format()));
        else if (mesh.mesh2)
            log(QString::fromStdString(cfd::analyzeMesh(*mesh.mesh2).format()));
        else
            log(QStringLiteral("No mesh loaded."));
    });

    syncTime();
    // Push backend defaults into the UI so a fresh page shows them
    // (e.g. Second-Order Upwind, Cached Aggregation) instead of the .ui file's
    // hard-coded index 0. applySettings() is also called from onCaseLoaded()
    // when a saved case overrides these defaults.
    applySettings(m_ctrl->settings());
    // â”€â”€ Signals â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€â”€
    connect(m_bcEditBtn, &QPushButton::clicked, this, &CfdCasePage::onEditBCs);
    connect(m_runBtn, &QPushButton::clicked, this, &CfdCasePage::onRun);
    connect(m_cancelBtn, &QPushButton::clicked, this, &CfdCasePage::onCancel);
    connect(m_initBtn, &QPushButton::clicked, this, &CfdCasePage::onInitialize);
    connect(m_pauseBtn, &QPushButton::clicked, this, &CfdCasePage::onPause);
    connect(m_stepBtn, &QPushButton::clicked, this, &CfdCasePage::onStep);

    log("No mesh loaded.");
    setRunning(false);

    qobject_cast<QVBoxLayout*>(content->layout())->addStretch();
    setContent(content, true); // installs the wheel guard centrally
}

void CfdCasePage::syncBuoyancyControls() {
    const bool energyOn = m_energyCheck && m_energyCheck->isChecked();
    const bool buoyOn = energyOn && m_buoyancyCheck && m_buoyancyCheck->isChecked();
    if (m_buoyancyCheck) m_buoyancyCheck->setEnabled(energyOn);
    // Gravity is only meaningful when Boussinesq buoyancy is active (which
    // itself requires Passive Temperature). Resolve the header live because
    // typography replaces .ui *Header labels with HeaderRule.
    if (QWidget* gh = findChild<QWidget*>(QStringLiteral("gravityHeader")))
        gh->setVisible(buoyOn);
    if (m_gravityRow) m_gravityRow->setVisible(buoyOn);
    if (m_gravityEdit) m_gravityEdit->setEnabled(buoyOn);
    if (m_beta) m_beta->setEnabled(buoyOn);
    if (m_tRef) m_tRef->setEnabled(buoyOn);
}

void CfdCasePage::syncTimeDependencies() {
    const bool transient = m_transientRadio && m_transientRadio->isChecked();
    m_transientOptions->setVisible(transient);

    // All three bounds belong to the adaptive time step: with a fixed dt they
    // have no effect, so gate them together instead of showing inert knobs.
    const bool adaptive = transient && m_adaptiveCflCb->isChecked();
    m_cflEdit->setEnabled(adaptive);
    m_minDtEdit->setEnabled(adaptive);
    m_maxDtEdit->setEnabled(adaptive);

    // PISO makes these inert. Reflect that honestly instead of silently ignoring.
    const bool steady = !transient;
    m_alphaU->setEnabled(steady);
    m_alphaP->setEnabled(steady);
}

void CfdCasePage::refreshRunControls() {
    const bool paused = m_ctrl && m_ctrl->isPaused();
    const bool settled = m_ctrl && m_ctrl->isPausedSettled();
    const bool cancelled = m_ctrl && m_ctrl->isCancelled();
    if (m_pauseBtn) {
        m_pauseBtn->setEnabled(m_running && !cancelled);
        m_pauseBtn->setText(paused ? (settled ? "Resume" : "Pausing...") : "Pause");
    }
    // Step works on a live paused solver, or from an initialized idle state
    // (where it starts a one-iteration run and parks at the boundary).
    if (m_stepBtn) m_stepBtn->setEnabled((m_running && settled) || (!m_running && m_canStep));
    // Stopping criteria may be edited when idle, or when paused at a settled
    // boundary (live edit). Disabled while actively running or pausing.
    if (m_stoppingBtn) m_stoppingBtn->setEnabled(!m_running || (paused && settled));
}

void CfdCasePage::setRunning(bool running) {
    m_running = running;
    if (m_runBtn) m_runBtn->setEnabled(!running);
    if (m_initBtn) m_initBtn->setEnabled(!running);
    if (m_cancelBtn) {
        m_cancelBtn->setText("Cancel");
        m_cancelBtn->setEnabled(running);
    }
    if (m_advancedBtn) m_advancedBtn->setEnabled(!running);
    if (m_bcEditBtn) m_bcEditBtn->setEnabled(!running && !m_patchBCs.empty());
    if (!running) {
        m_pauseSettledLogged = false;
        if (m_stateTimer) m_stateTimer->stop();
        m_lastFrame.reset();
    } else if (m_stateTimer) {
        m_stateTimer->start();
    }
    refreshRunControls();
    emit runningChanged(running);
}

void CfdCasePage::refreshMaterialCombo(const QString& selectName) {
    QSignalBlocker block(m_materialCombo);
    m_materialCombo->clear();
    for (const auto& m : m_materialLib.allMaterials())
        m_materialCombo->addItem(QString::fromStdString(m.name));
    m_materialCombo->addItem(QLatin1String(cfd::materials::customName()));
    const int idx = m_materialCombo->findText(selectName, Qt::MatchFixedString);
    m_materialCombo->setCurrentIndex(
        idx >= 0 ? idx : m_materialCombo->findText(QLatin1String(cfd::materials::customName())));
    bool isUser = false;
    for (const auto& u : m_materialLib.userMaterials()) {
        if (QString::fromStdString(u.name).compare(m_materialCombo->currentText(),
                                                   Qt::CaseInsensitive) == 0)
            isUser = true;
    }
    m_deleteMaterialBtn->setEnabled(isUser);
}

void CfdCasePage::onMaterialSelected(const QString& name) {
    const auto mat = m_materialLib.find(name);
    if (mat) {
        // Library properties are definitions, not suggestions: show them and
        // lock the fields. Switch to Custom to type different values.
        m_rho->setText(QString::number(mat->rho, 'g', 10));
        m_mu->setText(QString::number(mat->mu, 'g', 10));
        m_rho->setReadOnly(true);
        m_mu->setReadOnly(true);
        if (m_cp) {
            if (mat->cp > 0.0) m_cp->setText(QString::number(mat->cp, 'g', 10));
            m_cp->setReadOnly(mat->cp > 0.0);
        }
        if (m_conductivity) {
            if (mat->conductivity > 0.0)
                m_conductivity->setText(QString::number(mat->conductivity, 'g', 10));
            m_conductivity->setReadOnly(mat->conductivity > 0.0);
        }
    } else {
        m_rho->setReadOnly(false);
        m_mu->setReadOnly(false);
        if (m_cp) m_cp->setReadOnly(false);
        if (m_conductivity) m_conductivity->setReadOnly(false);
    }
    bool isUser = false;
    for (const auto& u : m_materialLib.userMaterials()) {
        if (QString::fromStdString(u.name).compare(name, Qt::CaseInsensitive) == 0)
            isUser = true;
    }
    m_deleteMaterialBtn->setEnabled(isUser);
}

void CfdCasePage::onSaveMaterial() {
    bool okRho, okMu;
    const double rho = m_rho->text().toDouble(&okRho);
    const double mu = m_mu->text().toDouble(&okMu);
    if (!okRho || !okMu || rho <= 0.0 || mu <= 0.0) {
        log("Density and viscosity must be positive numbers.");
        return;
    }
    bool ok = false;
    const QString name = QInputDialog::getText(this, "Save Material",
                                               "Material name:", QLineEdit::Normal,
                                               QString(), &ok).trimmed();
    if (!ok || name.isEmpty()) return;
    cfd::Material m;
    m.name = name.toStdString();
    m.rho = rho;
    m.mu = mu;
    // cp/conductivity live in the Material section: saving a material
    // stamps whatever they currently show (visible, editable fields).
    bool okCp = false, okK = false;
    const double cpVal = m_cp->text().toDouble(&okCp);
    const double kVal = m_conductivity->text().toDouble(&okK);
    m.cp = okCp ? cpVal : 0.0;
    m.conductivity = okK ? kVal : 0.0;
    if (!m_materialLib.saveUserMaterial(m)) {
        log(QString("Cannot save material '%1' (reserved name or invalid properties).").arg(name));
        return;
    }
    refreshMaterialCombo(name);
    onMaterialSelected(name);
    log(QString("Material '%1' saved (rho = %2 kg/mÂ³, mu = %3 PaÂ·s, cp = %4 J/kgK, k = %5 W/mK).")
            .arg(name).arg(rho).arg(mu).arg(m.cp).arg(m.conductivity));
}

void CfdCasePage::onDeleteMaterial() {
    const QString name = m_materialCombo->currentText();
    if (!m_materialLib.removeUserMaterial(name)) return;
    // Keep the numbers on screen as a Custom starting point.
    refreshMaterialCombo(QStringLiteral("Custom"));
    onMaterialSelected(QStringLiteral("Custom"));
}

void CfdCasePage::log(const QString& msg) {
    std::cout << msg.toStdString() << std::endl;
}

void CfdCasePage::applySettings(const cfd::CaseSettings& s) {
    // A named material wins over the stored numbers (they should agree, but
    // the library is the definition); unknown/empty names load as Custom
    // with the stored rho and mu = nu*rho.
    const auto mat = m_materialLib.find(QString::fromStdString(s.materialName));
    {
        QSignalBlocker block(m_materialCombo);
        refreshMaterialCombo(mat ? QString::fromStdString(mat->name)
                                 : QStringLiteral("Custom"));
    }
    if (mat) {
        m_rho->setText(QString::number(mat->rho, 'g', 10));
        m_mu->setText(QString::number(mat->mu, 'g', 10));
        m_rho->setReadOnly(true);
        m_mu->setReadOnly(true);
    } else {
        m_rho->setText(QString::number(s.rho, 'g', 10));
        m_mu->setText(QString::number(s.nu * s.rho, 'g', 10));
        m_rho->setReadOnly(false);
        m_mu->setReadOnly(false);
    }
    m_alphaU->setValue(s.alphaU);
    if (m_alphaK) m_alphaK->setValue(s.alphaK);
    if (m_alphaW) m_alphaW->setValue(s.alphaOmega);
    if (m_wallTreatmentCombo) m_wallTreatmentCombo->setCurrentIndex(s.resolvedWallTreatment());
    m_simplec->setChecked(s.simplec);
    m_scheme->setCurrentIndex(s.scheme);
    m_gradientScheme->setCurrentIndex(s.gradientScheme);
    // Rhie-Chow is always on (no toggle).
    m_turbulenceRadio->setChecked(s.turbulence);
    m_laminarRadio->setChecked(!s.turbulence);
    if (m_energyCheck) m_energyCheck->setChecked(s.energy);
    if (m_cp) {
        m_cp->setText(QString::number(mat && mat->cp > 0.0 ? mat->cp : s.cp, 'g', 10));
        m_cp->setReadOnly(mat && mat->cp > 0.0);
    }
    if (m_conductivity) {
        m_conductivity->setText(QString::number(
            mat && mat->conductivity > 0.0 ? mat->conductivity : s.conductivity, 'g', 10));
        m_conductivity->setReadOnly(mat && mat->conductivity > 0.0);
    }
    if (m_buoyancyCheck) m_buoyancyCheck->setChecked(s.buoyancy);
    if (m_beta) m_beta->setText(QString::number(s.beta, 'g', 10));
    if (m_tRef) m_tRef->setText(QString::number(s.tRef, 'g', 10));
    if (m_gravityEdit)
        m_gravityEdit->setText(sb::formatVec3(glm::vec3(s.gravityX, s.gravityY, s.gravityZ)));
    syncBuoyancyControls();

    m_advancedDlg->setSettings(s);

    m_transientRadio->setChecked(s.transient.enabled);
    m_dtSpin->setValue(s.transient.dt);
    m_timeSchemeCombo->setCurrentIndex(s.transient.timeScheme == fvm::TimeScheme::BDF2 ? 1 : 0);
    m_adaptiveCflCb->setChecked(s.transient.adaptiveCfl);
    m_cflEdit->setText(QString::number(s.transient.cfl, 'g', 10));
    m_minDtEdit->setText(QString::number(s.transient.minDt, 'g', 10));
    m_maxDtEdit->setText(QString::number(s.transient.maxDt, 'g', 10));
    m_writeIntervalSpin->setValue(s.transient.writeInterval);
    m_pressureCorrectorsSpin->setValue(s.transient.pressureCorrectors);
    m_pvdFileEdit->setText(QString::fromStdString(s.transient.pvdFile));

    syncTimeDependencies();
    emit settingsChanged();
}

void CfdCasePage::onMeshLoaded() {
    if (!S() || !m_ctrl) return;
    m_canStep = false;
    m_canContinue = false;
    if (m_runBtn) m_runBtn->setText("Run");
    if (!m_ctrl->meshName().isEmpty()) m_meshName = m_ctrl->meshName();
    const auto& res = m_ctrl->meshResult();

    // Populate the page's patch BCs from the loaded mesh so the
    // "Edit Boundary Conditions" button becomes enabled.
    rebuildPatchTable();

    if (res.renderMesh) {
        // If a solved result mesh (with scalars) is already loaded, don't
        // overwrite it with the geometry-only base mesh. The base mesh has no
        // scalar attributes, which would empty the Scalar Field list and make
        // hasVolumeData() return false for volume/slice rendering.
        auto rm = m_ctrl->resultMesh();
        if (rm && !rm->scalars.empty()) return;
        // After generating a volume mesh from an STL, keep the original surface
        // in the viewer so the user can remesh it again. The generated volume
        // mesh stays in the controller for solving/export; only replace the
        // viewer when it isn't showing that STL (e.g. controller-only load).
        const QString stlSource = m_ctrl->stlSourcePath();
        const bool viewerShowsSourceStl = !stlSource.isEmpty()
            && S()->getHasMeshLoaded()
            && S()->getMeshFormat() == "STL"
            && S()->getCurrentMeshNameQStr()
                   .compare(QFileInfo(stlSource).fileName(), Qt::CaseInsensitive)
                   == 0;
        if (m_ctrl->isGeneratedFromStl() && viewerShowsSourceStl
                && m_ctrl->hasVolumeMesh()) {
            log(QString("Keeping %1 in the viewer; the volume mesh is available "
                        "via View > Volume Mesh.")
                    .arg(QFileInfo(stlSource).fileName()));
        } else {
            S()->applyLoadedMesh(res.renderMesh, m_meshName.isEmpty() ? "CFD Mesh" : m_meshName);
        }
    }
    log(QStringLiteral("%1 \u2014 %2D, %3 patches")
                          .arg(m_meshName.isEmpty() ? "Mesh" : m_meshName)
                          .arg(res.dim)
                          .arg(res.patches.size()));
    if (m_advancedDlg) m_advancedDlg->setDimension(static_cast<int>(res.dim));
    setRunning(m_running);
}

void CfdCasePage::rebuildPatchTable() {
    m_patchBCs.clear();
    for (const auto& patch : m_ctrl->meshResult().patches) {
        cfd::PatchBC pbc;
        pbc.patchName = patch.name;
        pbc.type = cfd::BCType::WallNoSlip;
        m_patchBCs.push_back(pbc);
    }
}

void CfdCasePage::collectSettings() {
    cfd::CaseSettings s = m_ctrl->settings();
    const QString material = m_materialCombo->currentText();
    const auto mat = m_materialLib.find(material);
    if (mat) {
        s.materialName = mat->name;
        s.rho = mat->rho;
        s.nu = mat->nu();
        // Thermal properties apply only when the material defines them;
        // unset (0) keeps the case's current cp/conductivity.
        if (mat->cp > 0.0) s.cp = mat->cp;
        if (mat->conductivity > 0.0) s.conductivity = mat->conductivity;
    } else {
        bool okRho, okMu;
        const double rho = m_rho->text().toDouble(&okRho);
        const double mu = m_mu->text().toDouble(&okMu);
        if (!okRho || !okMu || rho <= 0.0 || mu <= 0.0) {
            log("Density and viscosity must be positive numbers.");
            return;
        }
        s.materialName = cfd::materials::customName();
        s.rho = rho;
        s.nu = mu / rho;
    }
    s.alphaU = m_alphaU->value();
    s.alphaP = m_alphaP->value();
    s.simplec = m_simplec->isChecked();
    s.scheme = m_scheme->currentIndex();
    s.gradientScheme = m_gradientScheme->currentIndex();
    s.turbulence = m_turbulenceRadio && m_turbulenceRadio->isChecked();
    // Only read turbulence sub-values when turbulence is enabled; otherwise
    // preserve the controller's defaults so stale widget values are not
    // leaked into the settings object.
    if (s.turbulence) {
        s.alphaK = m_alphaK ? m_alphaK->value() : m_ctrl->settings().alphaK;
        s.alphaOmega = m_alphaW ? m_alphaW->value() : m_ctrl->settings().alphaOmega;
        s.wallTreatment = m_wallTreatmentCombo ? m_wallTreatmentCombo->currentIndex()
                                               : m_ctrl->settings().resolvedWallTreatment();
        s.wallFunction = (s.wallTreatment == 2); // legacy case files
    } else {
        s.alphaK = m_ctrl->settings().alphaK;
        s.alphaOmega = m_ctrl->settings().alphaOmega;
        s.wallTreatment = m_ctrl->settings().resolvedWallTreatment();
        s.wallFunction = (s.wallTreatment == 2);
    }
    s.energy = m_energyCheck && m_energyCheck->isChecked();
    // cp/conductivity are material properties: always collected (the
    // material branch above already mapped set values onto the spins).
    {
        bool okCp = false, okK = false;
        const double cpVal = m_cp->text().toDouble(&okCp);
        const double kVal = m_conductivity->text().toDouble(&okK);
        if (okCp && cpVal > 0.0) s.cp = cpVal;
        if (okK && kVal >= 0.0) s.conductivity = kVal;
    }
    s.buoyancy = s.energy && m_buoyancyCheck && m_buoyancyCheck->isChecked();
    if (m_beta) {
        const double v = readNumeric(m_beta, s.beta);
        s.beta = v >= 0.0 ? v : 0.0;
    }
    if (m_tRef) s.tRef = readNumeric(m_tRef, s.tRef);
    if (m_gravityEdit) {
        glm::vec3 g;
        if (sb::parseVec3(m_gravityEdit->text(), g)) {
            s.gravityX = g.x;
            s.gravityY = g.y;
            s.gravityZ = g.z;
        } else {
            m_gravityEdit->setText(sb::formatVec3(glm::vec3(s.gravityX, s.gravityY, s.gravityZ)));
        }
    }

    // Advanced dialog owns these fields.
    m_advancedDlg->collectInto(s);

    // Time mode (steady / transient)
    s.transient.enabled = m_transientRadio->isChecked();
    s.transient.dt = m_dtSpin->value();
    s.transient.timeScheme = (m_timeSchemeCombo->currentIndex() == 1)
        ? fvm::TimeScheme::BDF2
        : fvm::TimeScheme::Euler;
    s.transient.adaptiveCfl = m_adaptiveCflCb->isChecked();
    s.transient.cfl = readNumeric(m_cflEdit, m_ctrl->settings().transient.cfl);
    s.transient.minDt = readNumeric(m_minDtEdit, m_ctrl->settings().transient.minDt);
    s.transient.maxDt = readNumeric(m_maxDtEdit, m_ctrl->settings().transient.maxDt);
    s.transient.writeInterval = m_writeIntervalSpin->value();
    s.transient.pressureCorrectors = m_pressureCorrectorsSpin->value();
    s.transient.pvdFile = m_pvdFileEdit->text().toStdString();

    m_ctrl->setSettings(s);
    m_ctrl->setPatchBCs(m_patchBCs);
}

void CfdCasePage::onEditBCs() {
    const auto& res = m_ctrl->meshResult();
    if (m_patchBCs.empty() && !res.patches.empty()) rebuildPatchTable();
    if (m_patchBCs.empty()) {
        log("Load a mesh first.");
        return;
    }

    std::vector<std::size_t> faceCounts;
    faceCounts.reserve(res.patches.size());
    for (const auto& patch : res.patches) faceCounts.push_back(patch.faceCount);

    CfdBoundaryConditionsDialog dlg(m_patchBCs, faceCounts, m_turbulenceRadio->isChecked(),
                                    m_energyCheck && m_energyCheck->isChecked(), this);
    if (dlg.exec() != QDialog::Accepted) return;

    m_patchBCs = dlg.patchBCs();
    log(QString("Boundary conditions updated (%1 patches).").arg(m_patchBCs.size()));
}

void CfdCasePage::startRunFlow(bool continueFromState, bool stepOnce) {
    if (m_running) return;
    collectSettings();
    if (!continueFromState) emit residualsCleared();
    // Capture the extraction config BY VALUE on the GUI thread. The render-prep
    // worker then runs a pure function and never reads RenderSettings members
    // while the GUI is publishing frames (that race was the streaming crash).
    const postfields::SnapshotRequest postCfg = S()->postSnapshotRequest();
    m_ctrl->setPostExtractor([postCfg](const RenderMesh& mesh) {
        return postfields::extractSnapshot(mesh, postCfg);
    });
    // Use per-frame min/max during CFD transient streaming so each time step
    // shows its own full range instead of an accumulated union.
    m_savedAnimGlobal = S()->getAnimScaleGlobal();
    S()->setAnimScaleGlobal(false);
    // Reseed the colormap range on the first transient frame instead of
    // inheriting a stale range from a previous run/animation.
    S()->resetAnimationSequence();
    S()->clearPostFields();
    m_lastFrame.reset();
    m_pauseSettledLogged = false;

    if (!m_ctrl->run(continueFromState, stepOnce)) {
        // run() already emitted failed() (which restored the animation scale).
        return;
    }
    setRunning(true);
    // Frames are published for both transient (per time step) and steady
    // (per iteration) runs; poll the frame bus so the UI picks up each
    // published visualization frame regardless of solver mode.
    if (m_frameTimer) m_frameTimer->start();
    log(stepOnce ? "Stepping one iteration..."
                 : (continueFromState ? "Continuing..."
                    : (m_ctrl->settings().transient.enabled ? "Running (transient)..." : "Running...")));
}

void CfdCasePage::onRun() {
    startRunFlow(m_canContinue, false);
}

void CfdCasePage::onCancel() {
    if (!m_running) return;
    m_ctrl->cancel();
    if (m_cancelBtn) {
        m_cancelBtn->setText("Cancelling...");
        m_cancelBtn->setEnabled(false);
    }
    if (m_pauseBtn) m_pauseBtn->setEnabled(false);
    if (m_stepBtn) m_stepBtn->setEnabled(false);
    m_lastFrame.reset();
    log("Cancelling... (the current step finishes first)");
}

void CfdCasePage::onPause() {
    if (!m_running) return;
    if (m_ctrl->isPausedSettled()) {
        m_ctrl->resume();
        m_pauseSettledLogged = false;
        log("Resumed.");
    } else if (!m_ctrl->isPaused()) {
        m_ctrl->pause();
        log("Pause requested; stopping at the next step boundary.");
    }
    // In-flight pause: ignore the click.
}

void CfdCasePage::onStep() {
    if (!m_running) {
        if (!m_canStep) {
            log("Initialize the solution before stepping.");
            return;
        }
        startRunFlow(m_canContinue, true);
        return;
    }
    if (!m_ctrl->isPausedSettled()) {
        log("Pause the run before stepping.");
        return;
    }
    m_ctrl->step();
    m_pauseSettledLogged = false;
    log(m_ctrl->settings().transient.enabled ? "Stepping one time step." : "Stepping one iteration.");
}

void CfdCasePage::onStoppingCriteria() {
    if (!m_stoppingDlg) {
        m_stoppingDlg = new cfd::StoppingCriteriaDialog(this);
    }
    const bool dim3 = m_ctrl->meshResult().dim == 3;
    const bool turbulence = m_ctrl->settings().turbulence;
    const bool transient = m_ctrl->settings().transient.enabled;
    if (!m_stoppingDlg->edit(m_ctrl->settings().stopping, dim3, turbulence,
                             transient, m_ctrl->settings().energy)) {
        return; // Cancel: nothing changes.
    }
    auto result = m_stoppingDlg->result();
    if (!result) return;

    // Apply live to a paused, settled run; otherwise store for the next run.
    const bool applyLive = m_running && m_ctrl->isPaused() &&
                           m_ctrl->isPausedSettled();
    if (!m_ctrl->setStoppingCriteria(*result, applyLive)) {
        // setStoppingCriteria already emitted failed() with the reason.
        return;
    }
    log(QString("Stopping criteria %1.")
            .arg(applyLive ? "applied to the active run"
                           : "stored for the next run"));
}

void CfdCasePage::onInitialize() {
    if (m_running) {
        log("Stop the current run before initializing.");
        return;
    }
    if (!m_ctrl->meshResult().renderMesh) {
        log("Load a mesh first.");
        return;
    }
    const int dim = m_ctrl->meshResult().dim;
    collectSettings();
    // (residuals are cleared only after the user confirms initialization)

    CfdInitializeDialog dlg(dim, m_ctrl->settings().turbulence,
                            m_ctrl->settings().energy, this);
    if (dlg.exec() != QDialog::Accepted) return;

    emit residualsCleared();

    const cfd::InitConditions ic = dlg.conditions();

    auto rm = m_ctrl->initialize(ic);
    if (!rm) {
        log(m_ctrl->lastError().isEmpty() ? "No mesh loaded." : m_ctrl->lastError());
        return;
    }
    S()->applyLoadedMesh(rm, "cfd_solution");
    const QString velocity = dim >= 3
        ? QString("U=(%1,%2,%3)").arg(ic.ux).arg(ic.uy).arg(ic.uz)
        : QString("U=(%1,%2)").arg(ic.ux).arg(ic.uy);
    log(QString("Initialized: %1, p=%2.").arg(velocity).arg(ic.pressure));
    m_canStep = true;
    m_canContinue = false;
    if (m_runBtn) m_runBtn->setText("Run");
}

void CfdCasePage::buildUpdateMenu() {
    m_updateMenu = new QMenu(tr("Update"), this);

    auto* panel = new QWidget(m_updateMenu);
    panel->setFixedWidth(180);
    auto* panelLay = new QVBoxLayout(panel);
    panelLay->setContentsMargins(8, 8, 8, 8);
    panelLay->setSpacing(6);

    auto* triggerRow = new QWidget(panel);
    auto* triggerLay = new QHBoxLayout(triggerRow);
    triggerLay->setContentsMargins(0, 0, 0, 0);
    auto* triggerLabel = new QLabel(tr("Trigger"), triggerRow);
    triggerLabel->setFixedWidth(72);
    triggerLay->addWidget(triggerLabel);
    m_updateModeCombo = new QComboBox(triggerRow);
    m_updateModeCombo->addItem(tr("Time Steps"));
    m_updateModeCombo->addItem(tr("Seconds"));
    triggerLay->addWidget(m_updateModeCombo, 1);
    panelLay->addWidget(triggerRow);

    auto* valueRow = new QWidget(panel);
    auto* valueLay = new QHBoxLayout(valueRow);
    valueLay->setContentsMargins(0, 0, 0, 0);
    m_updateValueLabel = new QLabel(tr("Iterations"), valueRow);
    m_updateValueLabel->setFixedWidth(72);
    valueLay->addWidget(m_updateValueLabel);
    m_updateValueSpin = new QDoubleSpinBox(valueRow);
    m_updateValueSpin->setRange(1.0, 1e6);
    m_updateValueSpin->setDecimals(0);
    valueLay->addWidget(m_updateValueSpin, 1);
    panelLay->addWidget(valueRow);

    auto* panelAction = new QWidgetAction(m_updateMenu);
    panelAction->setDefaultWidget(panel);
    m_updateMenu->addAction(panelAction);

    connect(m_updateModeCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            this, [this](int) { syncUpdatePolicyControls(); });
    connect(m_updateValueSpin, qOverload<double>(&QDoubleSpinBox::valueChanged),
            this, [this](double) { syncUpdatePolicyControls(); });

    syncUpdatePolicyControls();
}

void CfdCasePage::updateUpdatePolicyLabel() {
    cfd::CaseSettings::ResultUpdateMode mode = cfd::CaseSettings::ResultUpdateMode::EveryNSteps;
    int steps = 1;
    double seconds = 0.1;
    bool transient = isTransient();
    if (m_ctrl) {
        const auto& s = m_ctrl->settings();
        mode = s.resultUpdateMode;
        steps = s.visualizationInterval;
        seconds = s.resultUpdateTimeInterval;
        if (!transient && mode != cfd::CaseSettings::ResultUpdateMode::EveryNSteps) {
            mode = cfd::CaseSettings::ResultUpdateMode::EveryNSteps;
            seconds = 0.0;
            m_ctrl->setResultUpdatePolicy(
                cfd::CaseSettings::ResultUpdateMode::EveryNSteps, steps, 0.0);
        }
    }
    const bool toTime = mode == cfd::CaseSettings::ResultUpdateMode::EveryNTime;
    if (m_updateModeCombo) {
        m_updateModeCombo->blockSignals(true);
        m_updateModeCombo->clear();
        if (transient) {
            m_updateModeCombo->addItem(tr("Time Steps"));
            m_updateModeCombo->addItem(tr("Seconds"));
            m_updateModeCombo->setCurrentIndex(toTime ? 1 : 0);
            m_updateModeCombo->setEnabled(true);
        } else {
            m_updateModeCombo->addItem(tr("Iterations"));
            m_updateModeCombo->setCurrentIndex(0);
            m_updateModeCombo->setEnabled(false);
        }
        m_updateModeCombo->blockSignals(false);
    }
    if (m_updateValueSpin) {
        m_updateValueSpin->blockSignals(true);
        m_updateValueSpin->setDecimals(toTime ? 6 : 0);
        m_updateValueSpin->setRange(toTime ? 0.0 : 1.0, 1e6);
        m_updateValueSpin->setValue(toTime ? seconds : steps);
        m_updateValueSpin->blockSignals(false);
    }
    if (m_updateValueLabel)
        m_updateValueLabel->setText(toTime ? tr("Seconds") : (transient ? tr("Time Steps") : tr("Iterations")));
    if (m_updateMenu) {
        QString title = tr("Update");
        if (toTime) title = tr("Update: %1 s").arg(seconds);
        else if (transient) title = tr("Update: %1 Step").arg(steps);
        else title = tr("Update: %1 Iteration").arg(steps);
        m_updateMenu->setTitle(title);
    }
}

void CfdCasePage::syncUpdatePolicyControls() {
    if (m_updateModeCombo && m_updateValueSpin && m_ctrl && !m_ctrl->isRunning()) {
        const bool transient = isTransient();
        const bool toTime = transient && m_updateModeCombo->currentIndex() == 1;
        m_ctrl->setResultUpdatePolicy(
            toTime ? cfd::CaseSettings::ResultUpdateMode::EveryNTime
                   : cfd::CaseSettings::ResultUpdateMode::EveryNSteps,
            toTime ? 1 : static_cast<int>(m_updateValueSpin->value()),
            toTime ? m_updateValueSpin->value() : 0.0);
    }
    updateUpdatePolicyLabel();
}

void CfdCasePage::onExport() {
    if (m_running && !(m_ctrl->isPaused() && m_ctrl->isPausedSettled())) {
        log("Pause the run before exporting.");
        return;
    }
    const QString path = QFileDialog::getSaveFileName(this, "Export Solution", "cfd_solution.vtu",
                                                      "VTK (*.vtu)");
    if (path.isEmpty()) return;
    m_ctrl->exportVtu(path);
    // On failure the controller emits failed(), which onFailed() already logs.
    if (m_ctrl->lastError().isEmpty()) log("Exported " + QFileInfo(path).fileName());
}

void CfdCasePage::onSaveCase() {
    if (m_running && !(m_ctrl->isPaused() && m_ctrl->isPausedSettled())) {
        log("Pause the run before saving; the file is written once the solver stops at a step boundary.");
        return;
    }
    const QString path = QFileDialog::getSaveFileName(this, "Save Case", "cfd_case.scfd",
                                                      "CFD Case (*.scfd)");
    if (path.isEmpty()) return;
    // While a run is active the inputs may have been edited but not applied:
    // persist the settings the solver is actually using, not the edit buffer.
    if (!m_running) collectSettings();
    if (m_ctrl->saveCase(path)) {
        log("\nSaved to " + QFileInfo(path).absoluteFilePath());
        if (S()) S()->addRecentFile(path);
    }
    else log("Save failed: " + m_ctrl->lastError());
}

void CfdCasePage::onLoadCase() {
    if (m_running) {
        log("Stop the current run before loading a case.");
        return;
    }
    const QString path = QFileDialog::getOpenFileName(this, "Load Case", QString(),
                                                      "CFD Case (*.scfd)");
    if (path.isEmpty()) return;
    if (m_ctrl->loadCase(path)) {
        log("Loaded " + QFileInfo(path).fileName());
        if (S()) S()->addRecentFile(path);
    } else {
        log("Load failed: " + m_ctrl->lastError());
    }
}

void CfdCasePage::loadMeshFromPath(const QString& path) {
    if (!m_ctrl || path.isEmpty()) return;
    if (m_ctrl->loadMesh(path)) {
        if (S()) S()->addRecentFile(path);
    } else {
        log("Load failed: " + m_ctrl->lastError());
    }
}

void CfdCasePage::loadCaseFromPath(const QString& path) {
    if (!m_ctrl || path.isEmpty()) return;
    if (m_ctrl->loadCase(path)) {
        // onCaseLoaded() is invoked via the caseLoaded() signal â€” do NOT call it directly.
        if (S()) S()->addRecentFile(path);
    }
}
void CfdCasePage::onCaseLoaded() {
    if (!S() || !m_ctrl) return;
    m_canStep = true;
    // A restored case with solution fields continues from them: Step/Run
    // must not take the fresh-run path, which clears the monitor history
    // (controller + plot) that was just restored from the file.
    m_canContinue = m_ctrl->currentSolution().hasFields();
    if (m_runBtn) m_runBtn->setText(m_canContinue ? "Continue" : "Run");
    m_meshName = m_ctrl->meshName();
    m_patchBCs = m_ctrl->patchBCs();
    applySettings(m_ctrl->settings());

    // loadCase() deliberately emits only caseLoaded(): apply the mesh exactly
    // once here instead of once per signal.
    auto rm = m_ctrl->resultMesh();
    if (rm) {
        S()->applyLoadedMesh(rm, m_meshName.isEmpty() ? "CFD Result" : m_meshName);
    } else {
        onMeshLoaded();
    }

    const auto& s = m_ctrl->settings();
    if (s.transient.enabled) {
        const int step = m_ctrl->currentStep();
        const double t = m_ctrl->currentTime();
        if (step > 0 || t > 0.0) {
            log(QString("Loaded step %1, t = %2 s (Solver continues from here, if not initialized)").arg(step).arg(t, 0, 'g', 8));
        } else {
            log("Loaded case (fresh transient start at t = 0).");
        }
    } else {
        log(QString("Loaded case: %1").arg(m_meshName));
    }
    emit monitorHistoryRestored();
    setRunning(false);
}

void CfdCasePage::onProgress(int iteration, double continuity, double momentum) {
    emit residualPoint(iteration, continuity, momentum);
    // Also refresh the pause/step button state on each iteration boundary so the
    // UI stays in sync with the solver's paused/settled state.
    if (m_running) refreshRunControls();
}

void CfdCasePage::onTransientFrame(std::shared_ptr<const RenderMesh> mesh, int step, double time) {
    if (!S() || !m_ctrl || m_ctrl->isCancelled()) return;
    if (!mesh) return;
    // Preserve the user's scalar-color toggle: onAnimationFrame's first-frame
    // block disables it by default (animation UX), which would blank the
    // colormap mid-run.
    const bool hadScalarColor = S()->getMeshUseScalarColor();
    // Light per-frame publish: keeps the camera and the user's field selection.
    S()->onAnimationFrame(mesh, step, time);
    S()->setMeshUseScalarColor(hadScalarColor);
}

void CfdCasePage::onPauseSettled() {
    if (!S() || !m_running || !m_ctrl) return;
    if (!m_ctrl->isPausedSettled()) return;
    if (m_pauseSettledLogged) return;
    m_pauseSettledLogged = true;

    const int step = m_ctrl->currentStep();
    const double t = m_ctrl->currentTime();

    if (m_ctrl->settings().transient.enabled) {
        log(QString("Paused at step %1, t = %2 s").arg(step).arg(t, 0, 'g', 8));
        if (auto slot = m_ctrl->latestFrameSlot()) {
            if (slot->mesh && slot->mesh != m_lastFrame) {
                m_lastFrame = slot->mesh;
                S()->setComputedSnapshot(slot->computed);
                const bool hadScalarColor = S()->getMeshUseScalarColor();
                S()->onAnimationFrame(slot->mesh, slot->step, slot->time);
                S()->setMeshUseScalarColor(hadScalarColor);
            }
        } else {
            auto rm = m_ctrl->resultMesh();
            if (rm) S()->applyLoadedMesh(rm, "cfd_solution", false);
        }
    } else {
        log(QString("Paused at iteration %1").arg(step));
        auto rm = m_ctrl->resultMesh();
        if (rm) S()->applyLoadedMesh(rm, "cfd_solution", false);
    }
}

void CfdCasePage::onFinished(const QString& summary) {
    if (!S() || !m_ctrl) return;
    m_canContinue = (summary != "Interrupted");
    m_canStep = m_canContinue;
    if (m_runBtn) m_runBtn->setText(m_canContinue ? "Continue" : "Run");
    if (m_frameTimer) m_frameTimer->stop();
    m_lastFrame.reset();
    setRunning(false);
    S()->setAnimScaleGlobal(m_savedAnimGlobal);
    // Show where the run actually stopped (a paused/cancelled transient may not
    // have reached the last frame the monitor saw).
    if (m_ctrl->settings().transient.enabled) {
        const int step = m_ctrl->currentStep();
        const double t = m_ctrl->currentTime();
        if (step > 0 || t > 0.0) {
            log(QString("%1 â€” step %2, t = %3 s").arg(summary).arg(step).arg(t, 0, 'g', 8));
        } else {
            log(summary);
        }
    } else {
        log(summary);
    }
    const bool cancelled = summary == "Cancelled";
    auto rm = m_ctrl->resultMesh();
    if (!rm) { log("(no result mesh)"); return; }
    try {
        S()->applyLoadedMesh(rm, "cfd_solution", !cancelled);
        log(cancelled ? "Cancelled (visualized)" : "Visualized in viewport.");
    } catch (const std::exception& e) {
        log(QString("Visualize failed: %1").arg(e.what()));
    }
}

void CfdCasePage::onFailed(const QString& error) {
    if (!S() || !m_ctrl) return;
    m_canContinue = false;
    if (m_runBtn) m_runBtn->setText("Run");
    if (m_frameTimer) m_frameTimer->stop();
    m_lastFrame.reset();
    setRunning(false);
    S()->setAnimScaleGlobal(m_savedAnimGlobal);
    log("Failed: " + error);
}

} // namespace sidebar

