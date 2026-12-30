#include "plots_page.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFontMetrics>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QMap>
#include <QPushButton>
#include <QScrollArea>
#include <QSpinBox>
#include <QStackedWidget>
#include <QToolButton>
#include <QVBoxLayout>
#include <cmath>
#include <functional>

#include <QStandardItemModel>

#include "ui/render_settings.h"
#include "ui/panel_helpers.h"
#include "ui/vector_input.h"
#include "ui/uikit.h"
#include "ui/widgets/plot_window.h"

namespace sidebar {

PlotsPage::PlotsPage(RenderSettings* settings, PlotWindow* plotWindow,
                     bool viewportVisible, QWidget* parent)
    : SidebarPage(settings, parent), m_plotWindow(plotWindow) {
    auto* content = new QWidget;
    auto* lay = new QVBoxLayout(content);
    lay->setContentsMargins(10, 8, 10, 8);
    lay->setSpacing(4);
    auto* s = S();

    // Grid controls are identical for both monitor panes; the setters differ.
    auto addGridControls = [](sb::InspectorBuilder& b, const QString& tag, double initialOpacity,
                              const std::function<void(bool)>& setGrid,
                              const std::function<void(bool)>& setMinor,
                              const std::function<void(double)>& setOpacity,
                              MonitorPaneControls& out) {
        out.gridCb = b.checkRow(QStringLiteral("gridCb"), QObject::tr("Grid"), true);
        out.minorCb = b.checkRow(QStringLiteral("minorGridCb"), QObject::tr("Minor grid"), true);
        auto opacityRow = b.sliderRow(tag + "GridOpacityLabel", QObject::tr("Grid opacity"),
                                      initialOpacity, 0.0, 1.0, 2, setOpacity, 0.01);
        out.opacitySlider = opacityRow.slider;
        out.opacityLabel = opacityRow.valueLabel;
        QObject::connect(out.gridCb, &QCheckBox::toggled, out.minorCb, [setGrid, minorCb = out.minorCb](bool on) {
            setGrid(on);
            minorCb->setEnabled(on);
        });
        QObject::connect(out.minorCb, &QCheckBox::toggled, out.minorCb, setMinor);
    };

    // --- viewport toggle ---
    auto* openBtn = new QPushButton(tr("Open Plots"));
    openBtn->setToolTip(tr("Open Plots Viewport"));
    m_openBtn = openBtn;
    openBtn->setCheckable(true);
    openBtn->blockSignals(true);
    openBtn->setChecked(viewportVisible);
    openBtn->blockSignals(false);
    openBtn->setMinimumHeight(32);
    lay->addWidget(openBtn);



    // --- parameter stack: one pane per mode ---
    // Row pattern mirrors probe_page.ui: one fixed 56px label column so every
    // value widget line up at the same x, spacing 4/6; the pane pins its rows
    // to the top and the stacked widget is capped at its size hint so the
    // panel's spare height stays at the bottom.
    auto* histPane = new QWidget;
    {
        auto* hl = new QVBoxLayout(histPane);
        hl->setContentsMargins(0, 0, 0, 0);
        hl->setSpacing(4);
        sb::InspectorBuilder hb(hl);
        m_histFieldCombo = hb.comboRow("plotFieldLabel", tr("Field"));
        m_histFieldCombo->setFixedHeight(sb::kControlHeight);
        m_histPlacementCombo = hb.comboRow("plotPlacementLabel", tr("Node/Cell"),
                                           {tr("Vertex"), tr("Cell")});
        m_histPlacementCombo->setFixedHeight(sb::kControlHeight);
        m_histPlacementCombo->setToolTip(tr("Vertex = per-vertex (point) values, post-split, extrapolated if needed. Cell = raw per-cell values."));
        m_histBinsSpin = hb.spinRow("plotBinsLabel", tr("Bins"));
        m_histBinsSpin->setRange(8, 512);
        m_histBinsSpin->setValue(64);
        m_histBinsSpin->setSingleStep(8);
        hl->addStretch(1);
    }

    auto* linePane = new QWidget;
    {
        auto* ll = new QVBoxLayout(linePane);
        ll->setContentsMargins(0, 0, 0, 0);
        ll->setSpacing(4);
        sb::InspectorBuilder lb(ll);
        m_lineFieldCombo = lb.comboRow("plotLineFieldLabel", tr("Field"));
        m_lineFieldCombo->setFixedHeight(sb::kControlHeight);
        m_linePlacementCombo = lb.comboRow("plotLinePlacementLabel", tr("Node/Cell"),
                                           {tr("Vertex"), tr("Cell")});
        m_linePlacementCombo->setFixedHeight(sb::kControlHeight);
        m_linePlacementCombo->setToolTip(tr("Vertex = trilinear point, Cell = nearest cell"));
        m_samplesSpin = lb.spinRow("plotSamplesLabel", tr("Samples"));
        m_samplesSpin->setRange(32, 2048);
        m_samplesSpin->setValue(256);
        m_samplesSpin->setSingleStep(32);
        m_compareCb = new QCheckBox(tr("Compare"));
        m_compareCb->setToolTip(tr("Draw the same field sampled at the other placement as a dashed curve: "
                                   "Cell = nearest cell (piecewise constant), Vertex = trilinear. Their split "
                                   "reveals interpolation/extrapolation error along the line."));
        lb.addWidget(m_compareCb);
    // Axis bounds: Auto follows the data; unchecking enables X/Y min/max.
    m_lineAutoBoundsCb = new QCheckBox(tr("Auto bounds"));
    m_lineAutoBoundsCb->setChecked(true);
    lb.addWidget(m_lineAutoBoundsCb);
    auto makeBoundSpin = [linePane]() {
        auto* spin = new QDoubleSpinBox(linePane);
        spin->setRange(-1e12, 1e12);
        spin->setDecimals(6);
        spin->setButtonSymbols(QAbstractSpinBox::NoButtons); // hint fits narrow inspector
        spin->setSingleStep(0.01);
        spin->setEnabled(false);
        spin->setToolTip(tr("Applies when Auto bounds is off"));
        return spin;
    };
    m_lineXMinSpin = makeBoundSpin();
    m_lineXMaxSpin = makeBoundSpin();
    m_lineYMinSpin = makeBoundSpin();
    m_lineYMaxSpin = makeBoundSpin();
    ll->addWidget(uikit::boundsGrid(linePane, m_lineXMinSpin, m_lineXMaxSpin,
                                    m_lineYMinSpin, m_lineYMaxSpin));
    auto applyLineBounds = [this]() {
        if (!m_plotWindow) return;
        const bool autoB = m_lineAutoBoundsCb->isChecked();
        m_plotWindow->setLineXRange(autoB, float(m_lineXMinSpin->value()), float(m_lineXMaxSpin->value()));
        m_plotWindow->setLineYRange(autoB, float(m_lineYMinSpin->value()), float(m_lineYMaxSpin->value()));
    };
    connect(m_lineAutoBoundsCb, &QCheckBox::toggled, this, [this, applyLineBounds](bool on) {
        for (auto* sp : {m_lineXMinSpin, m_lineXMaxSpin, m_lineYMinSpin, m_lineYMaxSpin})
            sp->setEnabled(!on);
        if (!on && m_plotWindow) {
            const auto xr = m_plotWindow->lineXDataRange();
            const auto yr = m_plotWindow->lineYDataRange();
            auto setSpin = [](QDoubleSpinBox* sp, double v) {
                sp->blockSignals(true); sp->setValue(v); sp->blockSignals(false);
            };
            setSpin(m_lineXMinSpin, xr.first);
            setSpin(m_lineXMaxSpin, xr.second);
            setSpin(m_lineYMinSpin, yr.first);
            setSpin(m_lineYMaxSpin, yr.second);
        }
        applyLineBounds();
    });
    for (auto* sp : {m_lineXMinSpin, m_lineXMaxSpin, m_lineYMinSpin, m_lineYMaxSpin})
        connect(sp, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                [applyLineBounds](double) { applyLineBounds(); });
        auto* pinRow = new QHBoxLayout;
        pinRow->setSpacing(4);
        auto* pinBtn = new QPushButton(tr("Pin line"));
        auto* clearPinBtn = new QPushButton(tr("Clear"));
        pinBtn->setToolTip(tr("Snapshot the current curve onto the plot, then move P0/P1 or change samples "
                              "to lay down more lines. Pinned lines re-sample when the mesh changes."));
        pinBtn->setFixedHeight(sb::kControlHeight + 2);
        clearPinBtn->setToolTip(tr("Remove all pinned lines"));
        clearPinBtn->setFixedHeight(sb::kControlHeight + 2);
        pinBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        clearPinBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        if (m_plotWindow) {
            connect(pinBtn, &QPushButton::clicked, m_plotWindow, &PlotWindow::pinCurrentLine);
            connect(clearPinBtn, &QPushButton::clicked, m_plotWindow, &PlotWindow::clearPinnedLines);
        }
        pinRow->addWidget(pinBtn, 1);
        pinRow->addWidget(clearPinBtn, 1);
        ll->addLayout(pinRow);
        // Pinned-lines manager (isosurface-contours idiom): checkable rows so
        // removal/hiding is discoverable in the panel, not buried in the legend.
        // The block is hidden entirely until the first pin exists.
        m_pinGroup = new QWidget(linePane);
        auto* pg = new QVBoxLayout(m_pinGroup);
        pg->setContentsMargins(0, 0, 0, 0);
        pg->setSpacing(4);
        auto* pinListHeader = new QLabel(tr("Pinned Lines"));
        pinListHeader->setObjectName("plotPinListHeader");
        pg->addWidget(pinListHeader);
        m_pinList = new QListWidget(m_pinGroup);
        m_pinList->setSelectionMode(QAbstractItemView::SingleSelection);
        m_pinList->setMinimumHeight(56);
        m_pinList->setMaximumHeight(180);   // listRow rows ~26px + frame
        m_pinList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_pinList->setToolTip(tr("Eye = visible on the plot. Double-click loads the line's P0/P1, "
                                 "field, placement and samples back into this panel â€” \"Pin line\" then "
                                 "overwrites that entry. Trash deletes the pin."));
        pg->addWidget(m_pinList);
        m_pinGroup->setVisible(false);
        ll->addWidget(m_pinGroup);
        if (m_plotWindow) {
            connect(m_plotWindow, &PlotWindow::pinnedListChanged, this, [this]() { rebuildPinList(); });
            auto editSlot = [this]() {
                int r = m_pinList ? m_pinList->currentRow() : -1;
                if (r >= 0 && m_plotWindow) m_plotWindow->editPinnedLine(r);
            };
            connect(m_pinList, &QListWidget::itemDoubleClicked, this, [editSlot](QListWidgetItem*) { editSlot(); });
            connect(m_pinList, &QListWidget::currentRowChanged, this,
                    [this](int) { uikit::refreshListSelection(m_pinList); });
        }
        // Line endpoints P0 (start) â†’ P1 (end) as "[x, y, z]" vector edits,
        // same input style as the plane-section origin/normal fields.
        auto* lpHeader = new QLabel(tr("Line Points (P0 â†’ P1)"));
        lpHeader->setWordWrap(true);
        lpHeader->setObjectName("plotLinePointsHeader");
        lb.addWidget(lpHeader);
        lb.newSection();
        m_p0Edit = lb.lineEditRow("plotP0Label", tr("P0"),
                                  tr("Line start point (cyan marker in the 3D viewport)"));
        m_p0Edit->setPlaceholderText(QStringLiteral("[x, y, z]"));
        m_p1Edit = lb.lineEditRow("plotP1Label", tr("P1"),
                                  tr("Line end point (pink marker in the 3D viewport)"));
        m_p1Edit->setPlaceholderText(QStringLiteral("[x, y, z]"));
        m_showLineCb = new QCheckBox(tr("Show line"));
        m_showLineCb->setToolTip(tr("Draw the P0â†’P1 sampling line and its endpoints in the 3D viewport"));
        lb.addWidget(m_showLineCb);
        ll->addStretch(1);
    }

    // One parameterized builder for both monitor panes (Residuals/Reports):
    // initial state and sync come from RenderSettings display prefs, the
    // series list is rebuilt dynamically for both monitors.
    auto buildMonitorPane = [this, &addGridControls](PlotWindow::MonitorId id, QWidget* pane) {
        const int idx = static_cast<int>(id);
        const auto prefs = S()->getMonitorDisplay(idx);
        auto& C = m_monControls[idx];
        auto* ml = new QVBoxLayout(pane);
        ml->setContentsMargins(0, 0, 0, 0);
        ml->setSpacing(4);

        sb::InspectorBuilder mb(ml);
        C.logCb = mb.checkRow(QStringLiteral("logScaleCb"), tr("Log scale"), prefs.logScale);
        C.legendCb = mb.checkRow(QStringLiteral("legendCb"), tr("Legend"), prefs.legend);
        addGridControls(mb, idx == 0 ? "monitor" : "report", prefs.gridOpacity,
                        [this, id](bool on) { if (m_plotWindow) m_plotWindow->setMonitorGridVisible(id, on); },
                        [this, id](bool on) { if (m_plotWindow) m_plotWindow->setMonitorMinorGridVisible(id, on); },
                        [this, id](double v) { if (m_plotWindow) m_plotWindow->setMonitorGridOpacity(id, v); },
                        C);

        C.xCombo = mb.comboRow(QString(), tr("X axis"), {tr("Iteration"), tr("Time")});
        C.xCombo->setCurrentIndex(prefs.xAxis == 1 ? 1 : 0);

        C.histCombo = mb.comboRow(QString(), tr("History"), {tr("All"), tr("Last N")});
        C.histCombo->setCurrentIndex(prefs.historyWindow > 0 ? 1 : 0);

        C.nSpin = mb.spinRow(QString(), tr("N"));
        C.nSpin->setRange(10, 100000);
        C.nSpin->setValue(prefs.historyWindow > 0 ? prefs.historyWindow : 1000);
        C.nSpin->setEnabled(prefs.historyWindow > 0);

        auto makeRangeSpin = [pane](const QString& title, double value,
                                   double lo, double hi, bool enabled) {
            auto* spin = new QDoubleSpinBox(pane);
            spin->setRange(lo, hi);
            spin->setDecimals(6);
            spin->setButtonSymbols(QAbstractSpinBox::NoButtons); // hint fits narrow inspector
            spin->setValue(value);
            spin->setEnabled(enabled);
            spin->setMinimumWidth(0);
            spin->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            spin->setToolTip(title);
            return spin;
        };
        const double yLo = idx == 0 ? 1e-30 : -1e12;   // residuals: log-friendly
        const double yHi = idx == 0 ? 1e6 : 1e12;      // reports: signed values
        C.yminSpin = makeRangeSpin(tr("Y min"), prefs.yMin, yLo, yHi, !prefs.autoY);
        C.ymaxSpin = makeRangeSpin(tr("Y max"), prefs.yMax, yLo, yHi, !prefs.autoY);
        C.xminSpin = makeRangeSpin(tr("X min"), prefs.xMin, -1e12, 1e12, !prefs.autoX);
        C.xmaxSpin = makeRangeSpin(tr("X max"), prefs.xMax, -1e12, 1e12, !prefs.autoX);

        C.autoYCb = new QCheckBox(tr("Auto Y"));
        C.autoYCb->setChecked(prefs.autoY);
        C.autoXCb = new QCheckBox(tr("Auto X"));
        C.autoXCb->setChecked(prefs.autoX);
        {
            auto* autoRow = new QWidget(pane);
            auto* autoLay = new QHBoxLayout(autoRow);
            autoLay->setContentsMargins(0, 0, 0, 0);
            autoLay->setSpacing(8);
            autoLay->addWidget(C.autoYCb);
            autoLay->addWidget(C.autoXCb);
            autoLay->addStretch(1);
            mb.addWidget(autoRow);
        }
        ml->addWidget(uikit::boundsGrid(pane, C.xminSpin, C.xmaxSpin,
                                        C.yminSpin, C.ymaxSpin));

        mb.addHeader(idx == 0 ? QStringLiteral("monitorSeriesLabel") : QStringLiteral("reportSeriesLabel"),
                     tr("Series"));
        auto* seriesHost = new QWidget;
        C.seriesLay = new QVBoxLayout(seriesHost);
        C.seriesLay->setContentsMargins(0, 0, 0, 0);
        C.seriesLay->setSpacing(2);
        ml->addWidget(seriesHost);
        ml->addStretch(1);

        QObject::connect(C.xCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                         [this, id](int i) { if (m_plotWindow) m_plotWindow->setMonitorXAxis(id, i); });
        QObject::connect(C.logCb, &QCheckBox::toggled, this, [this, id](bool on) {
            if (m_plotWindow) m_plotWindow->setMonitorLogScale(id, on);
        });
        QObject::connect(C.legendCb, &QCheckBox::toggled, this, [this, id](bool on) {
            if (m_plotWindow) m_plotWindow->setMonitorLegendVisible(id, on);
        });
        QObject::connect(C.histCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
                         [this, id](int i) {
                             if (m_plotWindow) m_plotWindow->setMonitorHistoryWindow(id, i == 1 ? m_monControls[static_cast<int>(id)].nSpin->value() : 0);
                         });
        QObject::connect(C.nSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, id](int v) {
            if (m_monControls[static_cast<int>(id)].histCombo->currentIndex() == 1 && m_plotWindow)
                m_plotWindow->setMonitorHistoryWindow(id, v);
        });
        QObject::connect(C.nSpin, &QSpinBox::valueChanged, C.nSpin, [this, id](int) {
            auto& c = m_monControls[static_cast<int>(id)];
            c.nSpin->setEnabled(c.histCombo->currentIndex() == 1);
        });
        QObject::connect(C.histCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), C.nSpin,
                         [this, id](int i) { m_monControls[static_cast<int>(id)].nSpin->setEnabled(i == 1); });
        auto applyYRange = [this, id]() {
            auto& c = m_monControls[static_cast<int>(id)];
            if (!c.autoYCb->isChecked() && m_plotWindow)
                m_plotWindow->setMonitorYRange(id, false, static_cast<float>(c.yminSpin->value()),
                                               static_cast<float>(c.ymaxSpin->value()));
        };
        QObject::connect(C.autoYCb, &QCheckBox::toggled, this, [this, id](bool on) {
            auto& c = m_monControls[static_cast<int>(id)];
            c.yminSpin->setEnabled(!on);
            c.ymaxSpin->setEnabled(!on);
            if (m_plotWindow) m_plotWindow->setMonitorYRange(id, on, static_cast<float>(c.yminSpin->value()),
                                                             static_cast<float>(c.ymaxSpin->value()));
        });
        QObject::connect(C.yminSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                         [applyYRange](double) { applyYRange(); });
        QObject::connect(C.ymaxSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                         [applyYRange](double) { applyYRange(); });
        auto applyXRange = [this, id]() {
            auto& c = m_monControls[static_cast<int>(id)];
            if (!c.autoXCb->isChecked() && m_plotWindow)
                m_plotWindow->setMonitorXRange(id, false, static_cast<float>(c.xminSpin->value()),
                                               static_cast<float>(c.xmaxSpin->value()));
        };
        QObject::connect(C.autoXCb, &QCheckBox::toggled, this, [this, id](bool on) {
            auto& c = m_monControls[static_cast<int>(id)];
            c.xminSpin->setEnabled(!on);
            c.xmaxSpin->setEnabled(!on);
            if (m_plotWindow) m_plotWindow->setMonitorXRange(id, on, static_cast<float>(c.xminSpin->value()),
                                                             static_cast<float>(c.xmaxSpin->value()));
        });
        QObject::connect(C.xminSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                         [applyXRange](double) { applyXRange(); });
        QObject::connect(C.xmaxSpin, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this,
                         [applyXRange](double) { applyXRange(); });

