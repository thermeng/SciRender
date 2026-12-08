#pragma once
#include <QWidget>
#include <QLabel>
#include <QTimer>
#include <QSet>
#include <functional>
#include <utility>
#include <vector>
#include <QStringList>
#include <glm/glm.hpp>
#include "plot_widget.h"
#include "line_plot_widget.h"
#include "monitor_plot_widget.h"
#include "monitor_panel.h"
#include "render/settings/render_settings.h" // complete type: updateMonitorDisplay names PlotMonitorDisplay
class QComboBox;
class QPushButton;
class QStackedWidget;
class QTabBar;
class QToolButton;
namespace FieldStore { struct Context; }

// Availability of the two placement options for a plot field, resolved against
// the uploaded mesh + post snapshot. Shared with the sidebar plots page, which
// owns the field/placement combos and uses it to enable/disable the Cell item.
struct PlotPlacementAvail { bool hasPoint = false; bool hasCell = false; };
PlotPlacementAvail plotPlacementAvailability(RenderSettings* settings, const QString& field);

// Canvas-only plots surface. All parameters (mode, field, placement, bins,
// samples, P0/P1) live in RenderSettings and are edited from the sidebar
// Plots page; PlotWindow just renders the active canvas and a status strip.
// The two monitor canvases (residuals, reports) are MonitorPanel instances:
// same machinery, separate data and controls.
class PlotWindow : public QWidget {
    Q_OBJECT
public:
    explicit PlotWindow(RenderSettings* settings, QWidget* parent = nullptr);
    ~PlotWindow() override = default;

    int mode() const { return m_mode; }
    void setMode(int mode);            // 0 histogram, 1 line, 2 residuals, 3 reports

    void refreshData();                // recompute both canvases from settings
    void clearResiduals();
    void clearReports();
    void appendResidual(int iteration, double time, int dim, double continuity,
                       double momU, double momV, double momW,
                       double k, double omega, double maxYPlus, bool hasTurb,
                       double energyResid, bool hasEnergy);
    // Append one point to the report monitor (boundary reports). Kept apart
    // from the residual monitor: different scales, lifetimes and controls.
    void appendReportPoint(const QString& name, float x, double time, float y);
    void removeReportSeries(const QString& name);
    // Monitor display prefs: one indexed API for both monitors. Setters
    // write through to RenderSettings (persisted) and apply to the panel.
    enum class MonitorId { Residuals = 0, Reports = 1 };
    MonitorPanel* monitorPanel(MonitorId id) const;
    void setMonitorLogScale(MonitorId id, bool on);
    void setMonitorLegendVisible(MonitorId id, bool on);
    void setMonitorGridVisible(MonitorId id, bool on);
    void setMonitorMinorGridVisible(MonitorId id, bool on);
    void setMonitorGridOpacity(MonitorId id, double opacity);
    void setMonitorHistoryWindow(MonitorId id, int n);
    void setMonitorYRange(MonitorId id, bool autoRange, float ymin, float ymax);
    void setMonitorXRange(MonitorId id, bool autoRange, float xmin, float xmax);
    // Line plot axis bounds (session-only, like its other display prefs).
    void setLineXRange(bool autoRange, float xmin, float xmax);
    void setLineYRange(bool autoRange, float ymin, float ymax);
    std::pair<double, double> lineXDataRange() const;
    std::pair<double, double> lineYDataRange() const;
    void setMonitorSeriesVisible(MonitorId id, const QString& name, bool on);
    void setMonitorXAxis(MonitorId id, int axis);     // 0 = iteration, 1 = time
    bool isMonitorSeriesVisible(MonitorId id, const QString& name) const;
    QStringList monitorAvailableSeries(MonitorId id) const;
    void scheduleRecompute();          // debounced recompute (shared timer)

public:
    // Mode-aware export entry points for the sidebar export buttons.
    void exportCsv();
    void exportPng();
    // Canvas-generic exports: the same active canvas, as a clipboard image
    // or as a vector SVG for papers.
    void copyActiveCanvas();
    void exportSvg();
    void exportMonitorCsv();
    void exportMonitorPng();
    void exportReportCsv();
    void exportReportPng();

Q_SIGNALS:
signals:
    void pinnedListChanged();
    void monitorSeriesChanged(MonitorId id);
    void monitorSeriesVisibilityChanged(MonitorId id, const QString& name, bool visible);

public slots:
    void togglePinnedLine(int index);
    void removePinnedLine(int index);

private slots:
    void onPlotParamsChanged();
    void onSettingsMeshDataUpdated();

private:
    void recomputeHistogram();
    void recomputeLine();
    // Switch mode and keep the sidebar's persisted state in step.
    void requestMode(int mode);
    // Widget of the currently visible canvas (for clipboard/SVG export).
    QWidget* activeCanvas() const;
    // Sync toolbar buttons/combo with mode + active monitor prefs.
    void refreshToolbar();
    void exportHistogramCsv();
    void exportHistogramPng();
    void exportLineCsv();
    void exportLinePng();

