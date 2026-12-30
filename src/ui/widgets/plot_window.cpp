#include "plot_window.h"
#include "monitor_plot_widget.h"
#include "ui/render_settings.h"
#include "core/FieldStore.h"
#include "core/field_sampler.h"
#include "core/post_fields.h"
#include "render/foundation/renderer.h"
#include "render/passes/PlotKernel.h"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QButtonGroup>
#include <QComboBox>
#include <QMenu>
#include <QPushButton>
#include <QStackedWidget>
#include <QFileDialog>
#include <QMessageBox>
#include <QPixmap>
#include <QToolButton>
#include <QOpenGLContext>
#include <QShortcut>
#include <QClipboard>
#include <QApplication>
#include <QPainter>
#include <QSvgGenerator>
#include <glm/glm.hpp>
#include <limits>
#include <cmath>
#include <algorithm>

PlotPlacementAvail plotPlacementAvailability(RenderSettings* settings, const QString& field) {
    PlotPlacementAvail avail;
    if (!settings) return avail;
    Renderer* renderer = settings->backend();
    if (!renderer) return avail;
    auto* rm = renderer->lastUploadedMeshForPlot();
    if (!rm) return avail;
    if (field.isEmpty()) return avail;
    std::string fname = field.toStdString();
    const postfields::ComputedSnapshot* snap = settings ? settings->snapshot().computed.get() : nullptr;
    FieldStore::Context ctx(*rm, snap);
    avail.hasPoint = ctx.scalar(fname, FieldStore::Placement::Vertex).data != nullptr;
    avail.hasCell = ctx.scalarForVolume({fname, FieldStore::Placement::CellCenter}).data != nullptr
                 || ctx.scalar(fname, FieldStore::Placement::CellCenter).data != nullptr;
    // snapshot scalars are point-only v1
    if (!avail.hasPoint && snap && snap->scalars.find(fname) != snap->scalars.end()) avail.hasPoint = true;
    return avail;
}