        rebuildMonitorSeries(id);
        syncMonitorControls(id);
        if (m_plotWindow)
            connect(m_plotWindow, &PlotWindow::monitorSeriesChanged, this,
                    [this, id](PlotWindow::MonitorId changed) {
                        if (changed == id) rebuildMonitorSeries(id);
                    });
        if (m_plotWindow)
            connect(m_plotWindow, &PlotWindow::monitorSeriesVisibilityChanged, this,
                    [this, id](PlotWindow::MonitorId changed, const QString& name, bool visible) {
                        if (changed != id) return;
                        auto& c = m_monControls[static_cast<int>(id)];
                        if (auto* cb = c.seriesChecks.value(name)) {
                            cb->blockSignals(true);
                            cb->setChecked(visible);
                            cb->blockSignals(false);
                        }
                    });
    };

    auto* monitorPane = new QWidget;
    buildMonitorPane(PlotWindow::MonitorId::Residuals, monitorPane);

    m_paramStack = new QStackedWidget(content);
    m_paramStack->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
    m_paramStack->addWidget(histPane);
    m_paramStack->addWidget(linePane);
    m_paramStack->addWidget(monitorPane);

    auto* reportPane = new QWidget;
    buildMonitorPane(PlotWindow::MonitorId::Reports, reportPane);
    m_paramStack->addWidget(reportPane);
    lay->addWidget(m_paramStack, 0);



    lay->addStretch();

    // Keep plot canvas mode in lockstep with the settings (single source of truth).
    connect(s, &RenderSettings::plotSettingsChanged, this, [this]() {
        int mode = S()->getPlotMode();
        if (m_paramStack) m_paramStack->setCurrentIndex(mode);
        if (m_plotWindow) m_plotWindow->setMode(mode);
        syncMonitorControls(PlotWindow::MonitorId::Residuals);
        syncMonitorControls(PlotWindow::MonitorId::Reports);
    });


    connect(s, &RenderSettings::plotDisplayChanged, this, [this]() {
        syncMonitorControls(PlotWindow::MonitorId::Residuals);
        syncMonitorControls(PlotWindow::MonitorId::Reports);
    });

    connect(m_histFieldCombo, &QComboBox::currentTextChanged, this, [this](const QString& t) {
        if (t == tr("(no scalar fields)")) return;
        S()->setHistField(t);
        updatePlacementCombo(m_histPlacementCombo, false);
    });
    connect(m_lineFieldCombo, &QComboBox::currentTextChanged, this, [this](const QString& t) {
        if (t == tr("(no scalar fields)")) return;
        S()->setLineField(t);
        updatePlacementCombo(m_linePlacementCombo, true);
    });
    connect(m_histPlacementCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) { if (idx >= 0) S()->setHistPlacement(idx); });
    connect(m_linePlacementCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) { if (idx >= 0) S()->setLinePlacement(idx); });
    connect(m_histBinsSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) { S()->setHistBins(v); });
    connect(m_samplesSpin, QOverload<int>::of(&QSpinBox::valueChanged), this, [this](int v) { S()->setLineSamples(v); });
    connect(m_compareCb, &QCheckBox::toggled, this, [this](bool v) { S()->setComparePlacements(v); });

    auto connectProbeEdit = [this](QLineEdit* edit, const std::function<void(const glm::vec3&)>& apply) {
        connect(edit, &QLineEdit::editingFinished, this, [this, edit, apply]() {
            glm::vec3 v;
            if (!sb::parseVec3(edit->text(), v)) return;
            m_lineAutoSeeded = false; // user moved the line; mesh loads keep their endpoints
            apply(v);
            if (m_plotWindow) m_plotWindow->scheduleRecompute();
        });
    };
    connectProbeEdit(m_p0Edit, [this](const glm::vec3& v) {
        S()->setLineP0x(v.x); S()->setLineP0y(v.y); S()->setLineP0z(v.z);
    });
    connectProbeEdit(m_p1Edit, [this](const glm::vec3& v) {
        S()->setLineP1x(v.x); S()->setLineP1y(v.y); S()->setLineP1z(v.z);
    });

    connect(m_showLineCb, &QCheckBox::toggled, this, [this](bool v) { if (S()->getShowLineProbe() != v) S()->setShowLineProbe(v); });


    // Viewport toggle -> MainWindow::setHistogramVisible
    connect(openBtn, &QPushButton::toggled, this, [this](bool checked) {
        applyViewportState();
        emit viewportToggleRequested(checked);
    });

    // Canvas may not yet hold data when the page is first built.
    connect(s, &RenderSettings::meshDataUpdated, this, [this]() {
        refreshFieldCombos();
        initLineProbeFromMeshBounds();
    });
    connect(s, &RenderSettings::meshLoadStateChanged, this, [this]() { refreshFieldCombos(); });
    connect(s, &RenderSettings::viewChanged, this, [this](ChangeFlags) { syncFromSettings(); });

    // Initial population
    refreshFieldCombos();
    initLineProbeFromMeshBounds();
    syncFromSettings();
    rebuildPinList();
    {
        int mode = s->getPlotMode();
        if (m_paramStack) m_paramStack->setCurrentIndex(mode);
        if (m_plotWindow) m_plotWindow->setMode(mode);
    }

    setContent(content);
}

