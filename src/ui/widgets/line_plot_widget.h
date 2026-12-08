#pragma once
#include <QWidget>
#include <QString>
#include <vector>
#include "plot_tick_format.h"
#include "plot_legend.h"

// One plotted curve. Active line = what the sidebar samples right now;
// pinned lines = previously sampled snapshots (see PlotWindow).
struct LineSeries {
    std::vector<float> dists;
    std::vector<float> vals;
    QString label;     // short legend text, e.g. "L2"
    QString tipLabel;  // fuller tooltip prefix, e.g. "L2 Velocity [Magnitude] [Cell]"
    bool hidden = false; // toggled via legend chip; still exported? no — hidden lines skip CSV
};

class LinePlotWidget : public QWidget {
    Q_OBJECT
public:
    explicit LinePlotWidget(QWidget* parent=nullptr);
    void setData(const std::vector<float>& dists, const std::vector<float>& values,
                 float vMin, float vMax, const QString& field, int placement);
    // Optional second curve sampled at the other placement at the SAME dists
    // points (guaranteed by the caller). Empty vals clears the compare curve.
    void setCompareSeries(const std::vector<float>& vals, const QString& label);
    // Replaces the full pinned-line set (each series maps its own dists to the
    // full plot width). Empty list clears all pins.
    void setPinnedLines(std::vector<LineSeries> lines);
    void setTickFormat(int fmt) { m_tickFormat = (fmt >= 0 && fmt <= 2) ? fmt : 1; }
    void clear();
    // Display parity with MonitorPlotWidget (Stage A): all default-on/auto
    // except log-Y. Zoom/pan live in per-series fraction space t in [0,1]
    // (the widget's existing normalization) and survive setData refreshes.
    void setLogY(bool on) { m_logY = on; update(); }
    bool logY() const { return m_logY; }
    void setGridVisible(bool on) { m_gridVisible = on; update(); }
    bool gridVisible() const { return m_gridVisible; }
    void setLegendVisible(bool on) { m_legendVisible = on; update(); }
    bool legendVisible() const { return m_legendVisible; }
    void setManualXRange(bool autoRange, float xmin, float xmax);
    void setManualYRange(bool autoRange, float ymin, float ymax);
    void resetView();
Q_SIGNALS:
    // Legend chip gestures on pinned lines (index = position in the pinned list).
    void pinnedVisibilityToggled(int index);
    void pinnedRemoveRequested(int index);
protected:
    void paintEvent(QPaintEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void mouseDoubleClickEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void leaveEvent(QEvent* e) override;
private:
    std::vector<float> m_dists, m_vals;
    std::vector<float> m_cVals; QString m_cLabel;
    std::vector<LineSeries> m_pinned;
    float m_vMin=0,m_vMax=1;
    QString m_field;
    int m_placement=0;
    int m_tickFormat=1;
    int m_hover=-1;      // index of hovered sample
    int m_hoverLine=-1;  // -1 = active line, else pinned index
    QRect m_rect;
    int m_left=84,m_right=16,m_top=22,m_bottom=44;

    // Inside-frame vertical legend overlay (session-only position).
    PlotLegend m_legend;
    bool m_legendPressActive = false;
    bool m_legendDragging = false;
    QPoint m_legendPressPos;
    QPoint m_legendLastPos;
    int m_legendPressEntry = -1;

    // Display state (see setters above).
    bool m_logY = false;
    bool m_gridVisible = true;
    bool m_legendVisible = true;
    // Fraction-space view window (all series share it: each maps its own
    // dists to t in [0,1], and the view windows that shared t).
    bool m_hasTView = false;
    float m_t0 = 0.0f, m_t1 = 1.0f;
    bool m_panning = false;
    QPoint m_panStart;
    float m_panT0 = 0.0f, m_panT1 = 1.0f;

    bool m_autoX = true;
    float m_manualXMin = 0.0f, m_manualXMax = 1.0f;
    bool m_autoY = true;
    float m_manualYMin = 0.0f, m_manualYMax = 1.0f;
    // Effective fraction-space t window (manual X bounds, else full range;
    // user zoom wins over both).
    void effectiveTWindow(float& t0, float& t1) const;
    // Effective Y range + log transform for current data/prefs.
    void effectiveYRange(float& lo, float& hi, bool& logEff) const;
    void clearHover();
};