PlotWindow::PlotWindow(RenderSettings* settings, QWidget* parent)
    : QWidget(parent), m_settings(settings) {
    // When parent is nullptr → floating tool window (old behaviour for detached use).
    // When embedded in MainWindow's splitter, parent is the splitter pane → keep as plain widget.
    if (!parent) {
        setWindowTitle(tr("Histogram — GPU Kernel"));
        setWindowFlags(Qt::Window);
        resize(720, 480);
        setAttribute(Qt::WA_DeleteOnClose, false);
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(4, 4, 4, 4);
    root->setSpacing(4);

    // --- Histogram canvas page ---
    auto* histPage = new QWidget;
    auto* histLay = new QVBoxLayout(histPage);
    histLay->setContentsMargins(0,0,0,0);
    histLay->setSpacing(4);
    m_plot = new PlotWidget(histPage);
    histLay->addWidget(m_plot, 1);


    // --- Line plot canvas page ---
    auto* linePage = new QWidget;
    auto* lineLay = new QVBoxLayout(linePage);
    lineLay->setContentsMargins(0,0,0,0);
    lineLay->setSpacing(4);
    m_linePlot = new LinePlotWidget(linePage);
    lineLay->addWidget(m_linePlot,1);


    // --- Monitor canvases: residuals and reports are two instances of the
    // same panel, each with its own data, controls and export. ---
    m_monitors[0] = new MonitorPanel(tr("Residuals"), this);
    m_monitors[1] = new MonitorPanel(tr("Reports"), this);
    for (int i = 0; i < 2; ++i) {
        const MonitorId id = static_cast<MonitorId>(i);
        connect(m_monitors[i], &MonitorPanel::seriesChanged, this,
                [this, id]() { emit monitorSeriesChanged(id); });
        connect(m_monitors[i]->plot(), &MonitorPlotWidget::legendMoved, this, [this, id]() {
            if (!m_settings) return;
            const QPointF pos = monitorPanel(id)->plot()->legend().position();
            updateMonitorDisplay(id, [pos](RenderSettings::PlotMonitorDisplay& d) {
                d.legendX = pos.x(); d.legendY = pos.y();
            });
        });
        connect(m_monitors[i], &MonitorPanel::seriesVisibilityChanged, this,
                [this, id](const QString& name, bool visible) {
                    emit monitorSeriesVisibilityChanged(id, name, visible);
                });
        // Persisted display prefs (Reports' log-off default lives in settings).
        applyMonitorDisplay(id);
    }

    m_stack = new QStackedWidget(this);
    m_stack->addWidget(histPage);
    m_stack->addWidget(linePage);
    m_stack->addWidget(m_monitors[0]->page());
    m_stack->addWidget(m_monitors[1]->page());
    // --- canvas toolbar: mode tabs and compact controls all on one row ---
    {
        auto* toolbar = new QWidget(this);
        auto* tb = new QHBoxLayout(toolbar);
        tb->setContentsMargins(0, 0, 0, 0);
        tb->setSpacing(4);
        // Segmented control: exclusive toggle buttons, one per plot mode.
        auto* modeBar = new QWidget(toolbar);
        auto* modeLay = new QHBoxLayout(modeBar);
        modeLay->setContentsMargins(0, 0, 0, 0);
        modeLay->setSpacing(0);
        // Fusion's native checkable-button state supplies the highlight colour;
        // a palette()-based stylesheet can cache a stale colour across themes.
        m_modeGroup = new QButtonGroup(this);
        m_modeGroup->setExclusive(true);
        const QStringList modeNames = {tr("Histogram"), tr("Line"), tr("Residual"), tr("Reports")};
        const QStringList modeTips = {tr("Histogram"), tr("Line Plot"), tr("Residuals"), tr("Reports")};
        for (int i = 0; i < modeNames.size(); ++i) {
            auto* btn = new QToolButton(modeBar);
            btn->setText(modeNames[i]);
            btn->setToolTip(modeTips[i]);
            btn->setCheckable(true);
            btn->setFixedHeight(24);
            m_modeGroup->addButton(btn, i);
            modeLay->addWidget(btn);
        }
        connect(m_modeGroup, &QButtonGroup::idClicked, this,
                [this](int i) { if (i >= 0) requestMode(i); });
        tb->addWidget(modeBar);
        tb->addSpacing(6);
        auto compactTool = [](QToolButton* b) {
            b->setToolButtonStyle(Qt::ToolButtonTextOnly);
            b->setFixedHeight(24);
        };
        m_resetBtn = new QPushButton(tr("Reset"), toolbar);
        m_resetBtn->setFixedHeight(24);
        m_resetBtn->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        m_resetBtn->setMinimumWidth(0);
        m_resetBtn->setMaximumWidth(
            m_resetBtn->fontMetrics().horizontalAdvance(m_resetBtn->text()) + 16);
        m_resetBtn->setToolTip(tr("Reset zoom/pan (double-click canvas does the same)"));
        connect(m_resetBtn, &QPushButton::clicked, this, [this]() {
            if (m_mode >= 2) {
                if (MonitorPanel* panel = monitorPanel(static_cast<MonitorId>(m_mode - 2)))
                    panel->plot()->resetView();
            } else if (m_mode == 1 && m_linePlot) {
                m_linePlot->resetView();
            } else if (m_mode == 0 && m_plot) {
                m_plot->resetView();
            }
        });
        tb->addWidget(m_resetBtn);
        m_logBtn = new QToolButton(toolbar);
        m_logBtn->setText(tr("Log Y"));
        m_logBtn->setCheckable(true);
        compactTool(m_logBtn);
        m_logBtn->setToolTip(tr("Logarithmic Y scale (only when all visible values are positive)"));
        connect(m_logBtn, &QToolButton::toggled, this, [this](bool on) {
            if (m_mode >= 2) setMonitorLogScale(static_cast<MonitorId>(m_mode - 2), on);
            else if (m_mode == 1 && m_linePlot) m_linePlot->setLogY(on);
        });
        tb->addWidget(m_logBtn);
        m_legendBtn = new QToolButton(toolbar);
        m_legendBtn->setText(tr("Legend"));
        m_legendBtn->setCheckable(true);
        compactTool(m_legendBtn);
        connect(m_legendBtn, &QToolButton::toggled, this, [this](bool on) {
            if (m_mode >= 2) setMonitorLegendVisible(static_cast<MonitorId>(m_mode - 2), on);
            else if (m_mode == 1 && m_linePlot) m_linePlot->setLegendVisible(on);
        });
        tb->addWidget(m_legendBtn);
        m_gridBtn = new QToolButton(toolbar);
        m_gridBtn->setText(tr("Grid"));
        m_gridBtn->setCheckable(true);
        compactTool(m_gridBtn);
        connect(m_gridBtn, &QToolButton::toggled, this, [this](bool on) {
            if (m_mode >= 2) setMonitorGridVisible(static_cast<MonitorId>(m_mode - 2), on);
            else if (m_mode == 1 && m_linePlot) m_linePlot->setGridVisible(on);
            else if (m_mode == 0 && m_plot) m_plot->setGridVisible(on);
        });
        tb->addWidget(m_gridBtn);
        m_xAxisCombo = new QComboBox(toolbar);
        m_xAxisCombo->setFixedHeight(24);
        m_xAxisCombo->addItems({tr("Iteration"), tr("Time")});
        m_xAxisCombo->setToolTip(tr("Monitor X axis"));
        connect(m_xAxisCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int idx) {
            if (m_mode >= 2) setMonitorXAxis(static_cast<MonitorId>(m_mode - 2), idx);
        });
        tb->addWidget(m_xAxisCombo);
        tb->addStretch(1);
        auto* exportBtn = new QToolButton(toolbar);
        exportBtn->setText(tr("Export"));
        compactTool(exportBtn);
        exportBtn->setPopupMode(QToolButton::MenuButtonPopup);
        auto* exportMenu = new QMenu(exportBtn);
        exportMenu->addAction(tr("CSV\u2026"), this, [this]() { exportCsv(); });
        exportMenu->addAction(tr("PNG\u2026"), this, [this]() { exportPng(); });
        exportMenu->addAction(tr("SVG\u2026"), this, [this]() { exportSvg(); });
        exportMenu->addAction(tr("Copy canvas"), this, [this]() { copyActiveCanvas(); });
        exportBtn->setMenu(exportMenu);
        tb->addWidget(exportBtn);
        root->addWidget(toolbar);
    }

    root->addWidget(m_stack, 1);

    m_recomputeTimer = new QTimer(this);
    m_recomputeTimer->setSingleShot(true);
    m_recomputeTimer->setInterval(160);
    connect(m_recomputeTimer, &QTimer::timeout, this, &PlotWindow::refreshData);

    connect(m_linePlot, &LinePlotWidget::pinnedVisibilityToggled, this, &PlotWindow::togglePinnedLine);
    connect(m_linePlot, &LinePlotWidget::pinnedRemoveRequested, this, &PlotWindow::removePinnedLine);

    if (m_settings) {
        connect(m_settings, &RenderSettings::plotSettingsChanged, this, &PlotWindow::onPlotParamsChanged);
        connect(m_settings, &RenderSettings::plotDisplayChanged, this, [this]() {
            applyMonitorDisplay(MonitorId::Residuals);
            applyMonitorDisplay(MonitorId::Reports);
            refreshToolbar();
        });
        connect(m_settings, &RenderSettings::meshDataUpdated, this, &PlotWindow::onSettingsMeshDataUpdated);
        connect(m_settings, &RenderSettings::meshLoadStateChanged, this, &PlotWindow::onSettingsMeshDataUpdated);
    }

    setMode(m_settings ? m_settings->getPlotMode() : 0);

    // Keyboard: 1-4 switch canvases while the plot window has focus (the
    // canvases take ClickFocus, so this never steals digits from text fields).
    // Esc / arrows are handled by MonitorPlotWidget itself.
    if (m_plot) m_plot->setFocusPolicy(Qt::ClickFocus);
    if (m_linePlot) m_linePlot->setFocusPolicy(Qt::ClickFocus);
    for (int i = 0; i < 4; ++i) {
        auto* sc = new QShortcut(QKeySequence(Qt::Key_1 + i), this);
        sc->setContext(Qt::WidgetWithChildrenShortcut);
        connect(sc, &QShortcut::activated, this, [this, i]() { requestMode(i); });
    }
}