void PlotsPage::setViewportVisible(bool visible) {
    if (!m_openBtn) return;
    m_openBtn->blockSignals(true);
    m_openBtn->setChecked(visible);
    m_openBtn->blockSignals(false);
    applyViewportState();
}

void PlotsPage::applyViewportState() {
    if (m_openBtn)
        m_openBtn->setText(m_openBtn->isChecked() ? tr("Hide Plot Viewport") : tr("Open Plots Viewport"));
}

// Populate the per-mode field combos from RenderSettings, preserving the
// user's previous selection and falling back to the active scalar.
void PlotsPage::refreshFieldCombos() {
    auto* s = S();
    const QStringList fields = s->getAvailableScalars();
    auto fill = [this, s, &fields](QComboBox* combo, const QString& current, bool lineMode) {        if (!combo) return;
        combo->blockSignals(true);
        combo->clear();
        if (fields.isEmpty()) {
            combo->addItem(tr("(no scalar fields)"));
            combo->setEnabled(false);
        } else {
            combo->addItems(fields);
            combo->setEnabled(true);
            int idx = combo->findText(current);
            if (idx < 0) idx = combo->findText(s->getActiveScalarNameQml());
            if (idx >= 0) combo->setCurrentIndex(idx);
        }
        combo->blockSignals(false);
        const QString selected = fields.isEmpty() ? QString() : combo->currentText();
        if (lineMode) s->setLineField(selected);
        else s->setHistField(selected);
    };
    fill(m_histFieldCombo, s->getHistField(), false);
    fill(m_lineFieldCombo, s->getLineField(), true);
    updatePlacementCombo(m_histPlacementCombo, false);
    updatePlacementCombo(m_linePlacementCombo, true);
    bool hasData = !fields.isEmpty();
    if (m_histBinsSpin) m_histBinsSpin->setEnabled(hasData);
    if (m_samplesSpin) m_samplesSpin->setEnabled(hasData);
}

