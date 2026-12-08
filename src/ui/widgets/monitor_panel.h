#pragma once

// One monitor canvas and its series model: the data, per-series visibility,
// history window, X-axis mode and the stats line. PlotWindow owns one per
// monitor (residuals, reports), so a second monitor is a second instance
// instead of a second copy of the code.

#include <QColor>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>

#include <vector>

class MonitorPlotWidget;
class QLabel;
class QWidget;

class MonitorPanel : public QObject {
    Q_OBJECT
public:
    enum class XAxis { Iteration, Time };

    explicit MonitorPanel(const QString& title, QObject* parent = nullptr);

    QWidget* page() const { return m_page; }
    MonitorPlotWidget* plot() const { return m_plot; }

    void clear();
    // x is the iteration, time the physical time (used when XAxis::Time).
    void append(const QString& name, float x, double time, float y);
    void removeSeries(const QString& name);
    void setLogScale(bool on);
    void setLegendVisible(bool on);
    void setGridVisible(bool on);
    void setMinorGridVisible(bool on);
    void setGridOpacity(float opacity);
    void setHistoryWindow(int n);
    void setYRange(bool autoRange, float ymin, float ymax);
    void setXRange(bool autoRange, float xmin, float xmax);
    void setSeriesVisible(const QString& name, bool on);
    bool isSeriesVisible(const QString& name) const;
    void setXAxis(XAxis axis);
    XAxis xAxis() const { return m_xAxis; }
    QStringList availableSeries() const { return m_available; }

    // Only the active panel repaints as data arrives; the others update when
    // their mode is selected.
    void setActive(bool active);

    struct Series {
        QString name;
        std::vector<float> xs;
        std::vector<double> times;
        std::vector<float> ys;
        bool visible = true;
    };
    const std::vector<Series>& series() const { return m_series; }

signals:
    void seriesChanged();
    void seriesVisibilityChanged(const QString& name, bool visible);

private:
    void update();
    void afterAppend();
    void trim();
    void rebuildAvailable();

    QWidget* m_page = nullptr;
    MonitorPlotWidget* m_plot = nullptr;

    std::vector<Series> m_series;
    QSet<QString> m_hidden;
    QStringList m_available;
    int m_historyWindow = 0; // 0 = all
    XAxis m_xAxis = XAxis::Iteration;
    bool m_active = false;
};