void PlotWindow::exportMonitorCsv() {
    const auto& series = m_monitors[0]->series();
    if (series.empty()) { QMessageBox::information(this, tr("Export CSV"), tr("No monitor data to export.")); return; }
    QString path = QFileDialog::getSaveFileName(this, tr("Export Monitor CSV"), QString(), tr("CSV (*.csv)"));
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) { QMessageBox::warning(this, tr("Export CSV"), tr("Cannot open file.")); return; }
    QTextStream out(&f);
    QStringList cols;
    cols << "iteration";
    for (const auto& s : series) cols << s.name;
    out << cols.join(",") << "\n";
    const size_t n = series.front().xs.size();
    for (size_t i = 0; i < n; ++i) {
        QStringList row;
        row << QString::number(series.front().xs[i], 'g', 10);
        for (const auto& s : series) {
            if (i < s.ys.size()) row << QString::number(s.ys[i], 'g', 10);
            else row << "";
        }
        out << row.join(",") << "\n";
    }
    f.close();
}

void PlotWindow::exportMonitorPng() {
    if (!m_monitors[0]) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export Monitor PNG"), QString(), tr("PNG (*.png)"));
    if (path.isEmpty()) return;
    QPixmap pm = m_monitors[0]->plot()->grab();
    if (!pm.save(path)) QMessageBox::warning(this, tr("Export PNG"), tr("Cannot save file."));
}

void PlotWindow::exportReportCsv() {
    const auto& series = m_monitors[1]->series();
    if (series.empty()) { QMessageBox::information(this, tr("Export CSV"), tr("No report data to export.")); return; }
    QString path = QFileDialog::getSaveFileName(this, tr("Export Report CSV"), QString(), tr("CSV (*.csv)"));
    if (path.isEmpty()) return;
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) { QMessageBox::warning(this, tr("Export CSV"), tr("Cannot open file.")); return; }
    QTextStream out(&f);
    // Long format: report series are sparse (non-finite values are skipped),
    // so they do not share a common x row like the residual series do.
    out << "iteration,series,value\n";
    for (const auto& s : series) {
        const QString name = QString(s.name).replace(',', ';');
        for (size_t i = 0; i < s.xs.size() && i < s.ys.size(); ++i)
            out << QString::number(s.xs[i], 'g', 10) << "," << name << ","
                << QString::number(s.ys[i], 'g', 10) << "\n";
    }
    f.close();
}

void PlotWindow::exportReportPng() {
    if (!m_monitors[1]) return;
    QString path = QFileDialog::getSaveFileName(this, tr("Export Report PNG"), QString(), tr("PNG (*.png)"));
    if (path.isEmpty()) return;
    QPixmap pm = m_monitors[1]->plot()->grab();
    if (!pm.save(path)) QMessageBox::warning(this, tr("Export PNG"), tr("Cannot save file."));
}

void PlotWindow::onPlotParamsChanged() { scheduleRecompute(); refreshToolbar(); }

void PlotWindow::requestMode(int mode) {
    setMode(mode);
    if (m_settings) m_settings->setPlotMode(mode);
}

QWidget* PlotWindow::activeCanvas() const {
    switch (m_mode) {
    case 0: return m_plot;
    case 1: return m_linePlot;
    case 2: return m_monitors[0] ? m_monitors[0]->plot() : nullptr;
    case 3: return m_monitors[1] ? m_monitors[1]->plot() : nullptr;
    default: break;
    }
    return nullptr;
}

void PlotWindow::copyActiveCanvas() {
    QWidget* canvas = activeCanvas();
    if (!canvas) return;
    QApplication::clipboard()->setPixmap(canvas->grab());
}

void PlotWindow::exportSvg() {
    QWidget* canvas = activeCanvas();
    if (!canvas) return;
    const QString path = QFileDialog::getSaveFileName(this, tr("Export SVG"), QString(), tr("SVG (*.svg)"));
    if (path.isEmpty()) return;
    QSvgGenerator gen;
    gen.setFileName(path);
    gen.setSize(canvas->size());
    gen.setViewBox(QRect(QPoint(0, 0), canvas->size()));
    gen.setTitle(tr("SciRender plot"));
    gen.setDescription(tr("Exported from SciRender"));
    QPainter painter;
    if (!painter.begin(&gen)) {
        QMessageBox::warning(this, tr("Export SVG"), tr("Cannot save file."));
        return;
    }
    canvas->render(&painter);
    painter.end();
}

void PlotWindow::setMode(int mode) {
    int m = (mode >= 0 && mode <= 3) ? mode : 0;
    if (m_mode == m && m_stack && m_stack->currentIndex() == m) return;
    m_mode = m;
    if (m_stack) m_stack->setCurrentIndex(m);
    if (m_monitors[0]) m_monitors[0]->setActive(m == 2);
    if (m_monitors[1]) m_monitors[1]->setActive(m == 3);
    refreshToolbar();
}

void PlotWindow::clearResiduals() {
    if (m_monitors[0]) m_monitors[0]->clear();
}

void PlotWindow::clearReports() {
    if (m_monitors[1]) m_monitors[1]->clear();
}