// Enable/disable the Cell item of a placement combo depending on what the
// selected field actually provides (mirrors the old PlotWindow logic).
void PlotsPage::updatePlacementCombo(QComboBox* combo, bool lineMode) {
    if (!combo || !S()) return;
    auto* s = S();
    const QString field = lineMode ? s->getLineField() : s->getHistField();
    auto avail = plotPlacementAvailability(s, field);
    int cur = lineMode ? s->getLinePlacement() : s->getHistPlacement();
    if (cur == 1 && !avail.hasCell) cur = 0;
    if (cur == 0 && !avail.hasPoint && avail.hasCell) cur = 1;
    if (lineMode) s->setLinePlacement(cur);
    else s->setHistPlacement(cur);
    combo->blockSignals(true);
    combo->setCurrentIndex(cur);
    if (auto* model = qobject_cast<QStandardItemModel*>(combo->model())) {
        if (auto* item = model->item(1)) item->setEnabled(avail.hasCell);
    } else {
        combo->setItemData(1, QVariant(avail.hasCell), Qt::UserRole - 1);
    }
    combo->setToolTip(avail.hasCell ? tr("Raw cell data available") : tr("No raw cell data for this field â€” Vertex only"));
    combo->setEnabled(avail.hasPoint || avail.hasCell);
    combo->blockSignals(false);
}

