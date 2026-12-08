#pragma once
#include <QWidget>
#include <QString>
#include <QVector>
#include <QColor>
#include <vector>

#include "plot_legend.h"

// One colour per monitor series index. Shared by every monitor widget and by
// the panels that own the series, so a series keeps one colour everywhere.
QColor monitorSeriesColor(int index);

// A time/iteration-series plot for monitor data (e.g. CFD residuals or
// boundary reports). Unlike LinePlotWidget, the X axis is the sample
// index/time and the Y axis is the monitored value (log scale optional).
// Interaction: wheel zooms around the cursor, left-drag pans, double-click
// resets, hover reads out the nearest sample.
class MonitorPlotWidget : public QWidget {
    Q_OBJECT
public:
    explicit MonitorPlotWidget(QWidget* parent = nullptr);

    void clear();
    void appendPoint(const QString& series, float x, float y);
    void setSeries(const QString& series, const std::vector<float>& xs, const std::vector<float>& ys);
    void removeSeries(const QString& series);
    void setLogScale(bool on);
    void setLegendVisible(bool on);
    void setSeriesVisible(const QString& series, bool on);
    void setManualYRange(bool autoRange, float ymin, float ymax);
    void setManualXRange(bool autoRange, float xmin, float xmax);
    void setTitle(const QString& title);
    void setXAxisLabel(const QString& label);
    void setGridVisible(bool on);
    void setMinorGridVisible(bool on);
    void setGridOpacity(float opacity); // 0..1, scales both major and minor lines
    void resetView();
    bool logScale() const { return m_logScale; }
    bool legendVisible() const { return m_legendVisible; }
    PlotLegend& legend() { return m_legend; }
    const PlotLegend& legend() const { return m_legend; }

signals:
    // A legend chip was clicked. The owner (MonitorPanel) is the single source
    // of truth for visibility, so it applies the change and the widget mirrors
    // it on the next update.
    void seriesVisibilityToggled(const QString& name, bool visible);

    // User dragged the legend box; owner persists its position.
    void legendMoved();

protected:
    void paintEvent(QPaintEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void mouseDoubleClickEvent(QMouseEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    void leaveEvent(QEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    struct Series {
        QString name;
        QColor color;
        std::vector<float> xs;
        std::vector<float> ys;
        bool visible = true;
        bool allPositive = true; // log scale is only meaningful when true
    };

    // Effective data window plus plot rectangle, in display space (y is
    // log10-transformed when log scale is on). Paint, hover, zoom and pan all
    // use this one computation so they can never disagree.
    struct View {
        bool hasData = false;
        float xMin = 0, xMax = 1, yMin = 0, yMax = 1;
        QRect frame;
    };
    View computeView() const;
    // Data bounds (manual Y range included) with no user zoom applied.
    View baseView() const;
    // Keep a view inside the data bounds: the span can never exceed the data.
    static void clampToData(float& lo, float& hi, float dataLo, float dataHi);
    float mapX(float x, const View& v) const;
    float mapY(float y, const View& v) const;
    int seriesIndex(const QString& name) const;
    // Arrow-key navigation of the hover readout.
    void stepHover(int key);
    // Log scale is a preference: it only applies when every visible series has
    // positive values, so signed forces/moments fall back to linear instead of
    // being clamped away.
    void refreshEffectiveLog();

    QVector<Series> m_series;
    bool m_logScale = true;      // user preference
    bool m_effectiveLog = true;  // preference AND all visible data positive
    bool m_legendVisible = true;
    bool m_autoY = true;
    bool m_autoX = true;
    float m_xMinManual = 0.0f;
    float m_xMaxManual = 1.0f;
    float m_yMinManual = 0.0f;
    float m_yMaxManual = 1.0f;
    QString m_title;
    QString m_xLabel;
    bool m_gridVisible = true;
    bool m_minorGridVisible = true;
    float m_gridOpacity = 1.0f;

    // User zoom/pan, stored in display space; reset by double-click or a log
    // scale change (the display transform changes under it).
    bool m_hasView = false;
    float m_viewXMin = 0, m_viewXMax = 1, m_viewYMin = 0, m_viewYMax = 1;
    bool m_panning = false;
    QPoint m_panStart;
    float m_panXMin = 0, m_panXMax = 1, m_panYMin = 0, m_panYMax = 1;

    int m_hoverSeries = -1;
    int m_hoverIndex = -1;

    // Inside-frame vertical legend overlay (layout/hit-testing in PlotLegend).
    PlotLegend m_legend;
    bool m_legendPressActive = false;
    bool m_legendDragging = false;
    QPoint m_legendPressPos;
    QPoint m_legendLastPos;
    int m_legendPressEntry = -1;
};