void PlotWindow::appendResidual(int iteration, double time, int dim, double continuity,
                               double momU, double momV, double momW,
                               double k, double omega, double maxYPlus, bool hasTurb,
                               double energyResid, bool hasEnergy) {
    if (!m_monitors[0]) return;
    const float x = static_cast<float>(iteration);
    auto append = [this, x, time](const QString& name, float y) {
        m_monitors[0]->append(name, x, time, y);
    };
    append(tr("Continuity"), static_cast<float>(continuity));
    append(tr("Momentum X"), static_cast<float>(momU));
    append(tr("Momentum Y"), static_cast<float>(momV));
    if (dim >= 3) append(tr("Momentum Z"), static_cast<float>(momW));
    if (hasTurb) {
        append(tr("k"), static_cast<float>(k));
        append(tr("omega"), static_cast<float>(omega));
        append(tr("y+"), static_cast<float>(maxYPlus));
    }
    if (hasEnergy) {
        append(tr("Energy"), static_cast<float>(energyResid));
    }
}

void PlotWindow::appendReportPoint(const QString& name, float x, double time, float y) {
    if (m_monitors[1]) m_monitors[1]->append(name, x, time, y);
}

void PlotWindow::removeReportSeries(const QString& name) {
    if (m_monitors[1]) m_monitors[1]->removeSeries(name);
}

MonitorPanel* PlotWindow::monitorPanel(MonitorId id) const {
    const int i = static_cast<int>(id);
    return (i >= 0 && i < 2) ? m_monitors[i] : nullptr;
}

void PlotWindow::applyMonitorDisplay(MonitorId id) {
    MonitorPanel* panel = monitorPanel(id);
    if (!panel || !m_settings) return;
    const auto d = m_settings->getMonitorDisplay(static_cast<int>(id));
    panel->setLogScale(d.logScale);
    panel->setLegendVisible(d.legend);
    panel->setGridVisible(d.grid);
    panel->setMinorGridVisible(d.minorGrid);
    panel->setGridOpacity(static_cast<float>(d.gridOpacity));
    panel->setHistoryWindow(d.historyWindow);
    panel->setYRange(d.autoY, d.yMin, d.yMax);
    panel->setXRange(d.autoX, d.xMin, d.xMax);
    panel->setXAxis(d.xAxis == 1 ? MonitorPanel::XAxis::Time
                                 : MonitorPanel::XAxis::Iteration);
    panel->plot()->legend().setPosition(QPointF(d.legendX, d.legendY));
}

void PlotWindow::updateMonitorDisplay(
        MonitorId id, const std::function<void(RenderSettings::PlotMonitorDisplay&)>& fn) {
    if (m_settings) {
        auto d = m_settings->getMonitorDisplay(static_cast<int>(id));
        fn(d);
        m_settings->setMonitorDisplay(static_cast<int>(id), d);
    }
    applyMonitorDisplay(id);
}

void PlotWindow::setMonitorLogScale(MonitorId id, bool on) {
    updateMonitorDisplay(id, [on](RenderSettings::PlotMonitorDisplay& d) { d.logScale = on; });
}

void PlotWindow::setMonitorLegendVisible(MonitorId id, bool on) {
    updateMonitorDisplay(id, [on](RenderSettings::PlotMonitorDisplay& d) { d.legend = on; });
}

void PlotWindow::setMonitorGridVisible(MonitorId id, bool on) {
    updateMonitorDisplay(id, [on](RenderSettings::PlotMonitorDisplay& d) { d.grid = on; });
}

void PlotWindow::setMonitorMinorGridVisible(MonitorId id, bool on) {
    updateMonitorDisplay(id, [on](RenderSettings::PlotMonitorDisplay& d) { d.minorGrid = on; });
}

void PlotWindow::setMonitorGridOpacity(MonitorId id, double opacity) {
    updateMonitorDisplay(id, [opacity](RenderSettings::PlotMonitorDisplay& d) { d.gridOpacity = opacity; });
}

void PlotWindow::setMonitorHistoryWindow(MonitorId id, int n) {
    updateMonitorDisplay(id, [n](RenderSettings::PlotMonitorDisplay& d) { d.historyWindow = n; });
}

void PlotWindow::setMonitorYRange(MonitorId id, bool autoRange, float ymin, float ymax) {
    updateMonitorDisplay(id, [autoRange, ymin, ymax](RenderSettings::PlotMonitorDisplay& d) {
        d.autoY = autoRange; d.yMin = ymin; d.yMax = ymax;
    });
}

void PlotWindow::setMonitorXRange(MonitorId id, bool autoRange, float xmin, float xmax) {
    updateMonitorDisplay(id, [autoRange, xmin, xmax](RenderSettings::PlotMonitorDisplay& d) {
        d.autoX = autoRange; d.xMin = xmin; d.xMax = xmax;
    });
}

void PlotWindow::setLineXRange(bool autoRange, float xmin, float xmax) {
    if (m_linePlot) m_linePlot->setManualXRange(autoRange, xmin, xmax);
}

void PlotWindow::setLineYRange(bool autoRange, float ymin, float ymax) {
    if (m_linePlot) m_linePlot->setManualYRange(autoRange, ymin, ymax);
}

std::pair<double, double> PlotWindow::lineXDataRange() const {
    if (m_lineDists.size() >= 2) return {m_lineDists.front(), m_lineDists.back()};
    return {0.0, 1.0};
}

std::pair<double, double> PlotWindow::lineYDataRange() const {
    return {m_lineMin, m_lineMax};
}

void PlotWindow::setMonitorSeriesVisible(MonitorId id, const QString& name, bool on) {
    if (MonitorPanel* panel = monitorPanel(id)) panel->setSeriesVisible(name, on);
}

void PlotWindow::setMonitorXAxis(MonitorId id, int axis) {
    updateMonitorDisplay(id, [axis](RenderSettings::PlotMonitorDisplay& d) { d.xAxis = (axis == 1) ? 1 : 0; });
}

bool PlotWindow::isMonitorSeriesVisible(MonitorId id, const QString& name) const {
    const MonitorPanel* panel = monitorPanel(id);
    return panel && panel->isSeriesVisible(name);
}