// Seed the probe line along the current mesh bbox diagonal (mesh min/max,
// not the 0..1 defaults). Runs on every mesh load until the user edits the
// endpoints by hand; a manually-placed line is never stomped.
void PlotsPage::initLineProbeFromMeshBounds() {
    auto* s = S();
    if (!s || !s->getHasMeshLoaded()) return;
    if (!m_lineAutoSeeded) return;
    auto* r = s->backend();
    if (!r) return;
    auto* rm = r->lastUploadedMeshForPlot();
    if (!rm) return;
    s->setLineP0x(rm->bounds.minX); s->setLineP0y(rm->bounds.minY); s->setLineP0z(rm->bounds.minZ);
    s->setLineP1x(rm->bounds.maxX); s->setLineP1y(rm->bounds.maxY); s->setLineP1z(rm->bounds.maxZ);
    if (m_plotWindow) m_plotWindow->scheduleRecompute();
}

// Rebuild the pinned-lines list from PlotWindow's authoritative definitions.
// blockSignals during rebuild so the synthetic itemChanged ticks don't bounce
// hide flags back at PlotWindow.
void PlotsPage::rebuildPinList() {
    if (!m_pinList || !m_pinGroup) return;
    m_pinList->blockSignals(true);
    m_pinList->clear();
    int editing = m_plotWindow ? m_plotWindow->editingPin() : -1;
    if (m_plotWindow) {
        const auto infos = m_plotWindow->pinnedLineInfos();
        for (size_t i = 0; i < infos.size(); ++i) {
            auto item = new QListWidgetItem(m_pinList);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsSelectable);
            item->setToolTip(infos[i].tip);
            item->setData(Qt::UserRole, int(i));
            // Plane-section manage-list pattern: eye toggle + label + trash.
            // mark the entry loaded into the panel for in-place editing
            const QString text = (int(i) == editing) ? tr("* ") + infos[i].label : infos[i].label;
            QCheckBox* eye = nullptr;
            QPushButton* del = nullptr;
            QWidget* row = uikit::listRow(text, &eye, &del, m_pinList);
            eye->setChecked(!infos[i].hidden);
            eye->setToolTip(tr("Visible on the plot"));
            del->setToolTip(tr("Remove the pinned line"));
            const int idx = int(i);
            connect(eye, &QCheckBox::toggled, this, [this, idx](bool on) {
                if (m_plotWindow) m_plotWindow->setPinnedHiddenAt(idx, !on);
            });
            connect(del, &QPushButton::clicked, this, [this, idx]() {
                if (m_plotWindow) m_plotWindow->removePinnedLine(idx);
            });
            row->setToolTip(infos[i].tip);
            item->setSizeHint(row->sizeHint());
            m_pinList->setItemWidget(item, row);
        }
    }
    m_pinList->blockSignals(false);
    uikit::refreshListSelection(m_pinList);
    m_pinGroup->setVisible(m_pinList->count() > 0);
}