    RenderSettings* m_settings = nullptr;
    QStackedWidget* m_stack = nullptr;
    PlotWidget* m_plot = nullptr;
    LinePlotWidget* m_linePlot = nullptr;

    MonitorPanel* m_monitors[2] = {nullptr, nullptr};
    // Push RenderSettings display prefs onto one monitor panel.
    void applyMonitorDisplay(MonitorId id);
    // Read-modify-write one prefs field in RenderSettings, then apply.
    void updateMonitorDisplay(MonitorId id,
                              const std::function<void(RenderSettings::PlotMonitorDisplay&)>& fn);
    QTimer* m_recomputeTimer = nullptr;
    // Canvas toolbar (built in ctor, refreshed in setMode).
    QTabBar* m_modeTabs = nullptr;
    QPushButton* m_resetBtn = nullptr;
    QToolButton* m_logBtn = nullptr;
    QToolButton* m_legendBtn = nullptr;
    QToolButton* m_gridBtn = nullptr;
    QComboBox* m_xAxisCombo = nullptr;
    int m_mode = -1; // unset until ctor setMode(); avoids early-return skipping toolbar sync
    // cached line data for export (primary = user-selected placement;
    // secondary = the other placement when compare mode is on)
    std::vector<float> m_lineDists, m_lineVals;
    std::vector<float> m_lineVals2;
    QString m_lineLabel2;
    float m_lineMin=0,m_lineMax=1;
    QString m_lineField;
    int m_linePlacement=0;

public:
    // Pinned lines (session-scoped, not persisted): snapshots of the sampling
    // definition at pin time. Recomputed against the current mesh on every
    // refreshData so a mesh/meshDataUpdated never leaves stale curves.
    struct PinnedLineDef {
        glm::vec3 p0, p1;
        QString field;
        int placement = 0;   // 0 = Vertex, 1 = CellCenter
        int samples = 256;
        QString label;       // "L1", "L2", ...
        QString tipLabel;    // "L1 Velocity [Magnitude] [Cell]"
        bool hidden = false; // toggled by clicking the legend chip
    };
    void pinCurrentLine();
    void clearPinnedLines();

    // Sidebar management-list support: the Plots page renders a checkable
    // list (isosurface-values idiom) of pinned lines and routes edits back.
    struct PinInfo { QString label; QString tip; bool hidden; };
    std::vector<PinInfo> pinnedLineInfos() const;
    void setPinnedHiddenAt(int index, bool hidden);
    // Load a pinned line's definition back into the sidebar (P0/P1, field,
    // placement, samples); the next "Pin line" replaces it in place.
    void editPinnedLine(int index);
    int editingPin() const { return m_editingPin; }

private:
    // Samples one line into dists/vals; returns false if the field does not
    // resolve on the current mesh/snapshot. Shared by active + pinned sampling.
    bool sampleLine(const glm::vec3& p0, const glm::vec3& p1, const QString& field,
                    int placement, int N, const FieldStore::Context& ctx,
                    std::vector<float>& dists, std::vector<float>& vals, QString* err = nullptr);

    // Last rendered pinned series (cache for CSV export without resampling).
    std::vector<LineSeries> m_lastPinned;
    // Pinned line definitions (session-scoped).
    std::vector<PinnedLineDef> m_pinned;
    // Index of the pinned line loaded back into the sidebar for editing;
    // -1 when the "Pin line" button appends a new line instead.
    int m_editingPin = -1;
};