QStringList PlotWindow::monitorAvailableSeries(MonitorId id) const {
    const MonitorPanel* panel = monitorPanel(id);
    return panel ? panel->availableSeries() : QStringList();
}

void PlotWindow::refreshToolbar() {
    if (!m_modeGroup) return;
    if (auto* active = m_modeGroup->button(m_mode)) {
        active->blockSignals(true);
        active->setChecked(true);
        active->blockSignals(false);
    }
    const bool isMon = (m_mode >= 2);
    const bool isLine = (m_mode == 1);
    const bool isHist = (m_mode == 0);
    // Contextual controls: hide what the active canvas does not support.
    if (m_resetBtn) m_resetBtn->setVisible(true);
    if (m_logBtn) m_logBtn->setVisible(isMon || isLine);
    if (m_legendBtn) m_legendBtn->setVisible(isMon || isLine);
    if (m_gridBtn) m_gridBtn->setVisible(true);
    if (m_xAxisCombo) m_xAxisCombo->setVisible(isMon);
    auto syncBtn = [](QToolButton* btn, bool v) {
        if (!btn) return;
        btn->blockSignals(true); btn->setChecked(v); btn->blockSignals(false);
    };
    if (isLine && m_linePlot) {
        syncBtn(m_logBtn, m_linePlot->logY());
        syncBtn(m_legendBtn, m_linePlot->legendVisible());
        syncBtn(m_gridBtn, m_linePlot->gridVisible());
        return;
    }
    if (isHist && m_plot) {
        syncBtn(m_gridBtn, m_plot->gridVisible());
        return;
    }
    if (!isMon || !m_settings) return;
    const auto d = m_settings->getMonitorDisplay(m_mode - 2);
    syncBtn(m_logBtn, d.logScale);
    syncBtn(m_legendBtn, d.legend);
    syncBtn(m_gridBtn, d.grid);
    if (m_xAxisCombo) {
        m_xAxisCombo->blockSignals(true);
        m_xAxisCombo->setCurrentIndex(d.xAxis == 1 ? 1 : 0);
        m_xAxisCombo->blockSignals(false);
    }
}

void PlotWindow::onSettingsMeshDataUpdated() {
    // Field list may have changed wholesale: clear stale canvases when the
    // mesh provides no scalars at all, else refresh immediately.
    if (m_settings && m_settings->getAvailableScalars().isEmpty()) {
        m_plot->clear();
        m_linePlot->clear();
        return;
    }
    refreshData();
}

void PlotWindow::scheduleRecompute() { m_recomputeTimer->start(); }

void PlotWindow::refreshData() {
    // tick labels follow the user's Probe "Format" setting (Integer/Float/Exponent)
    const int tickFmt = m_settings ? m_settings->getProbeFormat() : 1;
    m_plot->setTickFormat(tickFmt);
    m_linePlot->setTickFormat(tickFmt);
    recomputeHistogram();
    recomputeLine();
}





void PlotWindow::recomputeHistogram() {
    if (!m_settings) return;
    QString field = m_settings->getHistField();
    if (field.isEmpty()) return;

    Renderer* renderer = m_settings->backend();
    if (!renderer) return;

    auto* rm = renderer->lastUploadedMeshForPlot();
    if (!rm) {
        return;
    }

    std::string fname = field.toStdString();
    bool useCell = m_settings->getHistPlacement() == 1;
    float dataMin = 0, dataMax = 1;
    const std::vector<float>* src = nullptr;
    std::vector<float> dedupedScalars; // per-source-point averaged vertex scalars

    if (useCell && rm->attributes) {
        auto it = rm->attributes->cellScalars.find(fname);
        if (it != rm->attributes->cellScalars.end() && !it->second.empty()) {
            src = &it->second;
            auto rit = rm->attributes->cellScalarRanges.find(fname);
            if (rit != rm->attributes->cellScalarRanges.end()) {
                dataMin = rit->second.first;
                dataMax = rit->second.second;
            } else {
                float mn = std::numeric_limits<float>::max();
                float mx = std::numeric_limits<float>::lowest();
                for (float v : *src) { if (!std::isfinite(v)) continue; mn = std::min(mn, v); mx = std::max(mx, v); }
                if (mn > mx) { mn = 0; mx = 1; }
                if (std::abs(mx - mn) < 1e-6f) mx = mn + 1.0f;
                dataMin = mn; dataMax = mx;
            }
        } else {
            // No raw cell data for this field — fallback to vertex (extrapolated) path
            useCell = false;
        }
    }
    if (!useCell) {
        const postfields::ComputedSnapshot* snap = m_settings ? m_settings->snapshot().computed.get() : nullptr;
        // Snapshot shadows mesh fields.
        if (snap) {
            auto it = snap->scalars.find(fname);
            if (it != snap->scalars.end() && it->second && !it->second->empty()) {
                src = it->second.get();
                auto rit = snap->scalarRanges.find(fname);
                if (rit != snap->scalarRanges.end()) { dataMin = rit->second.first; dataMax = rit->second.second; }
                else {
                    auto r = FieldStore::computeRange(*src);
                    dataMin = r.min; dataMax = r.max;
                }
            }
        }
        if (!src) {
            int placement = 0;
            auto p = FieldStore::Placement::Vertex;
            src = FieldStore::scalarData(*rm, fname, dataMin, dataMax, p, snap);
        }
        if (!src || src->empty()) {
            return;
        }
        // Dedup scalars for vertex placement using vertexSourceIndex.
        // Per-source-point counting: vertex duplicates at sharp edges are deduped
        // so histogram n == sourcePointCount. Without dedup, n == post-split vertex count.
        if (rm && !rm->vertexSourceIndex.empty() && rm->vertexSourceIndex.size() == src->size()) {
            const auto& lut = rm->vertexSourceIndex;
            size_t sourcePointCount = rm->sourcePointCount > 0 ? static_cast<size_t>(rm->sourcePointCount) : 0;
            if (sourcePointCount == 0) {
                size_t mxIdx = 0;
                for (uint32_t v : lut) mxIdx = std::max<size_t>(mxIdx, v);
                sourcePointCount = mxIdx + 1;
            }
            sourcePointCount = std::max<size_t>(1, sourcePointCount);
            dedupedScalars.assign(sourcePointCount, 0.0f);
            std::vector<size_t> sourceCounts(sourcePointCount, 0);
            std::vector<double> sum(sourcePointCount, 0.0);
            for (size_t v = 0; v < lut.size() && v < src->size(); ++v) {
                int s = static_cast<int>(lut[v]);
                if (s >= 0 && static_cast<size_t>(s) < sourcePointCount) {
                    sum[s] += (*src)[v];
                    sourceCounts[s]++;
                }
            }
            for (size_t s = 0; s < sourcePointCount; ++s) {
                if (sourceCounts[s] > 0) dedupedScalars[s] = static_cast<float>(sum[s] / sourceCounts[s]);
                else if (s < src->size()) dedupedScalars[s] = (*src)[s];
            }
            src = &dedupedScalars;
        }
    }

    // Title includes placement for clarity
    QString titleField = useCell ? QString("%1 (Cell)").arg(field) : QString("%1 (Vertex)").arg(field);

    int bins = m_settings->getHistBins();
    bool dispatched = false;
    if (QOpenGLContext::currentContext()) {
        renderer->plotKernel().requestHistogram(*src, bins, dataMin, dataMax);
        dispatched = renderer->plotKernel().tryDispatch();
    } else {
        renderer->plotKernel().requestHistogramCpu(*src, bins, dataMin, dataMax);
        dispatched = true;
    }
    if (dispatched) {
        auto resultBins = renderer->plotKernel().bins();
        float rMin = renderer->plotKernel().dataMin();
        float rMax = renderer->plotKernel().dataMax();
        size_t nVals = renderer->plotKernel().numValues();
        m_plot->setHistogram(resultBins, rMin, rMax, titleField, nVals);
        QString err = QString::fromStdString(renderer->plotKernel().lastError());
        QString placementTag = useCell ? tr("Cell") : tr("Vertex");
        if (!err.isEmpty()) {
            qWarning() << err;
        }
    }
}