// Mirror RenderSettings back into the page (P0/P1 can be edited elsewhere,
// e.g. viewport overlays; wheel/arrow step = 1/10th of the bbox length).
void PlotsPage::syncFromSettings() {
    auto* s = S();
    if (!s) return;
    auto syncEdit = [](QLineEdit* edit, const glm::vec3& v) {
        if (!edit || edit->hasFocus()) return;
        const QString text = sb::formatVec3(v);
        if (edit->text() == text) return;
        QSignalBlocker blocker(edit);
        edit->setText(text);
    };
    syncEdit(m_p0Edit, glm::vec3(s->getLineP0x(), s->getLineP0y(), s->getLineP0z()));
    syncEdit(m_p1Edit, glm::vec3(s->getLineP1x(), s->getLineP1y(), s->getLineP1z()));
    if (m_showLineCb) {
        m_showLineCb->blockSignals(true);
        m_showLineCb->setChecked(s->getShowLineProbe());
        m_showLineCb->blockSignals(false);
    }
    if (m_compareCb) {
        m_compareCb->blockSignals(true);
        m_compareCb->setChecked(s->getComparePlacements());
        m_compareCb->blockSignals(false);
    }
}


// Mirror one monitor's RenderSettings display prefs into its sidebar pane.
void PlotsPage::syncMonitorControls(PlotWindow::MonitorId id) {
    auto* s = S();
    if (!s) return;
    const auto& C = m_monControls[static_cast<int>(id)];
    if (!C.logCb) return;
    const auto d = s->getMonitorDisplay(static_cast<int>(id));
    auto syncCb = [](QCheckBox* cb, bool v) {
        if (!cb) return;
        cb->blockSignals(true); cb->setChecked(v); cb->blockSignals(false);
    };
    syncCb(C.logCb, d.logScale);
    syncCb(C.legendCb, d.legend);
    syncCb(C.gridCb, d.grid);
    syncCb(C.minorCb, d.minorGrid);
    if (C.gridCb && C.minorCb) C.minorCb->setEnabled(d.grid);
    if (C.opacitySlider) {
        const double op = d.gridOpacity < 0.0 ? 0.0 : (d.gridOpacity > 1.0 ? 1.0 : d.gridOpacity);
        C.opacitySlider->blockSignals(true);
        C.opacitySlider->setValue(static_cast<int>(op * 1000));
        C.opacitySlider->blockSignals(false);
        if (C.opacityLabel) C.opacityLabel->setText(QString::number(op, 'f', 2));
    }
    if (C.xCombo) {
        C.xCombo->blockSignals(true);
        C.xCombo->setCurrentIndex(d.xAxis == 1 ? 1 : 0);
        C.xCombo->blockSignals(false);
    }
    if (C.histCombo) {
        C.histCombo->blockSignals(true);
        C.histCombo->setCurrentIndex(d.historyWindow > 0 ? 1 : 0);
        C.histCombo->blockSignals(false);
    }
    if (C.nSpin) {
        C.nSpin->blockSignals(true);
        C.nSpin->setValue(d.historyWindow > 0 ? d.historyWindow : 1000);
        C.nSpin->setEnabled(d.historyWindow > 0);
        C.nSpin->blockSignals(false);
    }
    syncCb(C.autoYCb, d.autoY);
    if (C.yminSpin) {
        C.yminSpin->blockSignals(true);
        C.yminSpin->setValue(d.yMin);
        C.yminSpin->setEnabled(!d.autoY);
        C.yminSpin->blockSignals(false);
    }
    if (C.ymaxSpin) {
        C.ymaxSpin->blockSignals(true);
        C.ymaxSpin->setValue(d.yMax);
        C.ymaxSpin->setEnabled(!d.autoY);
        C.ymaxSpin->blockSignals(false);
    }
    syncCb(C.autoXCb, d.autoX);
    if (C.xminSpin) {
        C.xminSpin->blockSignals(true);
        C.xminSpin->setValue(d.xMin);
        C.xminSpin->setEnabled(!d.autoX);
        C.xminSpin->blockSignals(false);
    }
    if (C.xmaxSpin) {
        C.xmaxSpin->blockSignals(true);
        C.xmaxSpin->setValue(d.xMax);
        C.xmaxSpin->setEnabled(!d.autoX);
        C.xmaxSpin->blockSignals(false);
    }
}

