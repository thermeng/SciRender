#include "plots_page.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QGridLayout>
#include <QLabel>
#include <QLayout>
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

#include "render/settings/render_settings.h"
#include "ui/panel_helpers.h"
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
    auto addGridControls = [](QVBoxLayout* parentLay, const QString& tag, double initialOpacity,
                              const std::function<void(bool)>& setGrid,
                              const std::function<void(bool)>& setMinor,
                              const std::function<void(double)>& setOpacity,
                              MonitorPaneControls& out) {
        out.gridCb = new QCheckBox(QObject::tr("Grid"));
        out.gridCb->setChecked(true);
        parentLay->addWidget(out.gridCb);
        out.minorCb = new QCheckBox(QObject::tr("Minor grid"));
        out.minorCb->setChecked(true);
        parentLay->addWidget(out.minorCb);
        auto opacityRow = sb::createLightSlider(QObject::tr("Grid opacity"), initialOpacity, 0.0, 1.0, 0.01, 2,
                                                setOpacity, tag + "GridOpacityLabel");
        out.opacitySlider = opacityRow.slider;
        out.opacityLabel = opacityRow.valueLabel;
        parentLay->addWidget(opacityRow.slider->parentWidget());
        QObject::connect(out.gridCb, &QCheckBox::toggled, out.minorCb, [setGrid, minorCb = out.minorCb](bool on) {
            setGrid(on);
            minorCb->setEnabled(on);
        });
        QObject::connect(out.minorCb, &QCheckBox::toggled, out.minorCb, setMinor);
    };

    // --- viewport toggle ---
    auto* openBtn = new QPushButton(tr("Open Plots Viewport"));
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
        auto* fRow = new QHBoxLayout;
        fRow->setSpacing(6);
        auto* fLabel = new QLabel(tr("Field"));
        fLabel->setObjectName("plotFieldLabel");
        fLabel->setFixedWidth(56);
        m_histFieldCombo = new QComboBox;
        m_histFieldCombo->setMinimumWidth(56);
        m_histFieldCombo->setFixedHeight(sb::kControlHeight);
        fRow->addWidget(fLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        fRow->addWidget(m_histFieldCombo, 1);
        hl->addLayout(fRow);
        auto* pRow = new QHBoxLayout;
        pRow->setSpacing(6);
        auto* pLabel = new QLabel(tr("Node/Cell"));
        pLabel->setObjectName("plotPlacementLabel");
        pLabel->setFixedWidth(56);
        m_histPlacementCombo = new QComboBox;
        m_histPlacementCombo->addItems({tr("Vertex"), tr("Cell")});
        m_histPlacementCombo->setMinimumWidth(56);
        m_histPlacementCombo->setFixedHeight(sb::kControlHeight);
        m_histPlacementCombo->setToolTip(tr("Vertex = per-vertex (point) values, post-split, extrapolated if needed. Cell = raw per-cell values."));
        pRow->addWidget(pLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        pRow->addWidget(m_histPlacementCombo, 1);
        hl->addLayout(pRow);
        auto* bRow = new QHBoxLayout;
        bRow->setSpacing(6);
        auto* bLabel = new QLabel(tr("Bins"));
        bLabel->setObjectName("plotBinsLabel");
        bLabel->setFixedWidth(56);
        m_histBinsSpin = new QSpinBox;
        m_histBinsSpin->setRange(8, 512);
        m_histBinsSpin->setValue(64);
        m_histBinsSpin->setSingleStep(8);
        m_histBinsSpin->setMinimumWidth(56);
        bRow->addWidget(bLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        bRow->addWidget(m_histBinsSpin, 1);
        hl->addLayout(bRow);
        hl->addStretch(1);
    }

    auto* linePane = new QWidget;
    {
        auto* ll = new QVBoxLayout(linePane);
        ll->setContentsMargins(0, 0, 0, 0);
        ll->setSpacing(4);
        auto* fRow = new QHBoxLayout;
        fRow->setSpacing(6);
        auto* fLabel = new QLabel(tr("Field"));
        fLabel->setObjectName("plotLineFieldLabel");
        fLabel->setFixedWidth(56);
        m_lineFieldCombo = new QComboBox;
        m_lineFieldCombo->setMinimumWidth(56);
        m_lineFieldCombo->setFixedHeight(sb::kControlHeight);
        fRow->addWidget(fLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        fRow->addWidget(m_lineFieldCombo, 1);
        ll->addLayout(fRow);
        auto* pRow = new QHBoxLayout;
        pRow->setSpacing(6);
        auto* pLabel = new QLabel(tr("Node/Cell"));
        pLabel->setObjectName("plotLinePlacementLabel");
        pLabel->setFixedWidth(56);
        m_linePlacementCombo = new QComboBox;
        m_linePlacementCombo->addItems({tr("Vertex"), tr("Cell")});
        m_linePlacementCombo->setMinimumWidth(56);
        m_linePlacementCombo->setFixedHeight(sb::kControlHeight);
        m_linePlacementCombo->setToolTip(tr("Vertex = trilinear point, Cell = nearest cell"));
        pRow->addWidget(pLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        pRow->addWidget(m_linePlacementCombo, 1);
        ll->addLayout(pRow);
        auto* sRow = new QHBoxLayout;
        sRow->setSpacing(6);
        auto* sLabel = new QLabel(tr("Samples"));
        sLabel->setObjectName("plotSamplesLabel");
        sLabel->setFixedWidth(56);
        m_samplesSpin = new QSpinBox;
        m_samplesSpin->setRange(32, 2048);
        m_samplesSpin->setValue(256);
        m_samplesSpin->setSingleStep(32);
        m_samplesSpin->setMinimumWidth(56);
        sRow->addWidget(sLabel, 0, Qt::AlignLeft | Qt::AlignVCenter);
        sRow->addWidget(m_samplesSpin, 1);
        ll->addLayout(sRow);
        m_compareCb = new QCheckBox(tr("Compare vertex vs cell"));
        m_compareCb->setToolTip(tr("Draw the same field sampled at the other placement as a dashed curve: "
                                   "Cell = nearest cell (piecewise constant), Vertex = trilinear. Their split "
                                   "reveals interpolation/extrapolation error along the line."));
        ll->addWidget(m_compareCb);
    // Axis bounds: Auto follows the data; unchecking enables X/Y min/max.
    m_lineAutoBoundsCb = new QCheckBox(tr("Auto bounds"));
    m_lineAutoBoundsCb->setChecked(true);
    ll->addWidget(m_lineAutoBoundsCb);
    auto makeBoundSpin = [this, ll](const QString& title) {
        auto* row = new QHBoxLayout;
        row->setSpacing(6);
        auto* label = new QLabel(title);
        label->setFixedWidth(56);
        auto* spin = new QDoubleSpinBox;
        spin->setRange(-1e12, 1e12);
        spin->setDecimals(6);
        spin->setSingleStep(0.01);
        spin->setEnabled(false);
        spin->setToolTip(tr("Applies when Auto bounds is off"));
        row->addWidget(label, 0, Qt::AlignVCenter);
        row->addWidget(spin, 1);
        ll->addLayout(row);
        return spin;
    };
    m_lineXMinSpin = makeBoundSpin(tr("X min"));
    m_lineXMaxSpin = makeBoundSpin(tr("X max"));
    m_lineYMinSpin = makeBoundSpin(tr("Y min"));
    m_lineYMaxSpin = makeBoundSpin(tr("Y max"));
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
        m_pinList->setMaximumHeight(150);   // 8 pins * ~18px + frame
        m_pinList->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        m_pinList->setToolTip(tr("Check = visible on the plot. Double-click (or Edit) loads the line's P0/P1, "
                                 "field, placement and samples back into this panel — \"Pin line\" then "
                                 "overwrites that entry. Remove deletes it."));
        pg->addWidget(m_pinList);
        auto* pinManageRow = new QHBoxLayout;
        pinManageRow->setSpacing(4);
        auto* editPinBtn = new QPushButton(tr("Edit"));
        auto* removePinBtn = new QPushButton(tr("Remove"));
        editPinBtn->setToolTip(m_pinList->toolTip());
        removePinBtn->setToolTip(tr("Remove the selected pinned line"));
        for (auto* b : {editPinBtn, removePinBtn}) {
            b->setFixedHeight(sb::kControlHeight);
            b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        }
        pinManageRow->addWidget(editPinBtn, 1);
        pinManageRow->addWidget(removePinBtn, 1);
        pg->addLayout(pinManageRow);
        m_pinGroup->setVisible(false);
        ll->addWidget(m_pinGroup);
        if (m_plotWindow) {
            connect(m_plotWindow, &PlotWindow::pinnedListChanged, this, [this]() { rebuildPinList(); });
            connect(m_pinList, &QListWidget::itemChanged, this, [this](QListWidgetItem* it) {
                if (!m_plotWindow || !it) return;
                m_plotWindow->setPinnedHiddenAt(m_pinList->row(it), it->checkState() != Qt::Checked);
            });
            auto editSlot = [this]() {
                int r = m_pinList ? m_pinList->currentRow() : -1;
                if (r >= 0 && m_plotWindow) m_plotWindow->editPinnedLine(r);
            };
            connect(m_pinList, &QListWidget::itemDoubleClicked, this, [editSlot](QListWidgetItem*) { editSlot(); });
            connect(editPinBtn, &QPushButton::clicked, this, editSlot);
            connect(removePinBtn, &QPushButton::clicked, this, [this]() {
                int r = m_pinList ? m_pinList->currentRow() : -1;
                if (r >= 0 && m_plotWindow) m_plotWindow->removePinnedLine(r);
            });
        }
        // Line endpoints P0 (start) → P1 (end), one spinbox per axis.
        auto* lpHeader = new QLabel(tr("Line Points (P0 → P1)"));
        lpHeader->setObjectName("plotLinePointsHeader");
        ll->addWidget(lpHeader);
        auto makeEndpointRow = [ll](const QString& title, const QString& tip,
                                    QDoubleSpinBox** xs, QDoubleSpinBox** ys, QDoubleSpinBox** zs) {
            auto* row = new QHBoxLayout;
            row->setSpacing(2);
            auto* lbl = new QLabel(title);
            lbl->setObjectName("plotPointLabel");
            lbl->setFixedWidth(56);
            lbl->setToolTip(tip);
            lbl->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
            row->addWidget(lbl, 0, Qt::AlignLeft | Qt::AlignVCenter);
            *xs = new QDoubleSpinBox;
            *ys = new QDoubleSpinBox;
            *zs = new QDoubleSpinBox;
            for (QDoubleSpinBox* sb : {*xs, *ys, *zs}) {
                sb->setRange(-1e6, 1e6);
                sb->setDecimals(3);
                sb->setToolTip(tip);
                sb->setMinimumWidth(40);
                sb->setFixedHeight(sb::kControlHeight);
                sb->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            }
            row->addWidget(*xs, 1);
            row->addWidget(*ys, 1);
            row->addWidget(*zs, 1);
            ll->addLayout(row);
        };
        makeEndpointRow(tr("P0"), tr("Line start point (cyan marker in the 3D viewport)"),
                        &m_p0x, &m_p0y, &m_p0z);
        makeEndpointRow(tr("P1"), tr("Line end point (pink marker in the 3D viewport)"),
                        &m_p1x, &m_p1y, &m_p1z);
        m_showLineCb = new QCheckBox(tr("Show line"));
        m_showLineCb->setToolTip(tr("Draw the P0→P1 sampling line and its endpoints in the 3D viewport"));
        ll->addWidget(m_showLineCb);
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

        C.logCb = new QCheckBox(tr("Log scale"));
        C.logCb->setChecked(prefs.logScale);
        ml->addWidget(C.logCb);
        C.legendCb = new QCheckBox(tr("Legend"));
        C.legendCb->setChecked(prefs.legend);
        ml->addWidget(C.legendCb);
        addGridControls(ml, idx == 0 ? "monitor" : "report", prefs.gridOpacity,
                        [this, id](bool on) { if (m_plotWindow) m_plotWindow->setMonitorGridVisible(id, on); },
                        [this, id](bool on) { if (m_plotWindow) m_plotWindow->setMonitorMinorGridVisible(id, on); },
                        [this, id](double v) { if (m_plotWindow) m_plotWindow->setMonitorGridOpacity(id, v); },
                        C);

        auto* xRow = new QHBoxLayout;
        xRow->setSpacing(6);
        auto* xLabel = new QLabel(tr("X axis"));
        xLabel->setFixedWidth(56);
        C.xCombo = new QComboBox;
        C.xCombo->addItems({tr("Iteration"), tr("Time")});
        C.xCombo->setCurrentIndex(prefs.xAxis == 1 ? 1 : 0);
        xRow->addWidget(xLabel, 0, Qt::AlignVCenter);
        xRow->addWidget(C.xCombo, 1);
        ml->addLayout(xRow);

        auto* histRow = new QHBoxLayout;
        histRow->setSpacing(6);
        auto* histLabel = new QLabel(tr("History"));
        histLabel->setFixedWidth(56);
        C.histCombo = new QComboBox;
        C.histCombo->addItems({tr("All"), tr("Last N")});
        C.histCombo->setCurrentIndex(prefs.historyWindow > 0 ? 1 : 0);
        histRow->addWidget(histLabel, 0, Qt::AlignVCenter);
        histRow->addWidget(C.histCombo, 1);
        ml->addLayout(histRow);

        auto* nRow = new QHBoxLayout;
        nRow->setSpacing(6);
        auto* nLabel = new QLabel(tr("N"));
        nLabel->setFixedWidth(56);
        C.nSpin = new QSpinBox;
        C.nSpin->setRange(10, 100000);
        C.nSpin->setValue(prefs.historyWindow > 0 ? prefs.historyWindow : 1000);
        C.nSpin->setEnabled(prefs.historyWindow > 0);
        nRow->addWidget(nLabel, 0, Qt::AlignVCenter);
        nRow->addWidget(C.nSpin, 1);
        ml->addLayout(nRow);

        auto makeRangeSpin = [this, ml](const QString& title, double value,
                                        double lo, double hi, bool enabled) {
            auto* row = new QHBoxLayout;
            row->setSpacing(6);
            auto* label = new QLabel(title);
            label->setFixedWidth(56);
            auto* spin = new QDoubleSpinBox;
            spin->setRange(lo, hi);
            spin->setDecimals(6);
            spin->setValue(value);
            spin->setEnabled(enabled);
            row->addWidget(label, 0, Qt::AlignVCenter);
            row->addWidget(spin, 1);
            ml->addLayout(row);
            return spin;
        };
        const double yLo = idx == 0 ? 1e-30 : -1e12;   // residuals: log-friendly
        const double yHi = idx == 0 ? 1e6 : 1e12;      // reports: signed values
        C.yminSpin = makeRangeSpin(tr("Y min"), prefs.yMin, yLo, yHi, !prefs.autoY);
        C.ymaxSpin = makeRangeSpin(tr("Y max"), prefs.yMax, yLo, yHi, !prefs.autoY);

        C.autoYCb = new QCheckBox(tr("Auto Y"));
        C.autoYCb->setChecked(prefs.autoY);
        ml->addWidget(C.autoYCb);

        C.xminSpin = makeRangeSpin(tr("X min"), prefs.xMin, -1e12, 1e12, !prefs.autoX);
        C.xmaxSpin = makeRangeSpin(tr("X max"), prefs.xMax, -1e12, 1e12, !prefs.autoX);

        C.autoXCb = new QCheckBox(tr("Auto X"));
        C.autoXCb->setChecked(prefs.autoX);
        ml->addWidget(C.autoXCb);

        auto* seriesLabel = new QLabel(tr("Series"));
        seriesLabel->setObjectName(idx == 0 ? "monitorSeriesLabel" : "reportSeriesLabel");
        ml->addWidget(seriesLabel);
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

    auto connectProbeSpin = [this](QDoubleSpinBox* sb, std::function<void(double)> setter) {
        connect(sb, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, setter](double v) {
            m_lineAutoSeeded = false; // user moved the line; mesh loads keep their endpoints
            setter(v);
            if (m_plotWindow) m_plotWindow->scheduleRecompute();
        });
    };
    connectProbeSpin(m_p0x, [this](double v) { S()->setLineP0x(v); });
    connectProbeSpin(m_p0y, [this](double v) { S()->setLineP0y(v); });
    connectProbeSpin(m_p0z, [this](double v) { S()->setLineP0z(v); });
    connectProbeSpin(m_p1x, [this](double v) { S()->setLineP1x(v); });
    connectProbeSpin(m_p1y, [this](double v) { S()->setLineP1y(v); });
    connectProbeSpin(m_p1z, [this](double v) { S()->setLineP1z(v); });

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
    combo->setToolTip(avail.hasCell ? tr("Raw cell data available") : tr("No raw cell data for this field — Vertex only"));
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
            // mark the entry loaded into the panel for in-place editing
            QString text = (int(i) == editing) ? tr("* ") + infos[i].label : infos[i].label;
            auto item = new QListWidgetItem(text, m_pinList);
            item->setFlags(Qt::ItemIsEnabled | Qt::ItemIsUserCheckable);
            item->setCheckState(infos[i].hidden ? Qt::Unchecked : Qt::Checked);
            item->setToolTip(infos[i].tip);
            item->setData(Qt::UserRole, int(i));
        }
    }
    m_pinList->blockSignals(false);
    m_pinGroup->setVisible(m_pinList->count() > 0);
}

// Mirror RenderSettings back into the page (P0/P1 can be edited elsewhere,
// e.g. viewport overlays; wheel/arrow step = 1/10th of the bbox length).
void PlotsPage::syncFromSettings() {
    auto* s = S();
    if (!s) return;
    {
        double lenX = s->getWorldMaxX() - s->getWorldMinX();
        double lenY = s->getWorldMaxY() - s->getWorldMinY();
        double lenZ = s->getWorldMaxZ() - s->getWorldMinZ();
        double sx = lenX > 1e-12 ? lenX / 10.0 : 0.1;
        double sy = lenY > 1e-12 ? lenY / 10.0 : 0.1;
        double sz = lenZ > 1e-12 ? lenZ / 10.0 : 0.1;
        if (m_p0x) m_p0x->setSingleStep(sx); if (m_p1x) m_p1x->setSingleStep(sx);
        if (m_p0y) m_p0y->setSingleStep(sy); if (m_p1y) m_p1y->setSingleStep(sy);
        if (m_p0z) m_p0z->setSingleStep(sz); if (m_p1z) m_p1z->setSingleStep(sz);
    }
    auto syncSpin = [this](QDoubleSpinBox* sb, double v) {
        if (!sb) return;
        if (std::abs(sb->value() - v) < 1e-9) return;
        sb->blockSignals(true); sb->setValue(v); sb->blockSignals(false);
    };
    syncSpin(m_p0x, s->getLineP0x());
    syncSpin(m_p0y, s->getLineP0y());
    syncSpin(m_p0z, s->getLineP0z());
    syncSpin(m_p1x, s->getLineP1x());
    syncSpin(m_p1y, s->getLineP1y());
    syncSpin(m_p1z, s->getLineP1z());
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
        cb->setChecked(m_plotWindow->isMonitorSeriesVisible(id, name));
        C.seriesChecks.insert(name, cb);
        QObject::connect(cb, &QCheckBox::toggled, this, [this, id, name](bool on) {
            if (m_plotWindow) m_plotWindow->setMonitorSeriesVisible(id, name, on);
        });
        C.seriesLay->addWidget(cb);
    }
}

} // namespace sidebar