void PlotWindow::exportCsv() {
    if (m_mode == 1) exportLineCsv();
    else if (m_mode == 2) exportMonitorCsv();
    else if (m_mode == 3) exportReportCsv();
    else exportHistogramCsv();
}

void PlotWindow::exportPng() {
    if (m_mode == 1) exportLinePng();
    else if (m_mode == 2) exportMonitorPng();
    else if (m_mode == 3) exportReportPng();
    else exportHistogramPng();
}

void PlotWindow::exportHistogramCsv() {
    Renderer* r = m_settings ? m_settings->backend() : nullptr;
    if (!r || !r->plotKernel().hasResult()) { QMessageBox::information(this, tr("Export CSV"), tr("No histogram to export.")); return; }
    QString path = QFileDialog::getSaveFileName(this, tr("Export Histogram CSV"), QString(), tr("CSV (*.csv)"));
    if (path.isEmpty()) return;
    auto bins = r->plotKernel().bins();
    float mn = r->plotKernel().dataMin();
    float mx = r->plotKernel().dataMax();
    QFile f(path);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) { QMessageBox::warning(this, tr("Export CSV"), tr("Cannot open file.")); return; }
    QTextStream s(&f);
    s << "bin,bin_lo,bin_hi,count\n";
    for (int i = 0; i < (int)bins.size(); ++i) {
        float lo = mn + (mx - mn) * (i / float(bins.size()));
        float hi = mn + (mx - mn) * ((i + 1) / float(bins.size()));
        s << i << "," << lo << "," << hi << "," << bins[i] << "\n";
    }
}

void PlotWindow::exportHistogramPng() {
    QPixmap pm = m_plot->grab();
    QString path = QFileDialog::getSaveFileName(this, tr("Export Plot PNG"), QString(), tr("PNG (*.png)"));
    if (path.isEmpty()) return;
    if (!pm.save(path, "PNG")) QMessageBox::warning(this, tr("Export PNG"), tr("Failed to save PNG."));
}

void PlotWindow::exportLineCsv() {
    if(m_lineDists.empty()){ QMessageBox::information(this,tr("Export CSV"),tr("No line data.")); return; }
    QString path=QFileDialog::getSaveFileName(this,tr("Export Line CSV"),QString(),tr("CSV (*.csv)"));
    if(path.isEmpty()) return;
    QFile f(path); if(!f.open(QIODevice::WriteOnly|QIODevice::Text)){ QMessageBox::warning(this,tr("Export CSV"),tr("Cannot open file.")); return; }
    QTextStream s(&f);
    // Long format: one row per (line, sample). Line id column distinguishes the
    // active curve, its compare placement, and any pinned lines.
    s << "line,distance,value\n";
    auto writeRow = [&](const QString& id, float d, float v) {
        s << QString(id).replace(',', ';') << "," << d << "," << v << "\n";
    };
    QString activeLabel = tr("active[%1]").arg(m_linePlacement ? "cell" : "vertex");
    for (size_t i = 0; i < m_lineDists.size() && i < m_lineVals.size(); ++i) {
        writeRow(activeLabel, m_lineDists[i], m_lineVals[i]);
        if (!m_lineVals2.empty() && i < m_lineVals2.size())
            writeRow(tr("active~%1").arg(m_lineLabel2.isEmpty()?"cmp":m_lineLabel2), m_lineDists[i], m_lineVals2[i]);
    }
    for (const auto& ps : m_lastPinned) {
        if (ps.hidden) continue; // CSV mirrors the canvas
        for (size_t i = 0; i < ps.dists.size() && i < ps.vals.size(); ++i)
            writeRow(ps.tipLabel.isEmpty() ? ps.label : ps.tipLabel, ps.dists[i], ps.vals[i]);
    }
}