namespace {
// Bound series-checkbox text width so long field names cannot drive the
// pane minimum past the inspector width; full name goes to the tool tip.
QString cb_text_elided(const QString& name, const QFont& font) {
    const QFontMetrics fm(font);
    return fm.elidedText(name, Qt::ElideRight, 160);
}
} // namespace

// Rebuild one monitor pane's dynamic series checkboxes from PlotWindow.
void PlotsPage::rebuildMonitorSeries(PlotWindow::MonitorId id) {
    auto& C = m_monControls[static_cast<int>(id)];
    if (!C.seriesLay || !m_plotWindow) return;
    C.seriesChecks.clear();
    while (QLayoutItem* item = C.seriesLay->takeAt(0)) {
        if (QWidget* w = item->widget()) w->deleteLater();
        delete item;
    }
    for (const QString& name : m_plotWindow->monitorAvailableSeries(id)) {
        auto* cb = new QCheckBox(name);
        // Elide long series names so pane minimums stay bounded; full name
        // remains in the tool tip (and in the toggled signal payload).
        const QString shown = cb_text_elided(name, cb->font());
        if (shown != name) {
            cb->setText(shown);
            cb->setToolTip(name);
        }
        cb->setChecked(m_plotWindow->isMonitorSeriesVisible(id, name));
        C.seriesChecks.insert(name, cb);
        QObject::connect(cb, &QCheckBox::toggled, this, [this, id, name](bool on) {
            if (m_plotWindow) m_plotWindow->setMonitorSeriesVisible(id, name, on);
        });
        C.seriesLay->addWidget(cb);
    }
}

} // namespace sidebar

