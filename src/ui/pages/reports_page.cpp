#include "reports_page.h"

#include "ui/controllers/cfd_controller.h"
#include "ui/panel_helpers.h"
#include "ui/widgets/plot_window.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QAbstractItemView>
#include <QLabel>
#include <QListWidget>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <cmath>

namespace sidebar {
namespace {

const cfd::ReportType kTypes[] = {
    cfd::ReportType::Force, cfd::ReportType::PressureForce, cfd::ReportType::ViscousForce,
    cfd::ReportType::Moment, cfd::ReportType::ForceCoefficients,
    cfd::ReportType::SurfaceIntegral, cfd::ReportType::Area, cfd::ReportType::AreaAverage,
    cfd::ReportType::Average, cfd::ReportType::Sum, cfd::ReportType::MinMax,
    cfd::ReportType::MassFlow, cfd::ReportType::VolumeFlow,
};


// Reports that integrate a scalar field need the field selector.
bool usesField(cfd::ReportType t) {
    return t == cfd::ReportType::SurfaceIntegral || t == cfd::ReportType::AreaAverage
        || t == cfd::ReportType::Average || t == cfd::ReportType::Sum
        || t == cfd::ReportType::MinMax;
}

QDoubleSpinBox* makeSpin(QWidget* parent, double lo, double hi, double val, int decimals,
                        const QString& tip) {
    auto* spin = new QDoubleSpinBox(parent);
    spin->setRange(lo, hi);
    spin->setDecimals(decimals);
    spin->setValue(val);
    spin->setToolTip(tip);
    spin->setKeyboardTracking(false);
    return spin;
}

} // namespace

ReportsPage::ReportsPage(RenderSettings* settings, CfdController* controller,
                         PlotWindow* plotWindow, QWidget* parent)
    : SidebarPage(settings, parent), m_ctrl(controller), m_plotWindow(plotWindow) {
    auto* content = new QWidget;
    auto* lay = new QVBoxLayout(content);
    lay->setContentsMargins(10, 8, 10, 8); // shared page margins (see sweep contract)
    lay->setSpacing(4);

    auto* header = new QLabel(tr("Boundary Reports"));
    header->setObjectName("reportsHeader");
    lay->addWidget(header);

    auto* patchLabel = new QLabel(tr("Patches"));
    lay->addWidget(patchLabel);
    m_patchList = new QListWidget;
    m_patchList->setSelectionMode(QAbstractItemView::ExtendedSelection);
    m_patchList->setTextElideMode(Qt::ElideRight);
    m_patchList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_patchList->setMinimumHeight(72);
    lay->addWidget(m_patchList);

    m_typeCombo = new QComboBox;
    for (cfd::ReportType t : kTypes)
        m_typeCombo->addItem(QString::fromUtf8(cfd::reportTypeName(t)), static_cast<int>(t));
    lay->addWidget(m_typeCombo);

    m_fieldCombo = new QComboBox;
    lay->addWidget(m_fieldCombo);

    // Reference values (force coefficients only).
    m_refGroup = new QWidget;
    auto* refLay = new QVBoxLayout(m_refGroup);
    refLay->setContentsMargins(0, 0, 0, 0);
    refLay->setSpacing(2);
    m_rhoSpin = makeSpin(m_refGroup, 0.0, 1e9, controller ? controller->settings().rho : 1.0, 4,
                         tr("Reference density for force coefficients"));
    m_uRefSpin = makeSpin(m_refGroup, 0.0, 1e9, 1.0, 4, tr("Reference velocity"));
    m_aRefSpin = makeSpin(m_refGroup, 0.0, 1e12, 0.0, 4, tr("Reference area (0 = patch area)"));
    m_lRefSpin = makeSpin(m_refGroup, 0.0, 1e12, 0.0, 4, tr("Reference length (0 = bbox diagonal)"));
    const std::pair<const char*, QDoubleSpinBox*> refs[] = {
        {"Rho ref", m_rhoSpin}, {"U ref", m_uRefSpin},
        {"A ref", m_aRefSpin}, {"L ref", m_lRefSpin},
    };
    auto* refForm = new QFormLayout;
    refForm->setContentsMargins(0, 0, 0, 0);
    refForm->setSpacing(6);
    refLay->addLayout(refForm);
    for (const auto& [label, spin] : refs)
        sb::addCtlRow(refForm, QString(), QString::fromUtf8(label), spin);
    lay->addWidget(m_refGroup);

    m_addBtn = new QPushButton(tr("Add Report"));
    lay->addWidget(m_addBtn);

    m_table = new QTableWidget(0, 3);
    m_table->setHorizontalHeaderLabels({tr("Report"), tr("Quantity"), tr("Value")});
    // Stretch, not content-sized: long report names must elide inside the
    // sidebar instead of widening the page past it.
    m_table->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    m_table->horizontalHeader()->setStretchLastSection(false);
    m_table->setTextElideMode(Qt::ElideRight);
    m_table->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    m_table->verticalHeader()->setVisible(false);
    m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    m_table->setMinimumHeight(110);
    lay->addWidget(m_table);

    // 2x2: four controls in one row overflow the 240px sidebar.
    auto* actions = new QGridLayout;
    m_evalBtn = new QPushButton(tr("Evaluate"));
    m_recordCb = new QCheckBox(tr("Record"));
    m_recordCb->setToolTip(tr("Sample every published solver frame and plot the history"));
    if (controller) m_recordCb->setChecked(controller->reportRecording());
    m_exportBtn = new QPushButton(tr("Export"));
    m_exportBtn->setToolTip(tr("Write the recorded report history to CSV"));
    m_clearBtn = new QPushButton(tr("Clear"));
    actions->addWidget(m_evalBtn, 0, 0);
    actions->addWidget(m_recordCb, 0, 1);
    actions->addWidget(m_exportBtn, 1, 0);
    actions->addWidget(m_clearBtn, 1, 1);
    lay->addLayout(actions);

    m_statusLabel = new QLabel;
    m_statusLabel->setWordWrap(true);
    m_statusLabel->setStyleSheet("color: palette(mid);");
    lay->addWidget(m_statusLabel);
    lay->addStretch();

    // --- Wiring ---------------------------------------------------------
    connect(m_typeCombo, QOverload<int>::of(&QComboBox::currentIndexChanged),
            this, [this](int) { updateControlGating(); });
    connect(m_patchList, &QListWidget::itemSelectionChanged,
            this, [this]() { updateControlGating(); });
    connect(m_addBtn, &QPushButton::clicked, this, &ReportsPage::addReport);
    connect(m_evalBtn, &QPushButton::clicked, this, &ReportsPage::evaluateNow);
    connect(m_exportBtn, &QPushButton::clicked, this, [this]() {
        if (m_plotWindow) m_plotWindow->exportReportCsv();
    });
    connect(m_clearBtn, &QPushButton::clicked, this, &ReportsPage::clearReports);
    connect(m_recordCb, &QCheckBox::toggled, this, [this](bool on) {
        if (m_ctrl) m_ctrl->setReportRecording(on);
        // Recording is an explicit request to watch the history: bring the
        // shared Monitor Plot to the front instead of a private chart.
        if (on) emit monitorRequested(3);
        if (on) evaluateNow();
    });

    if (m_ctrl) {
        connect(m_ctrl, &CfdController::meshLoaded, this, [this]() {
            m_specs.clear();
            m_latest.clear();
            if (m_plotWindow)
                for (const QString& name : m_reportSeries) m_plotWindow->removeReportSeries(name);
            m_reportSeries.clear();
            m_ctrl->clearReportHistory(); // a new mesh invalidates the old reports
            m_ctrl->setReportSpecs({});
            m_ctrl->setReportRecording(false);
            m_table->setRowCount(0);
            m_rhoSpin->setValue(m_ctrl->settings().rho);
            refreshPatches();
        });
        connect(m_ctrl, &CfdController::caseLoaded, this, [this]() {
            m_rhoSpin->setValue(m_ctrl->settings().rho);
            refreshPatches();
            replayControllerHistory();
        });
        connect(m_ctrl, &CfdController::solutionInitialized, this, [this]() {
            // Fresh solution: drop the monitor samples, keep the definitions.
            if (m_plotWindow)
                for (const QString& name : m_reportSeries) m_plotWindow->removeReportSeries(name);
            m_reportSeries.clear();
            m_latest.clear();
            m_table->setRowCount(0);
            m_statusLabel->setText(tr("Report monitor cleared (solution initialized)."));
        });
        // Recording itself lives in the controller (runs even before this
        // page is built); here we only mirror its samples into the table.
        connect(m_ctrl, &CfdController::reportSamplesRecorded, this,
                [this](const std::vector<cfd::ReportSample>& samples) {
                    m_latest = samples;
                    rebuildTable();
                    if (!samples.empty())
                        m_statusLabel->setText(tr("%1 report(s) at iteration %2")
                                                   .arg(samples.size()).arg(samples.front().iteration));
                    for (const auto& sample : samples)
                        for (const auto& value : sample.values)
                            if (std::isfinite(value.value))
                                m_reportSeries.insert(QString::fromStdString(sample.specName) + ": "
                                                      + QString::fromStdString(value.label));
                });
        connect(m_ctrl, &CfdController::reportRecordingChanged, this, [this](bool on) {
            m_recordCb->blockSignals(true);
            m_recordCb->setChecked(on);
            m_recordCb->blockSignals(false);
        });
        connect(m_ctrl, &CfdController::finished, this, [this](const QString&) { evaluateNow(); });
    }

    refreshPatches();
    updateControlGating();
    // A case may have been loaded before this page was ever built.
    replayControllerHistory();
    setContent(content);
}

std::vector<std::string> ReportsPage::selectedPatches() const {
    std::vector<std::string> out;
    for (const QListWidgetItem* item : m_patchList->selectedItems())
        out.push_back(item->text().toStdString());
    return out;
}

void ReportsPage::refreshPatches() {
    if (!m_patchList) return;
    m_patchList->clear();
    if (!m_ctrl) return;
    const auto& res = m_ctrl->meshResult();
    std::vector<std::string> names;
    if (res.mesh3) names = res.mesh3->boundaryGroupNames();
    else if (res.mesh2) names = res.mesh2->boundaryGroupNames();
    if (names.empty()) {
        m_statusLabel->setText(tr("Load a CFD mesh to report on its boundaries."));
        updateControlGating();
        return;
    }
    for (const auto& name : names) m_patchList->addItem(QString::fromStdString(name));
    m_statusLabel->clear();
    updateControlGating();
}

// Field list mirrors the Scalar page: turbulence fields only with SST on,
// Temperature only with energy on (same gates as result publishing).
void ReportsPage::refreshFieldCombo() {
    if (!m_fieldCombo) return;
    const bool turbulence = m_ctrl && m_ctrl->settings().turbulence;
    const bool energy = m_ctrl && m_ctrl->settings().energy;
    const QString current = m_fieldCombo->currentData().toString();
    m_fieldCombo->clear();
    for (const auto& info : cfd::reportFieldCatalog()) {
        const bool turbField = info.name == "k" || info.name == "omega" || info.name == "nut";
        const bool energyField = info.name == "Temperature";
        if (turbField && !turbulence) continue;
        if (energyField && !energy) continue;
        m_fieldCombo->addItem(QString::fromStdString(info.label),
                              QString::fromStdString(info.name));
    }
    const int idx = current.isEmpty() ? -1 : m_fieldCombo->findData(current);
    m_fieldCombo->setCurrentIndex(idx >= 0 ? idx : 0);
}

void ReportsPage::updateControlGating() {
    refreshFieldCombo();
    const bool hasPatches = m_patchList && !m_patchList->selectedItems().isEmpty();
    const auto type = static_cast<cfd::ReportType>(m_typeCombo->currentData().toInt());
    if (m_fieldCombo) m_fieldCombo->setEnabled(usesField(type));
    if (m_refGroup) m_refGroup->setEnabled(type == cfd::ReportType::ForceCoefficients);
    if (m_addBtn) m_addBtn->setEnabled(hasPatches);
    if (m_evalBtn) m_evalBtn->setEnabled(!m_specs.empty());
    if (m_clearBtn) m_clearBtn->setEnabled(!m_specs.empty());
}

void ReportsPage::addReport() {
    if (!m_ctrl) return;
    const auto patches = selectedPatches();
    if (patches.empty()) return;
    const auto type = static_cast<cfd::ReportType>(m_typeCombo->currentData().toInt());
    const QString field = m_fieldCombo->currentData().toString();

    cfd::ReportSpec spec;
    spec.type = type;
    spec.field = field.toStdString();
    spec.patches = patches;
    spec.rhoRef = m_rhoSpin->value();
    spec.uRef = m_uRefSpin->value();
    spec.aRef = m_aRefSpin->value();
    spec.lRef = m_lRefSpin->value();
    const QString patchText = patches.size() == 1
        ? QString::fromStdString(patches.front())
        : tr("%1 patches").arg(patches.size());
    spec.name = QString("%1 %2 (%3)")
                    .arg(QString::fromUtf8(cfd::reportTypeName(type)))
                    .arg(m_specs.size() + 1)
                    .arg(patchText)
                    .toStdString();

    m_specs.push_back(std::move(spec));
    if (m_ctrl) m_ctrl->setReportSpecs(m_specs);
    evaluateNow();
    updateControlGating();
}

void ReportsPage::clearReports() {
    m_specs.clear();
    if (m_ctrl) m_ctrl->setReportSpecs(m_specs);
    if (m_ctrl) m_ctrl->setReportRecording(false);
    m_latest.clear();
    m_table->setRowCount(0);
    if (m_plotWindow) {
        // Only the series this page owns; residual and other monitor series stay.
        for (const QString& name : m_reportSeries) m_plotWindow->removeReportSeries(name);
    }
    m_reportSeries.clear();
    m_statusLabel->clear();
    updateControlGating();
}

void ReportsPage::evaluateNow() {
    if (!m_ctrl || m_specs.empty()) return;
    m_latest = m_ctrl->evaluateReports(m_specs);
    if (m_latest.empty()) {
        m_statusLabel->setText(tr("No solution yet - run the solver to get field data."));
        return;
    }
    rebuildTable();
    int iteration = m_latest.front().iteration;
    m_statusLabel->setText(tr("%1 report(s) at iteration %2").arg(m_latest.size()).arg(iteration));
    if (m_recordCb->isChecked() && m_ctrl) m_ctrl->recordReportSamples(m_latest);
}

void ReportsPage::replayControllerHistory() {
    if (!m_ctrl) return;
    // Definitions first: they are what makes the replayed history continue-able.
    m_specs = m_ctrl->reportSpecs();
    const auto& hist = m_ctrl->reportHistorySnapshot();
    // The plot replay itself is owned by MainWindow::syncMonitorHistoryToPlot
    // (runs on case load and when the plot surface is first built, whether or
    // not this page exists yet). Here we only adopt ownership of the restored
    // series names so Clear can remove them later.
    m_reportSeries.clear();
    for (const auto& pt : hist) m_reportSeries.insert(pt.series);
    // Rebuild the table's latest values from the last recorded iteration
    // (series names are "specName: label"), ordered by the restored specs.
    // Without this the page stays empty even though the plot replays fine.
    m_latest.clear();
    if (!hist.empty()) {
        const int lastIter = hist.back().iteration;
        std::vector<cfd::ReportSample> grouped;
        for (const auto& pt : hist) {
            if (pt.iteration != lastIter) continue;
            const int sep = pt.series.lastIndexOf(": ");
            if (sep < 0) continue;
            const std::string specName = pt.series.left(sep).toStdString();
            cfd::ReportSample* sample = nullptr;
            for (auto& g : grouped)
                if (g.specName == specName) { sample = &g; break; }
            if (!sample) {
                grouped.push_back({specName, pt.iteration, pt.time, {}});
                sample = &grouped.back();
            }
            sample->values.push_back({pt.series.mid(sep + 2).toStdString(), pt.value});
        }
        std::vector<bool> placed(grouped.size(), false);
        for (const auto& spec : m_specs) {
            for (size_t gi = 0; gi < grouped.size(); ++gi) {
                if (!placed[gi] && grouped[gi].specName == spec.name) {
                    m_latest.push_back(std::move(grouped[gi]));
                    placed[gi] = true;
                }
            }
        }
        for (size_t gi = 0; gi < grouped.size(); ++gi)
            if (!placed[gi]) m_latest.push_back(std::move(grouped[gi]));
    }
    if (m_latest.empty() && !m_specs.empty()) {
        evaluateNow(); // no recorded history: fall back to the current solution
    } else {
        rebuildTable();
        if (!m_latest.empty())
            m_statusLabel->setText(tr("%1 report(s) at iteration %2")
                                       .arg(m_latest.size()).arg(m_latest.front().iteration));
    }
    // Recording state is controller-owned (re-armed on case load when a
    // recorded history came back); just mirror it into the checkbox.
    if (m_recordCb) {
        m_recordCb->blockSignals(true);
        m_recordCb->setChecked(m_ctrl->reportRecording());
        m_recordCb->blockSignals(false);
    }
    updateControlGating();
}

void ReportsPage::rebuildTable() {
    int rows = 0;
    for (const auto& sample : m_latest) rows += static_cast<int>(sample.values.size());
    m_table->setRowCount(rows);
    int row = 0;
    for (const auto& sample : m_latest) {
        for (const auto& value : sample.values) {
            m_table->setItem(row, 0, new QTableWidgetItem(QString::fromStdString(sample.specName)));
            m_table->setItem(row, 1, new QTableWidgetItem(QString::fromStdString(value.label)));
            const QString text = std::isfinite(value.value)
                ? QString::number(value.value, 'g', 6) : QStringLiteral("n/a");
            m_table->setItem(row, 2, new QTableWidgetItem(text));
            ++row;
        }
    }
}

} // namespace sidebar