void PlotWindow::exportLinePng() {
    QPixmap pm=m_linePlot->grab();
    QString path=QFileDialog::getSaveFileName(this,tr("Export Line PNG"),QString(),tr("PNG (*.png)"));
    if(path.isEmpty()) return;
    if(!pm.save(path,"PNG")) QMessageBox::warning(this,tr("Export PNG"),tr("Failed to save PNG."));
}

bool PlotWindow::sampleLine(const glm::vec3& p0, const glm::vec3& p1, const QString& fieldQ,
                            int placement, int N, const FieldStore::Context& ctx,
                            std::vector<float>& dists, std::vector<float>& vals, QString* err){
    std::string fname=fieldQ.toStdString();
    N=std::clamp(N,32,2048);
    float len=glm::length(p1-p0);
    if (len<1e-9f){ if(err) *err=tr("P0==P1"); return false; }
    auto pl = placement ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex;
    // Probe once so a missing field fails fast instead of sampling all-NaN.
    auto probe = FieldSampler::sample(ctx, fname, pl, p0 + 0.5f*(p1-p0));
    if (!probe) { if(err) *err=tr("Field not found"); return false; }
    dists.clear(); vals.clear();
    dists.reserve(N); vals.reserve(N);
    for(int i=0;i<N;++i){
        float t=float(i)/float(N-1);
        glm::vec3 pos = p0 + t*(p1-p0);
        float dist = t*len;
        auto opt = FieldSampler::sample(ctx, fname, pl, pos);
        float v = opt ? *opt : std::numeric_limits<float>::quiet_NaN();
        dists.push_back(dist);
        vals.push_back(v);
    }
    return true;
}

namespace {
// Compact endpoint text for pin identities, e.g. "(0.3, 0, 0)".
QString fmtLinePoint(const glm::vec3& p) {
    return QString("(%1)").arg(QStringList{QString::number(p.x,'g',3),
                                           QString::number(p.y,'g',3),
                                           QString::number(p.z,'g',3)}.join(", "));
}
}

void PlotWindow::pinCurrentLine(){
    if(!m_settings){ return; }
    QString field=m_settings->getLineField();
    if(field.isEmpty() || !m_settings->backend() || !m_settings->backend()->lastUploadedMeshForPlot()){
        return;
    }
    int replaceIdx = (m_editingPin >= 0 && m_editingPin < int(m_pinned.size())) ? m_editingPin : -1;
    if (m_pinned.size() >= 8 && replaceIdx < 0) {
        return;
    }
    PinnedLineDef def;    def.p0 = glm::vec3(float(m_settings->getLineP0x()), float(m_settings->getLineP0y()), float(m_settings->getLineP0z()));
    def.p1 = glm::vec3(float(m_settings->getLineP1x()), float(m_settings->getLineP1y()), float(m_settings->getLineP1z()));
    def.field = field;
    def.placement = m_settings->getLinePlacement();
    def.samples = m_settings->getLineSamples();
    // Refuse exact duplicates against OTHER pins — they draw the same curve
    // twice and the copy hides invisibly under the original. The line being
    // replaced (if any) is skipped: editing it in place without moving is legal.
    for (size_t i = 0; i < m_pinned.size(); ++i) {
        if (int(i) == replaceIdx) continue;
        const auto& ex = m_pinned[i];
        if (ex.field == def.field && ex.placement == def.placement && ex.samples == def.samples &&
            glm::all(glm::lessThan(glm::abs(ex.p0 - def.p0), glm::vec3(1e-6f))) &&
            glm::all(glm::lessThan(glm::abs(ex.p1 - def.p1), glm::vec3(1e-6f)))) {
            return;
        }
    }
    QString label = (replaceIdx >= 0) ? m_pinned[replaceIdx].label : tr("L%1").arg(m_pinned.size()+1);
    def.label = label;
    def.tipLabel = tr("%1 %2 [%3] (%4) → (%5)").arg(def.label).arg(field)
                       .arg(def.placement?tr("Cell"):tr("Vertex"))
                       .arg(fmtLinePoint(def.p0)).arg(fmtLinePoint(def.p1));
    if (replaceIdx >= 0) m_pinned[replaceIdx] = std::move(def);
    else                 m_pinned.push_back(std::move(def));
    m_editingPin = -1;
    emit pinnedListChanged();
    scheduleRecompute();
}

void PlotWindow::clearPinnedLines(){
    if (m_pinned.empty()) return;
    m_pinned.clear();
    m_lastPinned.clear();
    m_editingPin = -1;
    emit pinnedListChanged();
    scheduleRecompute();
}

void PlotWindow::togglePinnedLine(int index){
    if (index < 0 || index >= int(m_pinned.size())) return;
    m_pinned[index].hidden = !m_pinned[index].hidden;
    emit pinnedListChanged();
    scheduleRecompute();
}

void PlotWindow::setPinnedHiddenAt(int index, bool hidden){
    if (index < 0 || index >= int(m_pinned.size())) return;
    if (m_pinned[index].hidden == hidden) return;
    m_pinned[index].hidden = hidden;
    emit pinnedListChanged();
    scheduleRecompute();
}

void PlotWindow::removePinnedLine(int index){
    if (index < 0 || index >= int(m_pinned.size())) return;
    m_pinned.erase(m_pinned.begin() + index);
    // Keep labels contiguous: L1..Ln re-assigned after any removal.
    for (size_t i = 0; i < m_pinned.size(); ++i) {
        m_pinned[i].label = tr("L%1").arg(i+1);
        m_pinned[i].tipLabel = tr("%1 %2 [%3] (%4) → (%5)").arg(m_pinned[i].label).arg(m_pinned[i].field)
                                   .arg(m_pinned[i].placement?tr("Cell"):tr("Vertex"))
                                   .arg(fmtLinePoint(m_pinned[i].p0)).arg(fmtLinePoint(m_pinned[i].p1));
    }
    if (m_editingPin == index) m_editingPin = -1;
    else if (m_editingPin > index) --m_editingPin;
    if (m_editingPin >= int(m_pinned.size())) m_editingPin = -1;
    emit pinnedListChanged();
    scheduleRecompute();
}

