#include "monitor_panel.h"

#include "monitor_plot_widget.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QVBoxLayout>
#include <QWidget>

#include <algorithm>

MonitorPanel::MonitorPanel(const QString& title, QObject* parent)
    : QObject(parent) {
    m_page = new QWidget;
    auto* lay = new QVBoxLayout(m_page);
    lay->setContentsMargins(0, 0, 0, 0);
    lay->setSpacing(4);

    m_plot = new MonitorPlotWidget(m_page);
    m_plot->setTitle(title);
    connect(m_plot, &MonitorPlotWidget::seriesVisibilityToggled, this,
            [this](const QString& name, bool visible) { setSeriesVisible(name, visible); });
    lay->addWidget(m_plot, 1);
}


void MonitorPanel::setActive(bool active) {
    m_active = active;
    if (m_active) update();
}

void MonitorPanel::clear() {
    m_series.clear();
    m_available.clear();
    emit seriesChanged();
    if (m_plot) { m_plot->clear(); m_plot->resetView(); }
}

void MonitorPanel::append(const QString& name, float x, double time, float y) {
    if (name.isEmpty()) return;
    for (auto& s : m_series) {
        if (s.name != name) continue;
        s.xs.push_back(x);
        s.times.push_back(time);
        s.ys.push_back(y);
        afterAppend();
        return;
    }
    Series s;
    s.name = name;
    s.visible = !m_hidden.contains(name);
    s.xs.push_back(x);
    s.times.push_back(time);
    s.ys.push_back(y);
    m_series.push_back(s);
    afterAppend();
}

void MonitorPanel::removeSeries(const QString& name) {
    const auto it = std::remove_if(m_series.begin(), m_series.end(),
                                  [&name](const Series& s) { return s.name == name; });
    if (it == m_series.end()) return;
    m_series.erase(it, m_series.end());
    m_hidden.remove(name);
    rebuildAvailable();
    if (m_active) update();
}

void MonitorPanel::afterAppend() {
    rebuildAvailable();
    if (m_historyWindow > 0) trim();
    if (m_active) update();
}

void MonitorPanel::rebuildAvailable() {
    QStringList avail;
    avail.reserve(static_cast<int>(m_series.size()));
    for (const auto& s : m_series) avail << s.name;
    if (avail != m_available) {
        m_available = avail;
        emit seriesChanged();
    }
}

void MonitorPanel::trim() {
    if (m_historyWindow <= 0) return;
    const size_t n = static_cast<size_t>(m_historyWindow);
    for (auto& s : m_series) {
        if (s.xs.size() > n) s.xs.erase(s.xs.begin(), s.xs.end() - n);
        if (s.times.size() > n) s.times.erase(s.times.begin(), s.times.end() - n);
        if (s.ys.size() > n) s.ys.erase(s.ys.begin(), s.ys.end() - n);
    }
}

void MonitorPanel::update() {
    if (!m_plot) return;
    if (m_series.empty()) {
        m_plot->clear();
        return;
    }
    m_plot->clear();
    m_plot->setXAxisLabel(m_xAxis == XAxis::Time ? tr("Time (s)") : tr("Iteration"));
    for (const auto& s : m_series) {
        if (m_xAxis == XAxis::Time && s.times.size() == s.xs.size()) {
            std::vector<float> tx(s.times.begin(), s.times.end());
            m_plot->setSeries(s.name, tx, s.ys);
        } else {
            m_plot->setSeries(s.name, s.xs, s.ys);
        }
        // clear() above reset the canvas to all-visible; reapply the
        // user's per-series choice from the side panel.
        m_plot->setSeriesVisible(s.name, s.visible);
    }
}

void MonitorPanel::setLogScale(bool on) {
    if (m_plot) m_plot->setLogScale(on);
}

void MonitorPanel::setLegendVisible(bool on) {
    if (m_plot) m_plot->setLegendVisible(on);
}

void MonitorPanel::setGridVisible(bool on) {
    if (m_plot) m_plot->setGridVisible(on);
}

void MonitorPanel::setMinorGridVisible(bool on) {
    if (m_plot) m_plot->setMinorGridVisible(on);
}

void MonitorPanel::setGridOpacity(float opacity) {
    if (m_plot) m_plot->setGridOpacity(opacity);
}

void MonitorPanel::setHistoryWindow(int n) {
    m_historyWindow = n;
    // Apply immediately: changing it after a run must not wait for the next
    // sample.
    trim();
    if (m_active) update();
}

void MonitorPanel::setYRange(bool autoRange, float ymin, float ymax) {
    if (m_plot) m_plot->setManualYRange(autoRange, ymin, ymax);
}

void MonitorPanel::setXRange(bool autoRange, float xmin, float xmax) {
    if (m_plot) m_plot->setManualXRange(autoRange, xmin, xmax);
}

void MonitorPanel::setSeriesVisible(const QString& name, bool on) {
    if (on) m_hidden.remove(name);
    else    m_hidden.insert(name);
    for (auto& s : m_series)
        if (s.name == name) s.visible = on;
    if (m_plot) m_plot->setSeriesVisible(name, on);
    emit seriesVisibilityChanged(name, on);
}

bool MonitorPanel::isSeriesVisible(const QString& name) const {
    return !m_hidden.contains(name);
}

void MonitorPanel::setXAxis(XAxis axis) {
    if (m_xAxis == axis) return;
    m_xAxis = axis;
    if (m_active) update();
}