void PlotWindow::editPinnedLine(int index){
    if (index < 0 || index >= int(m_pinned.size()) || !m_settings) return;
    const PinnedLineDef& d = m_pinned[index];
    m_settings->setLineP0x(d.p0.x); m_settings->setLineP0y(d.p0.y); m_settings->setLineP0z(d.p0.z);
    m_settings->setLineP1x(d.p1.x); m_settings->setLineP1y(d.p1.y); m_settings->setLineP1z(d.p1.z);
    m_settings->setLineField(d.field);
    m_settings->setLinePlacement(d.placement);
    m_settings->setLineSamples(d.samples);
    m_editingPin = index;
    emit pinnedListChanged(); // sidebar marks this row with the edit marker
    scheduleRecompute();
}

std::vector<PlotWindow::PinInfo> PlotWindow::pinnedLineInfos() const {
    std::vector<PinInfo> out;
    out.reserve(m_pinned.size());
    for (const auto& d : m_pinned) {
        out.push_back({ tr("%1  %2→%3").arg(d.label).arg(fmtLinePoint(d.p0)).arg(fmtLinePoint(d.p1)),
                        d.tipLabel.isEmpty() ? d.label : d.tipLabel, d.hidden });
    }
    return out;
}

void PlotWindow::recomputeLine(){
    if(!m_settings||!m_linePlot) return;
    QString field=m_settings->getLineField();
    if(field.isEmpty()) return;
    Renderer* r=m_settings->backend(); if(!r) return;
    auto* rm=r->lastUploadedMeshForPlot(); if(!rm){ return; }
    std::string fname=field.toStdString();
    bool useCell=m_settings->getLinePlacement()==1;
    float p0x=m_settings->getLineP0x(),p0y=m_settings->getLineP0y(),p0z=m_settings->getLineP0z();
    float p1x=m_settings->getLineP1x(),p1y=m_settings->getLineP1y(),p1z=m_settings->getLineP1z();
    int N=m_settings->getLineSamples(); N=std::clamp(N,32,2048);
    glm::vec3 p0(p0x,p0y,p0z), p1(p1x,p1y,p1z);
    const postfields::ComputedSnapshot* snap = m_settings ? m_settings->snapshot().computed.get() : nullptr;
    FieldStore::Context ctx(*rm, snap);
    // Validate field availability via unified store
    if (useCell && !ctx.scalarForVolume({fname, FieldStore::Placement::CellCenter}).data
                && !ctx.scalar(fname, FieldStore::Placement::CellCenter).data)
        useCell = false;
    {
        auto sf = useCell ? ctx.scalarForVolume({fname, FieldStore::Placement::CellCenter})
                          : ctx.scalar(fname, FieldStore::Placement::Vertex);
        if (!sf.data) sf = ctx.scalar(fname, useCell ? FieldStore::Placement::CellCenter : FieldStore::Placement::Vertex);
        if (!sf.data) { return; }
    }
    // Active line
    std::vector<float> dists; std::vector<float> vals;
    QString err;
    if (!sampleLine(p0, p1, field, useCell?1:0, N, ctx, dists, vals, &err)) {
        return;
    }
    // Compare mode: sample the same field along the SAME param points at the
    // other placement. Cell sampling stays flat per cell (piecewise constant);
    // vertex sampling is trilinear — their split is exactly the interpolation
    // error the user is probing for, hence the dual curve.
    std::vector<float> vals2;
    QString label2;
    if (m_settings->getComparePlacements()) {
        int other = useCell ? 0 : 1;
        std::vector<float> d2;
        if (sampleLine(p0, p1, field, other, N, ctx, d2, vals2)) {
            label2 = other ? tr("Cell") : tr("Vertex");
        } else {
            vals2.clear();
        }
    }
    // Pinned lines: re-sample their stored definitions against the CURRENT
    // mesh/snapshot so a mesh load or post-proc extract never leaves stale curves.
    std::vector<LineSeries> pinnedSeries;
    pinnedSeries.reserve(m_pinned.size());
    for (const auto& def : m_pinned) {
        std::vector<float> pd, pv;
        if (sampleLine(def.p0, def.p1, def.field, def.placement, def.samples, ctx, pd, pv))
            pinnedSeries.push_back({std::move(pd), std::move(pv), def.label, def.tipLabel, def.hidden});
    }
    m_lastPinned = pinnedSeries;
    // Y axis follows the sampled data, not the whole-field range. With compare
    // mode the range widens so both curves stay inside the frame.
    float sMin = std::numeric_limits<float>::max(), sMax = std::numeric_limits<float>::lowest();
    auto span = [&](const std::vector<float>& vv) {
        for (float v : vv) { if (!std::isfinite(v)) continue; sMin = std::min(sMin, v); sMax = std::max(sMax, v); }
    };
    span(vals);
    span(vals2);
    for (const auto& ps : pinnedSeries) span(ps.vals);
    if (sMin > sMax) { sMin = 0; sMax = 1; }
    float pad = (std::abs(sMax - sMin) < 1e-9f) ? std::max(1e-3f, std::abs(sMax) * 0.01f)
                                                : (sMax - sMin) * 0.05f;
    sMin -= pad; sMax += pad;
    m_lineDists=dists; m_lineVals=vals; m_lineMin=sMin; m_lineMax=sMax; m_lineField=field; m_linePlacement = useCell?1:0;
    m_lineVals2 = std::move(vals2); m_lineLabel2 = label2;
    m_linePlot->setData(dists, vals, sMin, sMax, field, m_linePlacement);
    m_linePlot->setCompareSeries(m_lineVals2, label2);
    m_linePlot->setPinnedLines(std::move(pinnedSeries));

}

